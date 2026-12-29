#include "application.h"
#include "bess_core/animator/animator.h"
#include "bess_core/asset_manager/asset_manager.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/project_session/status.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "common/bess_assert.h"
#include "common/logger.h"
#include "common/types.h"
#include "event_dispatcher.h"
#include "math_sim_driver.h"
#include "pages/main_page/main_page.h"
#include "plugin_manager.h"
#include "services/plugin_service/plugin_service.h"
#include "services/window_drop_service/window_drop_service.h"
#include "sub_systems/renderer_context.h"
#include <chrono>
#include <ratio>

#include "bess_core/settings/settings.h"
#include "ui/ui_main/component_explorer.h"
#include "ui/ui_main/scene_viewport_panel.h"
#include "ui/ui_main/ui_main.h"

namespace Bess {
    Application::Application() = default;

    Application::~Application() {
        shutdown();
    }

    void Application::run() {
        BESS_ASSERT(m_mainWindow, "Main window is not initialized or set");

        auto previousTime = std::chrono::steady_clock::now();

        TimeMs accumulatedTime(0.0);

        auto &appCtx = GAppContext::getInstance();
        const auto &settings = appCtx.getSubSystem<Config::Settings>();

        while (!m_mainWindow->isClosed()) {
            auto currentTime = std::chrono::steady_clock::now();
            TimeMs deltaTime = currentTime - previousTime;
            previousTime = currentTime;

            accumulatedTime += deltaTime;

            const auto &frameTS = settings->getFrameTimeStep();

            if (accumulatedTime < frameTS) {
                std::this_thread::sleep_for(frameTS - accumulatedTime);
                accumulatedTime += frameTS - accumulatedTime;
            }

            appCtx.beginFrame();

            appCtx.preUpdate();
            appCtx.update(accumulatedTime);

            appCtx.preDraw();
            appCtx.draw();

            appCtx.postDraw();

            appCtx.endFrame();

            accumulatedTime = std::chrono::duration<double, std::milli>(0.0);
        }
    }

    void Application::quit() const {
        m_mainWindow->close();
    }

