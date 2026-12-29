#include "bess_core/scene_v2/slot_ops.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/component_extension_registry.h"
#include "bess_core/scene_v2/connection_ops.h"
#include "bess_core/scene_v2/module_ops.h"
#include "common/logger.h"
#include "component_catalog.h"
#include "simulation_engine.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>
#include <vector>

namespace Bess::Core::Canvas {
    std::string formatPortState(const ::Bess::SimEngine::PortState &state,
                                PortStateFormat format) {
        switch (state.signalKind) {
        case ::Bess::SimEngine::SignalKind::digital:
            if (format == PortStateFormat::verbose) {
                switch (state.getLogicState()) {
                case ::Bess::SimEngine::LogicState::high:
                    return "High (1)";
                case ::Bess::SimEngine::LogicState::low:
                    return "Low (0)";
                case ::Bess::SimEngine::LogicState::high_z:
                    return "High-Z (Z)";
                case ::Bess::SimEngine::LogicState::unknown:
                    return "Unknown (X)";
                }
                return "Low (0)";
            }
            switch (state.getLogicState()) {
            case ::Bess::SimEngine::LogicState::high:
                return "1";
            case ::Bess::SimEngine::LogicState::low:
                return "0";
            case ::Bess::SimEngine::LogicState::high_z:
                return "Z";
            case ::Bess::SimEngine::LogicState::unknown:
                return "X";
            }
            return "0";
        case ::Bess::SimEngine::SignalKind::scalar:
            return format == PortStateFormat::badge
                       ? std::format("{:.3g}", state.scalarValue)
                       : std::format("{:.4g}", state.scalarValue);
        case ::Bess::SimEngine::SignalKind::string:
            if (format == PortStateFormat::badge &&
                state.stringValue.size() > 8) {
                return state.stringValue.substr(0, 6) + "..";
            }
            return state.stringValue.empty() ? "\"\"" : state.stringValue;
        case ::Bess::SimEngine::SignalKind::vector:
            return format == PortStateFormat::verbose
                       ? std::format("[{} items]", state.vectorValue.size())
                       : std::format("[{}]", state.vectorValue.size());
        case ::Bess::SimEngine::SignalKind::none:
            break;
        }
        return "--";
    }
} // namespace Bess::Core::Canvas

namespace Bess::Core::Canvas::SlotsV2 {
    namespace {
        using ::Bess::SimEngine::PortDescriptor;
        using ::Bess::SimEngine::PortDirection;
        using ::Bess::SimEngine::PortRef;
        using ::Bess::SimEngine::SignalKind;

        PortDirection oppositeDir(PortDirection dir) {
            return dir == PortDirection::input ? PortDirection::output
                                               : PortDirection::input;
        }

        PortDescriptor
        descriptorFor(const ::Bess::SimEngine::Drivers::CompDef &def,
                      PortDirection dir) {
            return dir == PortDirection::input
                       ? def.getInputPortDescriptor()
                       : def.getOutputPortDescriptor();
        }

