#include "bess_core/scene_v2/scene_ui_system.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene/scene_draw_context.h"
#include "bess_core/scene/scene_event.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/settings/themes.h"
#include "bess_core/sub_systems/action_system/action_sub_system.h"
#include "scene_render_utils.h"

#include <algorithm>

namespace Bess::Core::Canvas {
    namespace {
        namespace UI = ::Bess::Canvas::UI;

        void syncSubtreeDirtyFlags(const ::Bess::Canvas::SceneState &hostState,
                                   const UUID &rootId,
                                   bool &anyDirty) {
            auto *comp = hostState.getComponentByUuid(rootId);
            if (!comp) {
                return;
            }
            if (comp->getUIDirty()) {
                anyDirty = true;
                return;
            }
            for (const UUID &childId : comp->getChildComponents()) {
                syncSubtreeDirtyFlags(hostState, childId, anyDirty);
                if (anyDirty) {
                    return;
                }
            }
        }

        void markSubtreeDirty(::Bess::Canvas::SceneState &hostState,
                              const UUID &rootId) {
            auto *comp = hostState.getComponentByUuid(rootId);
            if (!comp) {
                return;
            }
            comp->setUIDirty(true);
            for (const UUID &childId : comp->getChildComponents()) {
                markSubtreeDirty(hostState, childId);
            }
        }

        size_t computePortSignature(const ISceneState &sceneState,
                                    const entt::registry &reg,
                                    entt::entity ent) {
            const auto *children = reg.try_get<ECS::Comps::Children>(ent);
            if (!children) {
                return 0;
            }
            std::vector<uint64_t> tokens;
            tokens.reserve(children->children.size());
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = sceneState.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (!port || port->isResizeTrigger || port->idx < 0) {
                    continue;
                }
                const auto *pc =
                    reg.try_get<ECS::Comps::PortConnections>(cEnt);
                const bool isConnected = pc && !pc->connections.empty();
                const uint64_t baseKey =
                    (static_cast<uint64_t>(port->dir) << 40) |
                    (static_cast<uint64_t>(port->kind) << 32) |
                    static_cast<uint64_t>(static_cast<uint32_t>(port->idx));
                uint64_t token = std::hash<uint64_t>{}(baseKey);
                if (isConnected) {
                    token ^= 0x517cc1b727220a95ULL + (token << 6) + (token >> 2);
                }
                if (const auto *lbl = reg.try_get<ECS::Comps::Label>(cEnt)) {
                    token ^= std::hash<std::string>{}(lbl->text) +
                             0x9e3779b97f4a7c15ULL + (token << 6) +
                             (token >> 2);
                }
                tokens.push_back(token);
            }
            std::ranges::sort(tokens);
            size_t hash = tokens.size();
            for (const uint64_t tok : tokens) {
                hash ^= std::hash<uint64_t>{}(tok) + 0x9e3779b97f4a7c15ULL +
                        (hash << 6) + (hash >> 2);
            }
            return hash;
        }

        float computeHeaderMinWidth(
            const entt::registry &reg,
            entt::entity ent,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            if (!renderer) {
                return 120.f;
            }
            const auto *lbl = reg.try_get<ECS::Comps::Label>(ent);
            if (!lbl || lbl->text.empty()) {
                return 120.f;
            }
            const auto textSize = renderer->measureText(
                lbl->text, {.fontSize = styles.headerFontSize});
            return std::max(120.f, (styles.paddingX * 2.f) + textSize.x + 8.f);
        }

        void restoreNodeCompactWidth(
            ISceneState &sceneState,
            entt::registry &reg,
            entt::entity ent,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer) {
            auto *tf = reg.try_get<ECS::Comps::Transform>(ent);
            if (!tf) {
                return;
            }
            const float targetW = computeHeaderMinWidth(reg, ent, renderer);
            if (std::abs(targetW - tf->scale.x) <= 0.5f) {
                return;
            }
            tf->scale.x = targetW;
            SlotsV2::relayoutNodePorts(sceneState, reg, ent, nullptr);
        }

