#include "pages/main_page/main_page.h"
#include "bess_core/asset_manager/asset_manager.h"
#include "bess_core/g_app_context.h"
#include "bess_core/scene_v2/scene_ui_system.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/scene_ser_reg.h"
#include "bess_core/scene/widgets/scene_widgets.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "common/bess_assert.h"
#include "common/bess_uuid.h"
#include "common/logger.h"
#include "common/types.h"
#include "pages/main_page/main_page_state.h"
#include "pages/main_page/module_edit.h"
#include "pages/main_page/scene_components/sim_scene_component.h"
#include "pages/main_page/scene_components/slot_probe_scene_component.h"
#include "pages/main_page/services/connection_service.h"
#include "pages/main_page/services/copy_paste_service.h"
#include "plugin_manager.h"
#include "ui/ui.h"
#include "ui/ui_main/component_explorer.h"
#include "ui/ui_main/project_explorer.h"
#include "ui/ui_main/ui_main.h"
#include <GLFW/glfw3.h>
#include <functional>
#include <memory>
#include <ranges>
#include <unordered_set>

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

        const auto activePanel = UI::UIMain::getActiveSceneViewportPanel();

        auto attachedScene =
            activePanel ? activePanel->getAttachedScene() : nullptr;

        if (attachedScene) {
            const auto sceneWidgetsState = Canvas::SceneWidgets::findState(
                activePanel->getViewportContext().get(),
                &attachedScene->getState());
            const bool sceneWantsKeyboard =
                Canvas::SceneWidgets::wantsKeyboard(sceneWidgetsState);
            const auto focusedUIComponent =
                attachedScene->getState().getFocusedUIComponentPtr();
            const bool retainedUIWantsKeyboard =
                focusedUIComponent != nullptr &&
                focusedUIComponent->wantsKeyboardInput();
            bool v2UIWantsKeyboard = false;
            if (auto sess =
                    GAppContext::getInstance().getSubSystem<ProjectSession>()) {
                if (auto activeV2 = sess->scenesV2().getActiveScene()) {
                    if (auto *uiSys = activeV2->getUISystem();
                        uiSys && uiSys->hasFocusedWidget()) {
                        v2UIWantsKeyboard = true;
                    }
                }
            }
            const bool imguiWantsKeyboard = ImGui::GetIO().WantTextInput ||
                                            sceneWantsKeyboard ||
                                            retainedUIWantsKeyboard ||
                                            v2UIWantsKeyboard;

            if (!imguiWantsKeyboard)
                handleKeyboardShortcuts();
        }

        // dispatching events after handling keyboard shortcuts,
        // so all modification are synced before updaing UI
        auto &appCtx = GAppContext::getInstance();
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
            if (auto activeV2 = sess->scenesV2().getActiveScene()) {
                if (auto *uiSys = activeV2->getUISystem();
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
                            if (auto activeV2 =
                                    sess->scenesV2().getActiveScene();
                                activeV2 && activeV2->getSceneState()) {
                                auto sceneCtx =
                                    Core::ActionSystem::ActionExecCtx::forScene(
                                        sess,
                                        activeV2->getSceneState().get(),
                                        activeV2->getSceneId());
                                if (activePanel && activePanel->getCamera()) {
                                    sceneCtx.sceneCtx.mouseWorldPos =
                                        activePanel->isFocused()
                                            ? activePanel->getSceneMousePos()
                                            : activePanel->getCamera()->getPos();
                                }
                                actionSubSystem->executeAction(
                                    sceneHash, std::move(sceneCtx));
                            }
                        }
                    }
                }
            }
        }

        return;

        auto sess = appCtx.getSubSystem<ProjectSession>();

        const bool isCtrlPressed = inpSystem->isCtrlPressed();
        const bool isShiftPressed = inpSystem->isShiftPressed();

        if (isCtrlPressed) {
            if (inpSystem->isKeyPressed(KeyCode::s)) {
                m_state.actionFlags.saveProject = true;
            } else if (inpSystem->isKeyPressed(KeyCode::o)) {
                m_state.actionFlags.openProject = true;
            } else if (inpSystem->isKeyPressed(KeyCode::z)) {
                if (isShiftPressed) {
                    const auto result = sess->redo();
                    if (!result) {
                        BESS_WARN("Could not redo: {}", result.status.msg());
                    }
                } else {
                    const auto result = sess->undo();
                    if (!result) {
                        BESS_WARN("Could not undo: {}", result.status.msg());
                    }
                }
            } else if (inpSystem->isKeyPressed(KeyCode::g)) {
                UI::UIMain::getPanel<UI::ProjectExplorer>()
                    ->groupSelectedNodes();
            } else if (inpSystem->isKeyPressed(KeyCode::a)) {
                auto targetScene = UI::UIMain::getTargetViewportScene();
                if (!targetScene) {
                    targetScene = sess->scenes().getActiveScene();
                }
                if (targetScene) {
                    targetScene->selectAllEntities();
                }
            } else if (inpSystem->isKeyPressed(KeyCode::c)) {
                copySelectedEntities();
            } else if (inpSystem->isKeyPressed(KeyCode::v)) {
                pasteCopiedEntities();
            }
        } else if (isShiftPressed) {
            if (inpSystem->isKeyPressed(KeyCode::a)) {
                UI::UIMain::getPanel<UI::ComponentExplorer>()
                    ->toggleVisibility();
            }
        } else {
            if (inpSystem->isKeyPressed(KeyCode::del)) {
                auto targetScene = UI::UIMain::getTargetViewportScene();
                if (!targetScene) {
                    targetScene = sess->scenes().getActiveScene();
                }
                if (!targetScene) {
                    return;
                }

                const auto &sceneState = targetScene->getState();
                auto selectedIds = sceneState.getSelectedComponents() |
                                   std::ranges::views::keys |
                                   std::ranges::to<std::vector<UUID>>();
                std::erase_if(selectedIds, [&](const UUID &id) {
                    const auto component = sceneState.getComponentByUuid(id);
                    return !component || component->getType() ==
                                             Canvas::SceneComponentType::ui;
                });

                std::unordered_set<UUID> moduleCoveredIds;
                std::vector<UUID> moduleIds;
                std::vector<UUID> regularIds;

                std::function<void(const UUID &)> collectCoveredIds =
                    [&](const UUID &uuid) {
                        if (moduleCoveredIds.contains(uuid)) {
                            return;
                        }

                        const auto component =
                            sceneState.getComponentByUuid(uuid);
                        if (!component) {
                            return;
                        }

                        moduleCoveredIds.insert(uuid);
                        for (const auto &dependantUuid :
                             component->getDependants(sceneState)) {
                            collectCoveredIds(dependantUuid);
                        }
                    };

                for (const auto &id : selectedIds) {
                    const auto component = sceneState.getComponentByUuid(id);
                    if (!component) {
                        continue;
                    }

                    if (component->getType() ==
                        Canvas::SceneComponentType::module) {
                        moduleIds.push_back(id);
                        collectCoveredIds(id);
                    }
                }

                for (const auto &id : selectedIds) {
                    if (!moduleCoveredIds.contains(id)) {
                        regularIds.push_back(id);
                    }
                }

                if (moduleIds.empty() && regularIds.empty()) {
                    return;
                }

                auto tx = sess->tx("Delete selection");
                Status status = Status::ok();
                for (const auto &moduleId : moduleIds) {
                    status = Edit::rmModule(tx, targetScene, moduleId);
                    if (!status) {
                        break;
                    }
                }

                if (status && !regularIds.empty()) {
                    status = tx.rmComp(regularIds, targetScene->getSceneId());
                }

                if (status) {
                    const auto result = tx.commit();
                    if (!result) {
                        BESS_WARN("Could not delete selection: {}",
                                  result.status.msg());
                    }
                } else {
                    tx.cancel();
                    BESS_WARN("Could not prepare selection delete: {}",
                              status.msg());
                }
            } else if (inpSystem->isKeyPressed(KeyCode::f)) {
                if (const auto targetPanel =
                        UI::UIMain::getTargetSceneViewportPanel()) {
                    targetPanel->focusCameraOnSelected();
                }
            } else if (inpSystem->isKeyPressed(KeyCode::tab)) {
                auto targetPanel = UI::UIMain::getTargetSceneViewportPanel();
                BESS_ASSERT(targetPanel, "No active viewport panel found");
                if (targetPanel) {
                    targetPanel->toggleSchematicMode();
                }
            } else if (inpSystem->isKeyPressed(KeyCode::escape)) {
                UI::UIMain::getPanel<UI::ComponentExplorer>()->hide();
            } else if (inpSystem->isKeyPressed(KeyCode::c)) {
                const auto session = GAppContext::getInstance()
                                         .getSubSystem<Bess::ProjectSession>();
                auto scene = session->scenes().getActiveScene();
                auto &sceneState = scene->getState();
                const auto selectedIds = sceneState.getSelectedComponents() |
                                         std::views::keys |
                                         std::ranges::to<std::vector<UUID>>();
                if (!selectedIds.empty()) {
                    m_state.updateNets(scene);
                    std::unordered_set<UUID> processedNetIds;
                    std::vector<UUID> netIdsToModule;
                    netIdsToModule.reserve(selectedIds.size());

                    for (const auto &compId : selectedIds) {
                        const auto &comp =
                            sceneState.getComponentByUuid(compId);
                        if (!comp || comp->getType() !=
                                         Canvas::SceneComponentType::simulation)
                            continue;

                        const auto netId =
                            comp->cast<Canvas::SimulationSceneComponent>()
                                ->getNetId();
                        if (netId == UUID::null ||
                            processedNetIds.contains(netId)) {
                            continue;
                        }

                        netIdsToModule.push_back(netId);
                        processedNetIds.insert(netId);
                    }

                    for (const auto &netId : netIdsToModule) {
                        const auto result = Edit::makeModule(
                            *session, scene, netId, "New Module");
                        BESS_ASSERT(result, "Failed to create module");
                        if (!result) {
                            BESS_ERROR("Could not create module: {}",
                                       result.status.msg());
                        }
                    }
                }
            }
        }
    }

    MainPageState &MainPage::getState() {
        return m_state;
    };

    void MainPage::copySelectedEntities() {
        auto projCtx =
            GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
        auto ctx = projCtx->getSubSystem<Svc::CopyPaste::Context>();
        auto targetScene = UI::UIMain::getTargetViewportScene();
        if (!targetScene) {
            targetScene = projCtx->scenes().getActiveScene();
        }
        if (targetScene) {
            ctx->copy(targetScene);
        }
    }

    void MainPage::pasteCopiedEntities() {
        auto projCtx =
            GAppContext::getInstance().getSubSystem<Bess::ProjectSession>();
        auto ctx = projCtx->getSubSystem<Svc::CopyPaste::Context>();
        auto targetScene = UI::UIMain::getTargetViewportScene();
        if (!targetScene) {
            targetScene = projCtx->scenes().getActiveScene();
        }
        if (targetScene) {
            ctx->paste(targetScene, targetScene->getState().getMousePos());
        }
    }

} // namespace Bess::Pages
