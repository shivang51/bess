#include "pages/main_page/main_page.h"
#include "bess_core/asset_manager/asset_manager.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/scene_ui_system.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "common/logger.h"
#include "common/types.h"
#include "imgui.h"
#include "pages/main_page/main_page_state.h"
#include "plugin_manager.h"
#include "ui/ui_main/ui_main.h"
#include <memory>

namespace Bess::Pages {
    bool MainPage::s_headless = false;

    void MainPage::setHeadless(bool headless) {
        s_headless = headless;
    }

    std::shared_ptr<MainPage> &
    MainPage::getInstance(const std::shared_ptr<Window> &parentWindow) {
        static auto instance = std::make_shared<MainPage>(parentWindow);
        return instance;
    }

    MainPage::MainPage(const std::shared_ptr<Window> &parentWindow) {
        if (!s_headless && m_parentWindow == nullptr &&
            parentWindow == nullptr) {
            throw std::runtime_error("MainPage: parentWindow is nullptr. Need "
                                     "to pass a parent window.");
        }
        m_parentWindow = parentWindow;

        if (!s_headless) {
            UI::UIMain::init();
        }

        m_state.init();

        BESS_DEBUG("MainPage created successfully");
    }

    MainPage::~MainPage() {
        destory();
        BESS_DEBUG("MainPage died now");
    }

    void MainPage::destory() {
        if (m_isDestroyed)
            return;
        BESS_INFO("[MainPage] Destroying");

        auto &appCtx = Bess::GAppContext::getInstance();
        if (!s_headless) {
            UI::UIMain::destroy();
        }

        appCtx.getSubSystem<Assets::AssetManager>()->clear();

        BESS_INFO("[MainPage] Destroyed");
        m_isDestroyed = true;
    }

    void MainPage::draw() {
        UI::UIMain::draw();

        if (!Plugins::PluginManager::isInitialized) {
            return;
        }

        const auto plugins =
            Plugins::PluginManager::getInstance().getLoadedPlugins();
        for (const auto &plugin : plugins) {
            if (!plugin.second)
                continue;
            plugin.second->drawUI();
        }
    }

    void MainPage::update(TimeMs ts) {
        m_state.update();

        auto &appCtx = GAppContext::getInstance();
        const auto activePanel = UI::UIMain::getActiveSceneViewportPanel();
        auto activeScene =
            activePanel ? activePanel->getAttachedScene() : nullptr;
        if (!activeScene) {
            if (auto sess = appCtx.getSubSystem<ProjectSession>()) {
                activeScene = sess->scenes().getActiveScene();
            }
        }

        if (activeScene) {
            const auto *uiSys = activeScene->getUISystem();
            const bool uiWantsKeyboard = uiSys && uiSys->hasFocusedWidget();
            const bool keyboardCaptured =
                ImGui::GetIO().WantTextInput || uiWantsKeyboard;

            if (!keyboardCaptured) {
                handleKeyboardShortcuts();
            }
        }

        // Dispatch events after shortcuts so modifications are synced before UI
        // updates.
        auto eventDispatcher =
            appCtx.getSubSystem<Bess::EventSystem::EventDispatcher>();
        eventDispatcher->dispatchAll();

        UI::UIMain::update(ts);
    }

    std::shared_ptr<Window> MainPage::getParentWindow() {
        return m_parentWindow;
    }

    namespace {
        Core::ActionSystem::MetaKey
        getMetaKeyState(const std::shared_ptr<InputSubSystem> &inputSubSystem) {
            const bool isCtrlPressed = inputSubSystem->isCtrlPressed();
            const bool isShiftPressed = inputSubSystem->isShiftPressed();
            const bool isAltPressed = inputSubSystem->isAltPressed();

            Core::ActionSystem::MetaKey metaKeyState =
                Core::ActionSystem::MetaKey::none;

            if (isCtrlPressed) {
                metaKeyState |= Core::ActionSystem::MetaKey::ctrl;
            }

            if (isShiftPressed) {
                metaKeyState |= Core::ActionSystem::MetaKey::shift;
            }

            if (isAltPressed) {
                metaKeyState |= Core::ActionSystem::MetaKey::alt;
            }

            return metaKeyState;
        }