        void autoFitNodeAndRepositionPorts(
            ISceneState &sceneState,
            entt::registry &reg,
            entt::entity ent,
            const glm::vec2 &uiSize,
            const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer,
            float customMinWidth) {
            auto *tf = reg.try_get<ECS::Comps::Transform>(ent);
            if (!tf || uiSize.x <= 0.f || uiSize.y <= 0.f) {
                return;
            }

            const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
            const float headerMinW = computeHeaderMinWidth(reg, ent, renderer);
            const float defaultMinW =
                std::max(100.f,
                         uiSize.x + (styles.paddingX * 3.f) +
                             (styles.slotRadius * 4.f));
            const float targetW =
                customMinWidth > 0.f
                    ? std::max({120.f, headerMinW, customMinWidth})
                    : std::max(headerMinW, defaultMinW);

            const auto *children = reg.try_get<ECS::Comps::Children>(ent);
            size_t inRealCount = 0;
            size_t outRealCount = 0;
            bool hasInTrigger = false;
            bool hasOutTrigger = false;
            if (children) {
                for (const UUID &childId : children->children) {
                    const entt::entity cEnt = sceneState.findEntity(childId);
                    if (cEnt == entt::null || !reg.valid(cEnt)) {
                        continue;
                    }
                    const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                    if (!port) {
                        continue;
                    }
                    if (port->dir == ::Bess::SimEngine::PortDirection::input) {
                        if (port->isResizeTrigger) {
                            hasInTrigger = true;
                        } else if (port->idx >= 0) {
                            ++inRealCount;
                        }
                    } else if (port->dir ==
                               ::Bess::SimEngine::PortDirection::output) {
                        if (port->isResizeTrigger) {
                            hasOutTrigger = true;
                        } else if (port->idx >= 0) {
                            ++outRealCount;
                        }
                    }
                }
            }

            const size_t maxVisualRows = std::max<size_t>(
                1,
                std::max(inRealCount + (hasInTrigger ? 1u : 0u),
                         outRealCount + (hasOutTrigger ? 1u : 0u)));
            const float targetH = std::max(
                SlotsV2::computeNodeHeightForRows(maxVisualRows),
                styles.headerHeight + (styles.paddingY * 2.f) + uiSize.y);

            const bool widthChanged =
                customMinWidth > 0.f ? (std::abs(targetW - tf->scale.x) > 0.5f)
                                     : (targetW > tf->scale.x + 0.5f);
            const bool heightChanged = std::abs(targetH - tf->scale.y) > 0.5f;
            if (!widthChanged && !heightChanged) {
                return;
            }

            if (widthChanged) {
                tf->scale.x = targetW;
            }

            SlotsV2::relayoutNodePorts(sceneState, reg, ent, nullptr, targetH);
        }
    } // namespace

    SceneUISystem::~SceneUISystem() {
        destroy();
    }

    void SceneUISystem::init(const std::shared_ptr<ISceneState> &sceneState) {
        destroy();

        m_destroying = false;
        m_uiHostState.setRuntimeIdBase(kUIRuntimeIdBase);
        m_uiHostState.clear();
        m_overlayRootIds.clear();
        m_theme = resolveTheme();

        NodeUIRegistry::instance().registerBuiltinProviders();
        m_lastRegistryVersion = NodeUIRegistry::instance().version();

        m_boundSceneState = sceneState;
        if (sceneState) {
            sceneState->getRegistry()
                .on_destroy<ECS::Comps::EntityUI>()
                .connect<&SceneUISystem::onEntityUIDestroy>(this);
            m_hooksAttached = true;
        }
    }

    void SceneUISystem::destroy() {
        m_destroying = true;

        if (m_hooksAttached) {
            if (auto state = m_boundSceneState.lock()) {
                state->getRegistry()
                    .on_destroy<ECS::Comps::EntityUI>()
                    .disconnect<&SceneUISystem::onEntityUIDestroy>(this);
            }
            m_hooksAttached = false;
        }
        m_boundSceneState.reset();

        ::Bess::Canvas::SceneLifecycleContext lifeCtx{};
        lifeCtx.sceneState = &m_uiHostState;
        m_uiLayer.destroy(lifeCtx);

        m_overlayRootIds.clear();
        m_uiHostState.clear();
        m_destroying = false;
    }

    void SceneUISystem::onEntityUIDestroy(entt::registry &reg,
                                          entt::entity ent) {
        if (m_destroying) {
            return;
        }
        const auto &ui = reg.get<ECS::Comps::EntityUI>(ent);
        unmountRootWidget(ui.rootWidgetId);
    }

    void SceneUISystem::unmountRootWidget(const UUID &rootWidgetId) {
        if (rootWidgetId == UUID::null ||
            !m_uiHostState.isComponentValid(rootWidgetId)) {
            return;
        }
        m_uiHostState.removeComponent(rootWidgetId, UUID::master);
    }

    std::shared_ptr<Core::Style::BessTheme> SceneUISystem::resolveTheme() {
        auto current = ::Bess::Config::Themes::getCurrentTheme();
        if (!current) {
            current = Core::Style::BessTheme::defaultDarkTheme();
        }
        return current;
    }

    void SceneUISystem::update(TimeMs ts) {
        ::Bess::Canvas::SceneUpdateContext updateCtx{};
        updateCtx.sceneState = &m_uiHostState;
        m_uiLayer.update(ts, updateCtx);
    }

    void SceneUISystem::syncEntities(
        ISceneState &sceneState,
        const UUID &sceneId,
        uint64_t simRevision,
        const std::shared_ptr<Core::Renderer::IRenderer2D> &renderer,
        const HashMap<entt::entity, float> *entityBaseZ) {
        auto &reg = sceneState.getRegistry();
        auto &registry = NodeUIRegistry::instance();
        registry.registerBuiltinProviders();

        auto activeTheme = resolveTheme();
        const bool themeChanged = activeTheme != m_theme;
        if (themeChanged) {
            m_theme = activeTheme;
        }

        const uint64_t currentRegVersion = registry.version();
        const bool providersChanged =
            currentRegVersion != m_lastRegistryVersion;
        m_lastRegistryVersion = currentRegVersion;

        auto &appCtx = GAppContext::getInstance();
        auto actions =
            appCtx.hasSubSystem<ActionSystem::ActionSubSystem>()
                ? appCtx.getSubSystem<ActionSystem::ActionSubSystem>()
                : nullptr;
        auto session = appCtx.hasSubSystem<ProjectSession>()
                           ? appCtx.getSubSystem<ProjectSession>()
                           : nullptr;

        const auto providersSnapshot = registry.snapshotProviders();

        // Reconcile mounted EntityUI entries when providers change: only strip
        // entities whose resolved provider disappeared, switched, or was
        // re-registered with a new version.
        if (providersChanged) {
            std::vector<entt::entity> toStrip;
            auto mountedView = reg.view<ECS::Comps::EntityUI>();
            for (const auto ent : mountedView) {
                const auto &ui = mountedView.get<ECS::Comps::EntityUI>(ent);
                const auto resolved =
                    providersSnapshot
                        ? NodeUIRegistry::resolveFromSnapshot(
                              *providersSnapshot, reg, ent)
                        : nullptr;
                if (!resolved || resolved->id != ui.providerId ||
                    resolved->registrationVersion != ui.providerVersion) {
                    toStrip.push_back(ent);
                }
            }
            for (const auto ent : toStrip) {
                reg.remove<ECS::Comps::EntityUI>(ent);
            }
        }

        auto candidateView =
            reg.view<ECS::Comps::Id, ECS::Comps::Transform>(
                entt::exclude<ECS::Comps::Parent>);

        for (const auto ent : candidateView) {
            const auto provider =
                providersSnapshot
                    ? NodeUIRegistry::resolveFromSnapshot(
                          *providersSnapshot, reg, ent)
                    : nullptr;
            auto *existingUI = reg.try_get<ECS::Comps::EntityUI>(ent);

            if (!provider) {
                if (existingUI) {
                    reg.remove<ECS::Comps::EntityUI>(ent);
                }
                continue;
            }

            const UUID entityId = candidateView.get<ECS::Comps::Id>(ent).id;
            NodeUICtx uiCtx{
                .sceneState = &sceneState,
                .sceneId = sceneId,
                .entity = ent,
                .entityId = entityId,
                .uiHostState = &m_uiHostState,
                .theme = m_theme,
                .renderer = renderer,
                .actions = actions,
                .session = session,
                .themeChanged = themeChanged,
            };

            const size_t portSig = computePortSignature(sceneState, reg, ent);
            bool rebuilt = false;

            // Mount or rebuild if provider changed, re-registered, port layout
            // changed, or the widget root went missing.
            if (!existingUI || existingUI->providerId != provider->id ||
                existingUI->providerVersion != provider->registrationVersion ||
                existingUI->portSignature != portSig ||
                existingUI->rootWidgetId == UUID::null ||
                !m_uiHostState.isComponentValid(existingUI->rootWidgetId)) {
                if (existingUI) {
                    unmountRootWidget(existingUI->rootWidgetId);
                }
                auto built = provider->build(uiCtx);
                if (!built) {
                    if (existingUI) {
                        reg.remove<ECS::Comps::EntityUI>(ent);
                        if (provider->autoFitEntityScale) {
                            restoreNodeCompactWidth(
                                sceneState, reg, ent, renderer);
                        }
                    }
                    continue;
                }
                if (!m_uiHostState.isComponentValid(built->getUuid())) {
                    m_uiHostState.addComponent(built, true, false);
                }
                existingUI = &reg.emplace_or_replace<ECS::Comps::EntityUI>(ent);
                existingUI->rootWidgetId = built->getUuid();
                existingUI->providerId = provider->id;
                existingUI->syncedRevision = 0;
                existingUI->providerVersion = provider->registrationVersion;
                existingUI->portSignature = portSig;
                existingUI->layoutDirty = true;
                existingUI->forceSync = true;
                rebuilt = true;
            }

            auto *rootComp = dynamic_cast<UI::UISceneComponent *>(
                m_uiHostState.getComponentByUuid(existingUI->rootWidgetId));
            if (!rootComp) {
                continue;
            }

            if (provider->sync &&
                (provider->syncEveryFrame || existingUI->forceSync ||
                 themeChanged || existingUI->syncedRevision != simRevision)) {
                provider->sync(uiCtx, *rootComp, simRevision);
                existingUI->syncedRevision = simRevision;
                existingUI->forceSync = false;
            }

            if (themeChanged) {
                markSubtreeDirty(m_uiHostState, existingUI->rootWidgetId);
                existingUI->layoutDirty = true;
            }

            if (!renderer) {
                continue;
            }

            bool subtreeDirty = existingUI->layoutDirty ||
                                rootComp->getUINode() == nullptr;
            if (!subtreeDirty) {
                syncSubtreeDirtyFlags(
                    m_uiHostState, existingUI->rootWidgetId, subtreeDirty);
            }

            if (subtreeDirty) {
                ::Bess::SceneUIPrepareCtx prepCtx{
                    .sceneState = &m_uiHostState,
                    .renderer = renderer,
                    .parentNode = nullptr,
                    .theme = m_theme,
                };
                rootComp->prepareUI(prepCtx);
                if (auto *node = rootComp->getUINode()) {
                    node->measure(*m_uiHostState.getUINodeRegistry(),
                                  UUID::null);
                }
                existingUI->layoutDirty = false;
            }

            if (auto *node = rootComp->getUINode()) {
                if (provider->autoFitEntityScale &&
                    (rebuilt || subtreeDirty)) {
                    const float customMinW =
                        provider->computeMinNodeWidth
                            ? provider->computeMinNodeWidth(uiCtx, *rootComp)
                            : 0.f;
                    autoFitNodeAndRepositionPorts(sceneState,
                                                  reg,
                                                  ent,
                                                  node->getDrawSize(),
                                                  renderer,
                                                  customMinW);
                }

                glm::vec3 anchorPos{0.f};
                if (provider->computeAnchorPos) {
                    anchorPos = provider->computeAnchorPos(uiCtx, *rootComp);
                } else {
                    const auto &tf =
                        candidateView.get<ECS::Comps::Transform>(ent);
                    const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
                    anchorPos = {
                        tf.position.x,
                        tf.position.y + (styles.headerHeight * 0.5f),
                        tf.position.z + kMountedUIOffsetZ,
                    };
                }

                if (entityBaseZ) {
                    if (const auto it = entityBaseZ->find(ent);
                        it != entityBaseZ->end()) {
                        anchorPos.z = it->second + kMountedUIOffsetZ;
                    }
                }

                const glm::vec3 prevAnchor = rootComp->getTransform().position;
                const bool anchorChanged =
                    std::abs(prevAnchor.x - anchorPos.x) > 1e-3f ||
                    std::abs(prevAnchor.y - anchorPos.y) > 1e-3f ||
                    std::abs(prevAnchor.z - anchorPos.z) > 1e-5f;
                if (rebuilt || subtreeDirty || anchorChanged) {
                    rootComp->getTransform().position = anchorPos;
                    node->setPos({anchorPos.x, anchorPos.y});
                    node->setZVal(anchorPos.z);
                    node->measure(*m_uiHostState.getUINodeRegistry(),
                                  UUID::null);
                }
            }
        }
    }

    void SceneUISystem::drawMounted(ISceneState &sceneState, View2D &view) {
        if (!view.renderer) {
            return;
        }

        ::Bess::SceneDrawContext drawCtx{
            .sceneState = &m_uiHostState,
            .renderer = view.renderer,
            .camera = view.camera,
            .viewportId = view.viewportCtx ? view.viewportCtx->viewportId : 0,
            .isSchematicMode = false,
            .viewportCtx = view.viewportCtx,
        };

        const auto frustum =
            SceneRenderUtils::WorldFrustum2D::fromCamera(view.camera);
        auto &reg = sceneState.getRegistry();
        auto uiView = reg.view<ECS::Comps::EntityUI>();
        for (const auto ent : uiView) {
            if (const auto *tf = reg.try_get<ECS::Comps::Transform>(ent);
                tf &&
                !frustum.intersectsCenterSize({tf->position.x, tf->position.y},
                                              tf->scale)) {
                continue;
            }
            const auto &ui = uiView.get<ECS::Comps::EntityUI>(ent);
            auto *rootComp =
                m_uiHostState.getComponentByUuid(ui.rootWidgetId);
            if (rootComp) {
                rootComp->draw(drawCtx);
            }
        }

        // Prepare and draw any standalone overlay roots (context menus, HUDs).
        for (const UUID &overlayId : m_overlayRootIds) {
            auto *overlay = dynamic_cast<UI::UISceneComponent *>(
                m_uiHostState.getComponentByUuid(overlayId));
            if (!overlay) {
                continue;
            }
            bool dirty = overlay->getUINode() == nullptr;
            if (!dirty) {
                syncSubtreeDirtyFlags(m_uiHostState, overlayId, dirty);
            }
            if (dirty) {
                ::Bess::SceneUIPrepareCtx prepCtx{
                    .sceneState = &m_uiHostState,
                    .renderer = view.renderer,
                    .parentNode = nullptr,
                    .theme = m_theme,
                };
                overlay->prepareUI(prepCtx);
                if (auto *node = overlay->getUINode()) {
                    node->measure(*m_uiHostState.getUINodeRegistry(),
                                  UUID::null);
                }
            }
            overlay->draw(drawCtx);
        }
    }

    void SceneUISystem::draw(ISceneState &sceneState,
                             const UUID &sceneId,
                             View2D &view,
                             uint64_t simRevision) {
        if (!view.renderer) {
            return;
        }
        syncEntities(sceneState, sceneId, simRevision, view.renderer);
        drawMounted(sceneState, view);
    }

    UIInputResult
    SceneUISystem::handleInput(const InputSubSystem &inp,
                               const ::Bess::Canvas::ViewportUpdateContext &ctx,
                               const PickingId &pickingId) {
        UIInputResult result{};

        ::Bess::Canvas::SceneEventContext evtCtx{};
        evtCtx.sceneState = &m_uiHostState;
        evtCtx.camera = ctx.camera;
        evtCtx.viewportCtx = ctx.viewportCtx;

        const auto &frame = inp.getFrameInpState();
        const bool isCtrl = inp.isCtrlPressed();
        const bool isShift = inp.isShiftPressed();
        const bool isAlt = inp.isAltPressed();

        const glm::vec2 screenMouse =
            ctx.viewportCtx ? ctx.viewportCtx->inputCtx.mousePos
                            : inp.getMouseMoveState().pos;
        const glm::vec2 worldMouse =
            ctx.camera ? ctx.camera->toWorldPos(screenMouse) : screenMouse;

        // Route keyboard & text input first when a text/scalar widget has focus.
        if (hasFocusedWidget() &&
            (frame.hasKeyEvent || frame.hasTextInputEvent)) {
            for (const auto &kEvt : frame.keyboardEvents) {
                ::Bess::Canvas::SceneEvent evt{};
                evt.isCtrlPressed = isCtrl;
                evt.isShiftPressed = isShift;
                evt.isAltPressed = isAlt;
                evt.pickingId = pickingId;

                if (kEvt.type == KeyboardInputEvent::Type::key) {
                    evt.type = ::Bess::Canvas::SceneEvent::Type::key;
                    evt.data.keyPress = {
                        .keycode = kEvt.key.key,
                        .action = kEvt.key.action,
                    };
                } else {
                    evt.type = ::Bess::Canvas::SceneEvent::Type::textInput;
                    evt.data.textInput = {
                        .codepoint = kEvt.text.codepoint,
                    };
                }

                if (m_uiLayer.handleEvent(evt, evtCtx) ==
                    ::Bess::Canvas::EventResult::Consumed) {
                    result.consumedKeyboard = true;
                }
            }
            // Keep keyboard focused on the active widget so scene hotkeys
            // don't fire mid-edit.
            if (hasFocusedWidget()) {
                result.consumedKeyboard = true;
            }
        }

        if (frame.hasMouseBtnEvent) {
            ::Bess::Canvas::SceneEvent evt{};
            evt.type = ::Bess::Canvas::SceneEvent::Type::mouseButton;
            evt.isCtrlPressed = isCtrl;
            evt.isShiftPressed = isShift;
            evt.isAltPressed = isAlt;
            evt.pickingId = pickingId;
            evt.data.mouseButton = {
                .button = frame.mouseBtnState.button,
                .action = frame.mouseBtnState.action,
                .pos = worldMouse,
            };
            if (m_uiLayer.handleEvent(evt, evtCtx) ==
                ::Bess::Canvas::EventResult::Consumed) {
                result.consumedPointer = true;
            }
        }

        if (frame.hasMouseMoved) {
            ::Bess::Canvas::SceneEvent evt{};
            evt.type = ::Bess::Canvas::SceneEvent::Type::mouseMove;
            evt.isCtrlPressed = isCtrl;
            evt.isShiftPressed = isShift;
            evt.isAltPressed = isAlt;
            evt.pickingId = pickingId;
            evt.data.mouseMove = {
                .pos = worldMouse,
                .delta = inp.getMouseMoveState().delta,
                .viewportPos = screenMouse,
            };
            if (m_uiLayer.handleEvent(evt, evtCtx) ==
                ::Bess::Canvas::EventResult::Consumed) {
                result.consumedPointer = true;
            }
        }

        if (frame.hasMouseWheelScrolled) {
            ::Bess::Canvas::SceneEvent evt{};
            evt.type = ::Bess::Canvas::SceneEvent::Type::mouseWheel;
            evt.isCtrlPressed = isCtrl;
            evt.isShiftPressed = isShift;
            evt.isAltPressed = isAlt;
            evt.pickingId = pickingId;
            evt.data.mouseWheel = {
                .pos = worldMouse,
                .delta = inp.getMouseWheelState().offset,
                .viewportPos = screenMouse,
            };
            if (m_uiLayer.handleEvent(evt, evtCtx) ==
                ::Bess::Canvas::EventResult::Consumed) {
                result.consumedPointer = true;
            }
        }

        // Keep widget hover cursors active on stationary frames when
        // UIComponentsLayer::handleMouseMove does not run.
        if (ctx.viewportCtx &&
            ctx.viewportCtx->inputCtx.cursorRequest.cursor ==
                Viewport::SceneCursor::inherit &&
            isUIPickingId(pickingId)) {
            if (auto comp = m_uiHostState.getComponentByPickingId(pickingId)) {
                if (auto *uiComp =
                        dynamic_cast<UI::UISceneComponent *>(comp.get())) {
                    const bool passive =
                        (pickingId.info &
                         PickingId::InfoFlags::passiveCursor) != 0u;
                    ctx.viewportCtx->inputCtx.requestCursor(
                        passive ? Viewport::SceneCursor::normal
                                : uiComp->getCursor(),
                        20);
                }
            }
        }

        return result;
    }

    void SceneUISystem::mountOverlay(
        const std::shared_ptr<::Bess::Canvas::UI::UISceneComponent> &root) {
        if (!root) {
            return;
        }
        if (!m_uiHostState.isComponentValid(root->getUuid())) {
            m_uiHostState.addComponent(root, true, false);
        }
        if (std::ranges::find(m_overlayRootIds, root->getUuid()) ==
            m_overlayRootIds.end()) {
            m_overlayRootIds.push_back(root->getUuid());
        }
    }

    void SceneUISystem::unmountOverlay(const UUID &rootId) {
        std::erase(m_overlayRootIds, rootId);
        unmountRootWidget(rootId);
    }

    bool SceneUISystem::isUIPickingId(const PickingId &id) const {
        if (!id.isValid() || id.runtimeId < kUIRuntimeIdBase) {
            return false;
        }
        return m_uiHostState.getComponentByPickingId(id) != nullptr;
    }

    bool SceneUISystem::hasFocusedWidget() const {
        auto *focused = m_uiHostState.getFocusedUIComponentPtr();
        return focused != nullptr && focused->wantsKeyboardInput();
    }

    void SceneUISystem::clearFocus() {
        m_uiHostState.clearUIFocus({.sceneState = &m_uiHostState});
    }
} // namespace Bess::Core::Canvas