    void Application::init(const std::string &path, AppStartupFlags flags) {
#ifdef DISABLE_PLUGINS
        flags |= AppStartupFlag::disablePlugins;
#endif
        BESS_INFO(
            "[Application] Initializing application, with project path: {}",
            path.empty() ? "None" : path);

        SimEngine::Drivers::Math::registerMathSimDriver();

        auto &appCtx = GAppContext::getInstance();

        appCtx.addSubSystem<Config::Settings>();
        appCtx.addSubSystem<InputSubSystem>();
        auto action_system =
            appCtx.addSubSystem<Core::ActionSystem::ActionSubSystem>();

        appCtx.addSubSystem<EventSystem::EventDispatcher>();
        appCtx.addSubSystem<Svc::WindowDropService>();
        m_mainWindow = appCtx.addSubSystem<Window>(800, 660, "Bess");
        appCtx.addSubSystem<RendererContext>();
        appCtx.addSubSystem<Assets::AssetManager>();
        appCtx.addSubSystem<Core::Animator>();

        if (flags & AppStartupFlag::disablePlugins) {
            BESS_WARN("[Application] Plugin support is disabled");
        } else {
            appCtx.addSubSystem<Svc::PluginService>();
        }

        auto session = appCtx.addSubSystem<ProjectSession>();

        appCtx.init();

        if (action_system) {
            using Core::ActionSystem::ActionDesc;
            using Core::ActionSystem::ActionExecCtx;
            using Core::ActionSystem::ActionResult;
            using Core::ActionSystem::ActionScope;
            using Core::ActionSystem::ActionTrigger;
            using Core::ActionSystem::MetaKey;

            ActionDesc desc;
            desc.name = "app.show_comp_explorer";
            desc.description = "Opens the component explorer window";
            desc.scope = ActionScope::app;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::shift)
                    .withKey(KeyCode::a)
                    .withScope(ActionScope::app),
            };
            desc.executeCB = [](ActionExecCtx) -> ActionResult {
                UI::UIMain::getPanel<UI::ComponentExplorer>()->show();
                return ActionResult::success();
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "app.hide_comp_explorer";
            desc.description = "Hides the component explorer window";
            desc.scope = ActionScope::app;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withKey(KeyCode::escape)
                    .withScope(ActionScope::app),
            };
            desc.executeCB = [](ActionExecCtx) -> ActionResult {
                UI::UIMain::getPanel<UI::ComponentExplorer>()->hide();
                return ActionResult::success();
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "app.focus_selected";
            desc.description = "Focuses the viewport camera on selected items";
            desc.scope = ActionScope::app;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withKey(KeyCode::f)
                    .withScope(ActionScope::app),
            };
            desc.executeCB = [](ActionExecCtx) -> ActionResult {
                auto panel = UI::UIMain::getTargetSceneViewportPanel();
                if (!panel) {
                    panel = UI::UIMain::getActiveSceneViewportPanel();
                }
                if (panel) {
                    panel->focusCameraOnSelected();
                }
                return ActionResult::success();
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "app.toggle_schematic_mode";
            desc.description =
                "Toggles between components view and schematic view";
            desc.scope = ActionScope::app;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withKey(KeyCode::tab)
                    .withScope(ActionScope::app),
            };
            desc.executeCB = [](ActionExecCtx) -> ActionResult {
                auto panel = UI::UIMain::getTargetSceneViewportPanel();
                if (!panel) {
                    panel = UI::UIMain::getActiveSceneViewportPanel();
                }
                if (panel) {
                    panel->toggleSchematicMode();
                }
                return ActionResult::success();
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "proj.save";
            desc.description = "Saves the current project";
            desc.scope = ActionScope::project;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::ctrl)
                    .withKey(KeyCode::s)
                    .withScope(ActionScope::project),
            };
            desc.executeCB = [](ActionExecCtx) -> ActionResult {
                Pages::MainPage::getInstance()
                    ->getState()
                    .actionFlags.saveProject = true;
                return ActionResult::success();
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "proj.open";
            desc.description = "Opens an existing project";
            desc.scope = ActionScope::project;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::ctrl)
                    .withKey(KeyCode::o)
                    .withScope(ActionScope::project),
            };
            desc.executeCB = [](ActionExecCtx) -> ActionResult {
                Pages::MainPage::getInstance()
                    ->getState()
                    .actionFlags.openProject = true;
                return ActionResult::success();
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "proj.undo";
            desc.description = "Undoes the last project transaction";
            desc.scope = ActionScope::project;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::ctrl)
                    .withKey(KeyCode::z)
                    .withScope(ActionScope::project),
            };
            desc.canExecuteCB = [](const ActionExecCtx &ctx) {
                auto sess = ctx.resolveSession();
                if (!sess) {
                    return false;
                }
                auto txn = sess->getSubSystem<ProjectTx>();
                return txn && !txn->inTransaction() && txn->canUndo();
            };
            desc.executeCB = [](ActionExecCtx ctx) -> ActionResult {
                auto sess = ctx.resolveSession();
                if (!sess) {
                    return ActionResult::failure("No active project session");
                }
                if (auto txn = sess->getSubSystem<ProjectTx>();
                    txn && !txn->inTransaction() && txn->canUndo()) {
                    txn->undo();
                    return ActionResult::success();
                }
                return ActionResult::failure("Nothing to undo");
            };
            action_system->registerAction(std::move(desc));

            desc = {};
            desc.name = "proj.redo";
            desc.description = "Redoes the last undone project transaction";
            desc.scope = ActionScope::project;
            desc.defaultTriggers = {
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::ctrl | MetaKey::shift)
                    .withKey(KeyCode::z)
                    .withScope(ActionScope::project),
                ActionTrigger::newTrigger()
                    .withMetaKey(MetaKey::ctrl)
                    .withKey(KeyCode::y)
                    .withScope(ActionScope::project),
            };
            desc.canExecuteCB = [](const ActionExecCtx &ctx) {
                auto sess = ctx.resolveSession();
                if (!sess) {
                    return false;
                }
                auto txn = sess->getSubSystem<ProjectTx>();
                return txn && !txn->inTransaction() && txn->canRedo();
            };
            desc.executeCB = [](ActionExecCtx ctx) -> ActionResult {
                auto sess = ctx.resolveSession();
                if (!sess) {
                    return ActionResult::failure("No active project session");
                }
                if (auto txn = sess->getSubSystem<ProjectTx>();
                    txn && !txn->inTransaction() && txn->canRedo()) {
                    txn->redo();
                    return ActionResult::success();
                }
                return ActionResult::failure("Nothing to redo");
            };
            action_system->registerAction(std::move(desc));
        }

        if (!path.empty()) {
            const auto status = session->load(path);
            if (!status) {
                BESS_ERROR("Could not open startup project: {}", status.msg());
            }
        } else {
            const auto status = session->newProj();
            if (!status) {
                BESS_ERROR("Could not create startup project: {}",
                           status.msg());
            }
        }

        BESS_INFO("[Application] Application initialized successfully\n");
    }

    void Application::shutdown() {
        BESS_INFO("[Application] Shutting down application");

        GAppContext::getInstance().destroy();

        // Finalize Python only after every subsystem, scene, panel, and action
        // has dropped its references to Python-backed objects.
        if (Plugins::PluginManager::isInitialized) {
            Plugins::PluginManager::getInstance().destroy();
        }

        BESS_INFO("[Application] Application shutdown complete");
    }
} // namespace Bess