        Core::ActionSystem::ActionTrigger
        formTrigger(const std::shared_ptr<InputSubSystem> &inputSubSystem) {
            const auto &frameInputState = inputSubSystem->getFrameInpState();

            Core::ActionSystem::MetaKey metaKeyState =
                getMetaKeyState(inputSubSystem);
            Core::ActionSystem::ActionTrigger trigger =
                Core::ActionSystem::ActionTrigger::newTrigger();
            trigger.withMetaKey(metaKeyState);

            if (frameInputState.hasKeyEvent) {
                const auto &keyEvt = frameInputState.keyboardEvents.front();
                trigger.withKey(keyEvt.key.key);
                trigger.withKeyAction(keyEvt.key.action);
            }

            if (frameInputState.hasMouseMoved) {
            }

            if (frameInputState.hasMouseWheelScrolled) {
            }

            if (frameInputState.hasMouseBtnEvent) {
                const auto &mouseState = frameInputState.mouseBtnState;
                trigger.withMouse(mouseState.button, mouseState.action);
            }

            return trigger;
        }
    } // namespace

    void MainPage::handleKeyboardShortcuts() {
        auto &appCtx = GAppContext::getInstance();
        if (auto sess = appCtx.getSubSystem<ProjectSession>()) {
            if (auto activeScene = sess->scenes().getActiveScene()) {
                if (auto *uiSys = activeScene->getUISystem();
                    uiSys && uiSys->hasFocusedWidget()) {
                    return;
                }
            }
        }
        const auto actionSubSystem =
            appCtx.getSubSystem<Core::ActionSystem::ActionSubSystem>();
        const auto inpSystem = appCtx.getSubSystem<Bess::InputSubSystem>();

        auto trigger = formTrigger(inpSystem);

        trigger.scope = Core::ActionSystem::ActionScope::app;
        uint64_t triggerHash = trigger.toUint64();
        if (actionSubSystem->hasAction(triggerHash)) { // test for app scope
            Core::ActionSystem::ActionExecCtx ctx;
            actionSubSystem->executeAction(triggerHash, ctx);
        } else { // test for project scope
            trigger.scope = Core::ActionSystem::ActionScope::project;
            uint64_t triggerHash = trigger.toUint64();
            if (actionSubSystem->hasAction(triggerHash)) {
                Core::ActionSystem::ActionExecCtx ctx;
                ctx.projCtx = {.projSession =
                                   appCtx.getSubSystem<ProjectSession>()};
                actionSubSystem->executeAction(triggerHash, ctx);
            } else {
                // Allow scene keyboard shortcuts (e.g. Ctrl+G, Ctrl+M, Del)
                // when focus is in panels like Project Explorer; ViewportClient
                // handles them when the viewport itself is focused.
                const auto activePanel =
                    UI::UIMain::getActiveSceneViewportPanel();
                const auto &frameInp = inpSystem->getFrameInpState();
                if ((!activePanel || !activePanel->isFocused()) &&
                    frameInp.hasKeyEvent && !frameInp.hasMouseBtnEvent) {
                    trigger.scope = Core::ActionSystem::ActionScope::scene;
                    const uint64_t sceneHash = trigger.toUint64();
                    if (actionSubSystem->hasAction(sceneHash)) {
                        if (auto sess = appCtx.getSubSystem<ProjectSession>()) {
                            if (auto activeScene =
                                    sess->scenes().getActiveScene();
                                activeScene && activeScene->getSceneState()) {
                                auto sceneCtx =
                                    Core::ActionSystem::ActionExecCtx::forScene(
                                        sess,
                                        activeScene->getSceneState().get(),
                                        activeScene->getSceneId());
                                if (activePanel && activePanel->getCamera()) {
                                    sceneCtx.sceneCtx.mouseWorldPos =
                                        activePanel->isFocused()
                                            ? activePanel->getSceneMousePos()
                                            : activePanel->getCamera()
                                                  ->getPos();
                                }
                                actionSubSystem->executeAction(
                                    sceneHash, std::move(sceneCtx));
                            }
                        }
                    }
                }
            }
        }
    }

    MainPageState &MainPage::getState() {
        return m_state;
    };

} // namespace Bess::Pages