        std::pair<entt::entity, UUID>
        findRealPortByIndex(const ISceneState &state,
                            const entt::registry &reg,
                            entt::entity nodeEnt,
                            PortDirection dir,
                            int targetIdx) {
            const auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt);
            if (!children || targetIdx < 0) {
                return {entt::null, UUID::null};
            }
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = state.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (port && !port->isResizeTrigger && port->dir == dir &&
                    port->idx == targetIdx) {
                    return {cEnt, childId};
                }
            }
            return {entt::null, UUID::null};
        }

        UUID spawnRealPortEntity(entt::registry &reg,
                                 const UUID &parentId,
                                 entt::entity parentEnt,
                                 const UUID &simId,
                                 PortDirection dir,
                                 SignalKind kind,
                                 int idx,
                                 const std::string &name,
                                 const glm::vec3 &localPos,
                                 TxnContext *txnCtx) {
            const entt::entity portEnt = reg.create();
            auto &idComp = reg.emplace<ECS::Comps::Id>(portEnt);
            const UUID portId = idComp.id;
            auto &lblComp = reg.emplace<ECS::Comps::Label>(portEnt, name);
            auto &tfComp = reg.emplace<ECS::Comps::Transform>(
                portEnt, glm::vec2(4.f, 4.f), localPos, 0.f);
            auto &parentComp =
                reg.emplace<ECS::Comps::Parent>(portEnt, parentId, parentEnt);
            auto &portComp = reg.emplace<ECS::Comps::Port>(
                portEnt, dir, kind, simId, idx, false);
            auto &connsComp =
                reg.emplace<ECS::Comps::PortConnections>(portEnt);

            if (txnCtx && txnCtx->started) {
                auto recordCreate = [&]<typename TComp>(TComp &comp) {
                    auto ch =
                        txnCtx->initChange<TComp>(portId, ChangeType::create);
                    ch.valPtr = &comp;
                    txnCtx->submitChange(ch);
                };
                recordCreate(idComp);
                recordCreate(lblComp);
                recordCreate(tfComp);
                recordCreate(parentComp);
                recordCreate(portComp);
                recordCreate(connsComp);
            }

            return portId;
        }
    } // namespace

    std::vector<entt::entity> collectOrderedPorts(const ISceneState &state,
                                                  const entt::registry &reg,
                                                  entt::entity nodeEnt,
                                                  PortDirection dir) {
        std::vector<std::pair<int, entt::entity>> indexed;
        const auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt);
        if (!children) {
            return {};
        }
        for (const UUID &childId : children->children) {
            const entt::entity cEnt = state.findEntity(childId);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
            if (port && !port->isResizeTrigger && port->dir == dir &&
                port->idx >= 0) {
                indexed.emplace_back(port->idx, cEnt);
            }
        }
        std::ranges::sort(indexed, [](const auto &a, const auto &b) {
            return a.first < b.first;
        });
        std::vector<entt::entity> out;
        out.reserve(indexed.size());
        for (const auto &[_, e] : indexed) {
            out.push_back(e);
        }
        return out;
    }

    size_t countVisualRows(const PortDescriptor &desc) {
        const bool hasTrigger =
            desc.isResizeable &&
            desc.resizePortSpec().signalKind != SignalKind::none;
        return desc.portCount() + (hasTrigger ? 1u : 0u);
    }

    float computeNodeHeightForRows(size_t maxVisualRows) {
        const size_t rows = std::max<size_t>(1, maxVisualRows);
        const auto &styles = ::Bess::Canvas::Styles::componentStyles;
        return (static_cast<float>(rows) *
                ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE) +
               styles.headerHeight + (styles.paddingY * 2.f);
    }

    float computeNodeMinWidth(float headerTextW,
                              float maxInLabelW,
                              float maxOutLabelW,
                              bool hasIn,
                              bool hasOut,
                              bool showOutputIndicator,
                              float extraBodyW) {
        const auto &styles = ::Bess::Canvas::Styles::simCompStyles;
        const float headerMinW = headerTextW + (styles.paddingX * 2.f);
        const float leftColW =
            hasIn ? ((styles.slotRadius * 2.f) +
                     (maxInLabelW > 0.f ? (4.f + maxInLabelW) : 0.f))
                  : 0.f;
        float rightColW =
            hasOut ? ((styles.slotRadius * 2.f) +
                      (maxOutLabelW > 0.f ? (4.f + maxOutLabelW) : 0.f))
                   : 0.f;
        if (showOutputIndicator) {
            rightColW += 18.f;
        }
        return std::max({100.f,
                         headerMinW,
                         leftColW + rightColW + extraBodyW +
                             (styles.paddingX * 2.f) + 12.f});
    }

    float computeMinNodeWidth(const ISceneState &state,
                              const entt::registry &reg,
                              entt::entity nodeEnt) {
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return 100.f;
        }
        constexpr float kHeaderCharW = 7.5f;
        constexpr float kPortCharW = 6.5f;

        const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        const auto ext =
            (handle && handle->def)
                ? ComponentExtensionRegistry::instance().findForCompDef(
                      handle->def->getName())
                : nullptr;

        std::string headerText;
        if (const auto *lbl = reg.try_get<ECS::Comps::Label>(nodeEnt);
            lbl && !lbl->text.empty()) {
            headerText = lbl->text;
        } else if (handle && handle->def) {
            headerText = handle->def->getName();
        }
        const float iconExtraW = (ext && !ext->icon.empty()) ? 16.f : 0.f;
        const float headerTextW =
            (static_cast<float>(headerText.size()) * kHeaderCharW) + iconExtraW;

        float maxInLabelW = 0.f;
        float maxOutLabelW = 0.f;
        bool hasIn = false;
        bool hasOut = false;
        if (const auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt)) {
            for (const UUID &childId : children->children) {
                const entt::entity cEnt = state.findEntity(childId);
                if (cEnt == entt::null || !reg.valid(cEnt)) {
                    continue;
                }
                const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
                if (!port) {
                    continue;
                }
                const auto *pLbl = reg.try_get<ECS::Comps::Label>(cEnt);
                const float w =
                    (pLbl && !pLbl->text.empty())
                        ? (static_cast<float>(pLbl->text.size()) * kPortCharW)
                        : 0.f;
                if (port->dir == PortDirection::input) {
                    hasIn = true;
                    maxInLabelW = std::max(maxInLabelW, w);
                } else if (port->dir == PortDirection::output) {
                    hasOut = true;
                    maxOutLabelW = std::max(maxOutLabelW, w);
                }
            }
        }

        const bool showOutputIndicator =
            handle && handle->def &&
            handle->def->getBehaviorType() ==
                ::Bess::SimEngine::ComponentBehaviorType::output &&
            !(ext && ext->suppressDefaultOutputIndicators);
        const float extraBodyW = ext ? ext->minBodySize.x : 0.f;

        return computeNodeMinWidth(headerTextW,
                                   maxInLabelW,
                                   maxOutLabelW,
                                   hasIn,
                                   hasOut,
                                   showOutputIndicator,
                                   extraBodyW);
    }

    bool canGrowSide(const ::Bess::SimEngine::Drivers::CompDef &def,
                     PortDirection dir,
                     size_t count) {
        if (count == 0 ||
            (dir != PortDirection::input && dir != PortDirection::output)) {
            return false;
        }
        const auto desc = descriptorFor(def, dir);
        if (!desc.isResizeable || desc.portCount() >= kMaxResizablePorts ||
            count > (kMaxResizablePorts - desc.portCount())) {
            return false;
        }
        if (desc.resizePortSpec().signalKind == SignalKind::none) {
            return false;
        }
        if (def.keepsIOCountEqual()) {
            const auto oppDesc = descriptorFor(def, oppositeDir(dir));
            if (oppDesc.portCount() >= kMaxResizablePorts ||
                count > (kMaxResizablePorts - oppDesc.portCount())) {
                return false;
            }
        }
        return true;
    }

    size_t
    resolveMinAutoShrinkCount(const ::Bess::SimEngine::Drivers::CompDef &def,
                              PortDirection dir) {
        if (!def.getName().empty()) {
            if (const auto catalogDef =
                    ::Bess::SimEngine::ComponentCatalog::instance()
                        .getComponentDefinition(def.getName())) {
                const auto catalogDesc = descriptorFor(*catalogDef, dir);
                if (catalogDesc.portCount() > 0) {
                    return catalogDesc.portCount();
                }
            }
        }
        return 1;
    }

    bool isPortConnectedOrProbed(const ISceneState &state,
                                 const entt::registry &reg,
                                 entt::entity portEnt,
                                 const UUID &portId) {
        (void)state;
        if (portEnt == entt::null || !reg.valid(portEnt) ||
            portId == UUID::null) {
            return false;
        }
        if (const auto *pc =
                reg.try_get<ECS::Comps::PortConnections>(portEnt);
            pc && !pc->connections.empty()) {
            return true;
        }
        auto probeView = reg.view<ECS::Comps::PortProbe>();
        for (const auto probeEnt : probeView) {
            if (probeView.get<ECS::Comps::PortProbe>(probeEnt).probedPortId ==
                portId) {
                return true;
            }
        }
        auto monView = reg.view<ECS::Comps::MonitorNode>();
        for (const auto monEnt : monView) {
            if (monView.get<ECS::Comps::MonitorNode>(monEnt)
                    .probedPortIds.contains(portId)) {
                return true;
            }
        }
        return false;
    }

    bool canShrinkSide(const ISceneState &state,
                       const entt::registry &reg,
                       entt::entity nodeEnt,
                       PortDirection dir,
                       bool allowDisconnect,
                       size_t minCount,
                       size_t count) {
        if (count == 0 || nodeEnt == entt::null || !reg.valid(nodeEnt) ||
            (dir != PortDirection::input && dir != PortDirection::output)) {
            return false;
        }
        const auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        if (!handle || handle->simId == UUID::null || !handle->def) {
            return false;
        }

        const size_t effectiveMin = std::max<size_t>(1, minCount);
        const auto desc = descriptorFor(*handle->def, dir);
        if (!desc.isResizeable || desc.portCount() < effectiveMin + count) {
            return false;
        }

        for (size_t step = 0; step < count; ++step) {
            const int trailingIdx =
                static_cast<int>(desc.portCount() - 1 - step);
            const auto [trailingEnt, trailingId] =
                findRealPortByIndex(state, reg, nodeEnt, dir, trailingIdx);
            if (trailingEnt == entt::null) {
                return false;
            }
            if (!allowDisconnect &&
                isPortConnectedOrProbed(state, reg, trailingEnt, trailingId)) {
                return false;
            }
        }

        if (handle->def->keepsIOCountEqual()) {
            const auto oppDir = oppositeDir(dir);
            const auto oppDesc = descriptorFor(*handle->def, oppDir);
            if (oppDesc.portCount() < effectiveMin + count) {
                return false;
            }
            for (size_t step = 0; step < count; ++step) {
                const int oppIdx =
                    static_cast<int>(oppDesc.portCount() - 1 - step);
                const auto [oppEnt, oppId] =
                    findRealPortByIndex(state, reg, nodeEnt, oppDir, oppIdx);
                if (oppEnt == entt::null) {
                    return false;
                }
                if (!allowDisconnect &&
                    isPortConnectedOrProbed(state, reg, oppEnt, oppId)) {
                    return false;
                }
            }
        }

        return true;
    }

    void relayoutNodePorts(ISceneState &state,
                           entt::registry &reg,
                           entt::entity nodeEnt,
                           TxnContext *txnCtx,
                           float minHeight,
                           bool keepTopFixed) {
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return;
        }
        auto *tf = reg.try_get<ECS::Comps::Transform>(nodeEnt);
        const auto *idComp = reg.try_get<ECS::Comps::Id>(nodeEnt);
        const auto *children = reg.try_get<ECS::Comps::Children>(nodeEnt);
        if (!tf || !idComp || !children) {
            return;
        }

        std::vector<std::pair<int, std::pair<entt::entity, UUID>>> inReal;
        std::vector<std::pair<int, std::pair<entt::entity, UUID>>> outReal;
        std::pair<entt::entity, UUID> inTrigger{entt::null, UUID::null};
        std::pair<entt::entity, UUID> outTrigger{entt::null, UUID::null};

        for (const UUID &childId : children->children) {
            const entt::entity cEnt = state.findEntity(childId);
            if (cEnt == entt::null || !reg.valid(cEnt)) {
                continue;
            }
            const auto *port = reg.try_get<ECS::Comps::Port>(cEnt);
            if (!port) {
                continue;
            }
            if (port->dir == PortDirection::input) {
                if (port->isResizeTrigger) {
                    inTrigger = {cEnt, childId};
                } else if (port->idx >= 0) {
                    inReal.push_back({port->idx, {cEnt, childId}});
                }
            } else if (port->dir == PortDirection::output) {
                if (port->isResizeTrigger) {
                    outTrigger = {cEnt, childId};
                } else if (port->idx >= 0) {
                    outReal.push_back({port->idx, {cEnt, childId}});
                }
            }
        }

        auto byIdx = [](const auto &a, const auto &b) {
            return a.first < b.first;
        };
        std::ranges::sort(inReal, byIdx);
        std::ranges::sort(outReal, byIdx);

        const size_t inRows =
            inReal.size() + (inTrigger.first != entt::null ? 1u : 0u);
        const size_t outRows =
            outReal.size() + (outTrigger.first != entt::null ? 1u : 0u);
        const size_t maxRows = std::max<size_t>(1, std::max(inRows, outRows));
        const float targetHeight =
            std::max(minHeight, computeNodeHeightForRows(maxRows));
        const float minWidth = computeMinNodeWidth(state, reg, nodeEnt);
        const float targetWidth = std::max(tf->scale.x, minWidth);

        if (std::abs(tf->scale.x - targetWidth) > 0.01f ||
            std::abs(tf->scale.y - targetHeight) > 0.01f) {
            const float oldHeight = tf->scale.y;
            TxnChange tfChange;
            if (txnCtx && txnCtx->started) {
                tfChange = txnCtx->initChange<ECS::Comps::Transform>(
                    idComp->id, ChangeType::update);
            }
            tf->scale.x = targetWidth;
            tf->scale.y = targetHeight;
            // Keep the top edge and existing upper ports fixed while the node
            // grows or shrinks downward.
            if (keepTopFixed) {
                tf->position.y += (targetHeight - oldHeight) * 0.5f;
            }
            if (txnCtx && txnCtx->started) {
                tfChange.valPtr = tf;
                txnCtx->submitChange(tfChange);
            }
        }

        const auto &styles = ::Bess::Canvas::Styles::componentStyles;
        const float edgeOffset =
            (tf->scale.x * 0.5f) - (styles.paddingX + styles.slotRadius);
        const float startY =
            (-tf->scale.y * 0.5f) + styles.headerHeight + styles.paddingY +
            (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE * 0.5f);

        auto placePort = [&](entt::entity pEnt,
                             const UUID &pId,
                             float x,
                             size_t rowIdx) {
            if (pEnt == entt::null || !reg.valid(pEnt)) {
                return;
            }
            auto *pTf = reg.try_get<ECS::Comps::Transform>(pEnt);
            if (!pTf) {
                return;
            }
            const float targetY =
                startY + (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                          static_cast<float>(rowIdx));
            if (std::abs(pTf->position.x - x) <= 0.01f &&
                std::abs(pTf->position.y - targetY) <= 0.01f) {
                return;
            }
            TxnChange ch;
            if (txnCtx && txnCtx->started) {
                ch = txnCtx->initChange<ECS::Comps::Transform>(
                    pId, ChangeType::update);
            }
            pTf->position.x = x;
            pTf->position.y = targetY;
            if (txnCtx && txnCtx->started) {
                ch.valPtr = pTf;
                txnCtx->submitChange(ch);
            }
        };

        for (size_t i = 0; i < inReal.size(); ++i) {
            placePort(inReal[i].second.first,
                      inReal[i].second.second,
                      -edgeOffset,
                      i);
        }
        if (inTrigger.first != entt::null) {
            placePort(inTrigger.first,
                      inTrigger.second,
                      -edgeOffset,
                      inReal.size());
        }

        for (size_t i = 0; i < outReal.size(); ++i) {
            placePort(outReal[i].second.first,
                      outReal[i].second.second,
                      edgeOffset,
                      i);
        }
        if (outTrigger.first != entt::null) {
            placePort(outTrigger.first,
                      outTrigger.second,
                      edgeOffset,
                      outReal.size());
        }
    }

    UUID growPortSide(ProjectSession &session,
                      const UUID &sceneId,
                      ISceneState &state,
                      entt::entity nodeEnt,
                      PortDirection dir,
                      TxnContext *txnCtx,
                      size_t count) {
        auto &reg = state.getRegistry();
        if (count == 0 || nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return UUID::null;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        const auto *idComp = reg.try_get<ECS::Comps::Id>(nodeEnt);
        auto *childrenComp = reg.try_get<ECS::Comps::Children>(nodeEnt);
        if (!handle || !idComp || !childrenComp || handle->simId == UUID::null) {
            return UUID::null;
        }

        auto &sim = session.sim();
        const auto liveDef = sim.getComponentDefinition(handle->simId);
        if (!liveDef) {
            return UUID::null;
        }
        handle->def = liveDef;

        if (!canGrowSide(*liveDef, dir, count)) {
            return UUID::null;
        }

        const size_t beforeIn = liveDef->getInputPortDescriptor().portCount();
        const size_t beforeOut = liveDef->getOutputPortDescriptor().portCount();
        const auto initialDesc = descriptorFor(*liveDef, dir);
        const SignalKind kind = initialDesc.resizePortSpec().signalKind;
        const size_t startCount = initialDesc.portCount();

        std::vector<PortRef> addedRefs;
        addedRefs.reserve(count);
        for (size_t step = 0; step < count; ++step) {
            const PortRef reqRef{
                .componentId = handle->simId,
                .direction = dir,
                .signalKind = kind,
                .index = static_cast<int>(startCount + step),
            };
            if (!sim.addPort(reqRef, false)) {
                for (auto it = addedRefs.rbegin(); it != addedRefs.rend();
                     ++it) {
                    (void)sim.removePort(*it, true);
                }
                return UUID::null;
            }
            addedRefs.push_back(reqRef);
        }

        if (txnCtx && txnCtx->started) {
            for (const PortRef &reqRef : addedRefs) {
                txnCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::addPort,
                    .compId = handle->simId,
                    .port = reqRef,
                });
            }
        }

        const auto afterInDesc = liveDef->getInputPortDescriptor();
        const auto afterOutDesc = liveDef->getOutputPortDescriptor();
        const size_t afterIn = afterInDesc.portCount();
        const size_t afterOut = afterOutDesc.portCount();

        const UUID parentId = idComp->id;
        TxnChange childrenChange;
        if (txnCtx && txnCtx->started) {
            childrenChange = txnCtx->initChange<ECS::Comps::Children>(
                parentId, ChangeType::update);
        }

        UUID createdTargetPortId = UUID::null;

        for (size_t idx = beforeIn; idx < afterIn; ++idx) {
            const UUID portId =
                spawnRealPortEntity(reg,
                                    parentId,
                                    nodeEnt,
                                    handle->simId,
                                    PortDirection::input,
                                    afterInDesc.signalKindAt(idx),
                                    static_cast<int>(idx),
                                    afterInDesc.nameAt(idx),
                                    glm::vec3(0.f, 0.f, 0.001f),
                                    txnCtx);
            reg.get<ECS::Comps::Children>(nodeEnt).children.insert(portId);
            if (dir == PortDirection::input) {
                createdTargetPortId = portId;
            }
        }

        for (size_t idx = beforeOut; idx < afterOut; ++idx) {
            const UUID portId =
                spawnRealPortEntity(reg,
                                    parentId,
                                    nodeEnt,
                                    handle->simId,
                                    PortDirection::output,
                                    afterOutDesc.signalKindAt(idx),
                                    static_cast<int>(idx),
                                    afterOutDesc.nameAt(idx),
                                    glm::vec3(0.f, 0.f, 0.001f),
                                    txnCtx);
            reg.get<ECS::Comps::Children>(nodeEnt).children.insert(portId);
            if (dir == PortDirection::output) {
                createdTargetPortId = portId;
            }
        }

        if (txnCtx && txnCtx->started) {
            childrenChange.valPtr = reg.try_get<ECS::Comps::Children>(nodeEnt);
            txnCtx->submitChange(childrenChange);
        }

        relayoutNodePorts(state, reg, nodeEnt, txnCtx);
        if (reg.all_of<ECS::Comps::ModuleBoundary>(nodeEnt)) {
            ModulesV2::syncOuterModulePortGrow(
                session, sceneId, nodeEnt, dir, txnCtx);
        }
        return createdTargetPortId;
    }

    bool shrinkPortSide(ProjectSession &session,
                        const UUID &sceneId,
                        ISceneState &state,
                        entt::entity nodeEnt,
                        PortDirection dir,
                        bool allowDisconnect,
                        size_t minCount,
                        TxnContext *txnCtx) {
        (void)sceneId;
        auto &reg = state.getRegistry();
        if (nodeEnt == entt::null || !reg.valid(nodeEnt)) {
            return false;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        const auto *idComp = reg.try_get<ECS::Comps::Id>(nodeEnt);
        if (!handle || !idComp || handle->simId == UUID::null) {
            return false;
        }

        auto &sim = session.sim();
        const auto liveDef = sim.getComponentDefinition(handle->simId);
        if (!liveDef) {
            return false;
        }
        handle->def = liveDef;

        if (!canShrinkSide(
                state, reg, nodeEnt, dir, allowDisconnect, minCount)) {
            return false;
        }
        if (!allowDisconnect &&
            reg.all_of<ECS::Comps::ModuleBoundary>(nodeEnt) &&
            ModulesV2::isOuterModulePortConnectedOrProbed(
                session, sceneId, nodeEnt, dir)) {
            return false;
        }

        const size_t beforeIn = liveDef->getInputPortDescriptor().portCount();
        const size_t beforeOut = liveDef->getOutputPortDescriptor().portCount();
        const auto reqDesc = descriptorFor(*liveDef, dir);
        const int trailingIdx = static_cast<int>(reqDesc.portCount() - 1);

        const auto [trailingEnt, trailingId] =
            findRealPortByIndex(state, reg, nodeEnt, dir, trailingIdx);
        if (trailingEnt == entt::null) {
            return false;
        }

        OrderedSet<UUID> portsToRemove;
        portsToRemove.insert(trailingId);
        UUID pairedTrailingId = UUID::null;
        if (liveDef->keepsIOCountEqual()) {
            const auto oppDir = oppositeDir(dir);
            const auto oppDesc = descriptorFor(*liveDef, oppDir);
            const int oppIdx = static_cast<int>(oppDesc.portCount() - 1);
            const auto [oppEnt, oppId] =
                findRealPortByIndex(state, reg, nodeEnt, oppDir, oppIdx);
            if (oppEnt != entt::null && oppId != UUID::null) {
                pairedTrailingId = oppId;
                portsToRemove.insert(oppId);
            }
        }

        // Snapshot attached wires before calling sim.removePort so we can
        // record undoable deleteConnection ops without mutating ECS if the
        // driver rejects the resize.
        const OrderedSet<UUID> attachedDependents =
            ConnectionsV2::collectAttachedConnections(
                state, reg, portsToRemove);
        std::vector<std::pair<PortRef, PortRef>> removedSimEdges;
        for (const UUID &depId : attachedDependents) {
            const entt::entity depEnt = state.findEntity(depId);
            if (depEnt == entt::null || !reg.valid(depEnt)) {
                continue;
            }
            const auto *conn = reg.try_get<ECS::Comps::Connection>(depEnt);
            if (!conn) {
                continue;
            }
            const UUID srcId = conn->sourcePortId != UUID::null
                                   ? conn->sourcePortId
                                   : conn->startPortId;
            const entt::entity srcEnt = state.findEntity(srcId);
            const entt::entity dstEnt = state.findEntity(conn->endPortId);
            const auto *srcPort =
                (srcEnt != entt::null && reg.valid(srcEnt))
                    ? reg.try_get<ECS::Comps::Port>(srcEnt)
                    : nullptr;
            const auto *dstPort =
                (dstEnt != entt::null && reg.valid(dstEnt))
                    ? reg.try_get<ECS::Comps::Port>(dstEnt)
                    : nullptr;
            if (srcPort && dstPort && !srcPort->isResizeTrigger &&
                !dstPort->isResizeTrigger) {
                removedSimEdges.emplace_back(
                    ConnectionsV2::makePortRef(*srcPort),
                    ConnectionsV2::makePortRef(*dstPort));
            }
        }

        const auto &trailingPort = reg.get<ECS::Comps::Port>(trailingEnt);
        const PortRef remRef{
            .componentId = handle->simId,
            .direction = dir,
            .signalKind = trailingPort.kind,
            .index = trailingPort.idx,
        };

        if (!sim.removePort(remRef, false)) {
            return false;
        }

        // Record simulation disconnections before the removePort op so undo
        // restores the port first and then reconnects every edge.
        for (const auto &[srcRef, dstRef] : removedSimEdges) {
            sim.deleteConnection(srcRef, dstRef);
            if (txnCtx && txnCtx->started) {
                txnCtx->recordSimOp(SimTxnOp{
                    .type = SimOpType::deleteConnection,
                    .src = srcRef,
                    .dst = dstRef,
                });
            }
        }
        if (txnCtx && txnCtx->started) {
            txnCtx->recordSimOp(SimTxnOp{
                .type = SimOpType::removePort,
                .compId = handle->simId,
                .port = remRef,
            });
        }

        // Build full deletion set (dependent wires/joints + removed port(s)).
        const size_t afterIn = liveDef->getInputPortDescriptor().portCount();
        const size_t afterOut = liveDef->getOutputPortDescriptor().portCount();
        const bool inShrank = afterIn < beforeIn;
        const bool outShrank = afterOut < beforeOut;

        OrderedSet<UUID> removedPortIds;
        if ((dir == PortDirection::input && inShrank) ||
            (dir == PortDirection::output && outShrank)) {
            removedPortIds.insert(trailingId);
        }
        if (pairedTrailingId != UUID::null &&
            ((dir == PortDirection::input && outShrank) ||
             (dir == PortDirection::output && inShrank))) {
            removedPortIds.insert(pairedTrailingId);
        }

        OrderedSet<UUID> toDelete = attachedDependents;
        for (const UUID &pid : removedPortIds) {
            toDelete.insert(pid);
        }

        ConnectionsV2::detachAndDestroyEntities(state, reg, toDelete, txnCtx);

        relayoutNodePorts(state, reg, nodeEnt, txnCtx);
        if (reg.all_of<ECS::Comps::ModuleBoundary>(nodeEnt)) {
            ModulesV2::syncOuterModulePortShrink(
                session, sceneId, nodeEnt, dir, txnCtx);
        }
        return true;
    }

    size_t shrinkTrailingUnusedPorts(ProjectSession &session,
                                     const UUID &sceneId,
                                     ISceneState &state,
                                     entt::entity nodeEnt,
                                     TxnContext *txnCtx) {
        auto &reg = state.getRegistry();
        if (nodeEnt == entt::null || !reg.valid(nodeEnt) ||
            reg.all_of<ECS::Comps::ModuleBoundary>(nodeEnt)) {
            return 0;
        }
        auto *handle = reg.try_get<ECS::Comps::SimEngineHandle>(nodeEnt);
        if (!handle || handle->simId == UUID::null) {
            return 0;
        }
        const auto liveDef = session.sim().getComponentDefinition(handle->simId);
        if (!liveDef) {
            return 0;
        }
        handle->def = liveDef;

        size_t removedCount = 0;
        const PortDirection dirs[2] = {
            PortDirection::input,
            PortDirection::output,
        };
        for (const PortDirection dir : dirs) {
            const size_t minCount = resolveMinAutoShrinkCount(*liveDef, dir);
            size_t guard = 0;
            while (guard++ < kMaxResizablePorts &&
                   canShrinkSide(
                       state, reg, nodeEnt, dir, false, minCount)) {
                if (!shrinkPortSide(session,
                                    sceneId,
                                    state,
                                    nodeEnt,
                                    dir,
                                    false,
                                    minCount,
                                    txnCtx)) {
                    break;
                }
                ++removedCount;
            }
        }

        return removedCount;
    }
} // namespace Bess::Core::Canvas::SlotsV2
