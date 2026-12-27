#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_document.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/scene/scene_state/components/styles/comp_style.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/entt_components.h"
#include "common/bess_uuid.h"
#include "common/logger.h"
#include "ext/vector_float2.hpp"

namespace Bess::Core::ActionSystem::Actions {
    namespace {

        struct Staging {
            UUID id = UUID::null;
            entt::entity ent = entt::null;
            TxnChange change;

            std::function<void *(const entt::registry &reg)> getValPtr =
                nullptr;
        };

        template <typename TComp>
        void initAddCompChange(std::vector<Staging> &changes,
                               TxnContext &txn,
                               const UUID &compId,
                               entt::entity ent) {
            TxnChange change =
                txn.initChange<TComp>(compId, ChangeType::create);

            changes.push_back({
                compId,
                ent,
                std::move(change),
                [ent](const entt::registry &reg) {
                    return (void *)reg.try_get<TComp>(ent);
                },
            });
        }

        void submitChanges(std::vector<Staging> &changes,
                           const entt::registry &reg,
                           TxnContext &ctx) {
            BESS_TRACE("{} changes submitted", changes.size());
            for (auto &change : changes) {
                BESS_ASSERT(change.getValPtr, "getValPtr not defined");
                change.change.valPtr = change.getValPtr(reg);
                ctx.submitChange(change.change);
            }
            changes.clear();
        }

        UUID constructSimComp(
            entt::registry &reg,
            const std::shared_ptr<ProjectSession> &sess,
            const glm::vec3 &pos,
            const UUID &sceneId,
            const UUID &simEngineId,
            const std::shared_ptr<::Bess::SimEngine::Drivers::CompDef>
                &compDef) {

            if (compDef == nullptr) {
                BESS_WARN("No comp def provided");
                return UUID::null; // Skip adding ports
            }

            if (!sess) {
                BESS_WARN("No project session provided");
                return UUID::null;
            }

            auto txn = sess->getSubSystem<::Bess::ProjectTxV2>();
            if (!txn) {
                BESS_WARN("ProjectTxV2 subsystem unavailable");
                return UUID::null;
            }

            auto txnScope = txn->beginScope(sceneId);
            auto &txnCtx = txnScope.ctx();
            if (simEngineId != UUID::null) {
                txnCtx.recordSimOp(SimTxnOp{
                    .type = SimOpType::addComp,
                    .compId = simEngineId,
                    .def = compDef->clone(),
                });
            }
            std::vector<Staging> changes;

            auto ent = reg.create();
            auto parentEnt = ent;

            auto ent1 = reg.emplace<Canvas::ECS::Comps::Id>(ent);
            initAddCompChange<Canvas::ECS::Comps::Id>(
                changes, txnCtx, ent1.id, ent);

            auto &childrenComp = reg.emplace<Canvas::ECS::Comps::Children>(ent);
            initAddCompChange<Canvas::ECS::Comps::Children>(
                changes, txnCtx, ent1.id, ent);
            childrenComp.children.reserve(4);
            auto &children = childrenComp.children;

            reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
            initAddCompChange<Canvas::ECS::Comps::Dragable>(
                changes, txnCtx, ent1.id, ent);

            auto &compTransform =
                reg.emplace<Canvas::ECS::Comps::Transform>(ent);
            initAddCompChange<Canvas::ECS::Comps::Transform>(
                changes, txnCtx, ent1.id, ent);
            compTransform.scale = glm::vec2(100.f, 80.f);
            compTransform.position = pos;

            const auto &inpSlots = compDef->getInputPortDescriptor();
            const auto &outSlots = compDef->getOutputPortDescriptor();

            const auto maxSlots = std::max(inpSlots.count, outSlots.count);
            const auto nodeHeight =
                ((float)maxSlots *
                 ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE) +
                ::Bess::Canvas::Styles::componentStyles.headerHeight +
                (::Bess::Canvas::Styles::componentStyles.paddingY * 2.f);

            compTransform.scale.y = nodeHeight;

            auto &label =
                reg.emplace<Canvas::ECS::Comps::Label>(ent, compDef->getName());
            initAddCompChange<Canvas::ECS::Comps::Label>(
                changes, txnCtx, ent1.id, ent);

            auto &simHwd =
                reg.emplace<Canvas::ECS::Comps::SimEngineHandle>(ent);
            initAddCompChange<Canvas::ECS::Comps::SimEngineHandle>(
                changes, txnCtx, ent1.id, ent);

            simHwd.simId = simEngineId;
            simHwd.def = compDef;

            const auto &compStyles = ::Bess::Canvas::Styles::componentStyles;
            const float startY =
                (-compTransform.scale.y * 0.5f) + compStyles.headerHeight +
                compStyles.paddingY +
                (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE * 0.5f);
            const float startXOffset =
                (compTransform.scale.x / 2.f) -
                (compStyles.paddingX + compStyles.slotRadius);

            const auto getPortLabel =
                [](const Bess::SimEngine::PortDescriptor &desc,
                   int idx) -> std::string {
                if (desc.names.size() > idx)
                    return desc.names.at(idx);

                return "";
            };

            for (int idx = 0; idx < inpSlots.count; idx++) {
                ent = reg.create();
                const auto &idEnt = reg.emplace<Canvas::ECS::Comps::Id>(ent);
                initAddCompChange<Canvas::ECS::Comps::Id>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Label>(
                    ent, getPortLabel(inpSlots, idx));
                initAddCompChange<Canvas::ECS::Comps::Label>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Transform>(
                    ent,
                    glm::vec2(4.f, 4.f),
                    glm::vec3(
                        -startXOffset,
                        startY +
                            (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                             (float)idx),
                        0.001f));
                initAddCompChange<Canvas::ECS::Comps::Transform>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Parent>(
                    ent, ent1.id, parentEnt);
                initAddCompChange<Canvas::ECS::Comps::Parent>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Port>(
                    ent,
                    Bess::SimEngine::PortDirection::input,
                    inpSlots.signalKind,
                    simEngineId,
                    idx);
                initAddCompChange<Canvas::ECS::Comps::Port>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::PortConnections>(ent);
                initAddCompChange<Canvas::ECS::Comps::PortConnections>(
                    changes, txnCtx, idEnt.id, ent);

                children.insert(idEnt.id);
            }

            for (int idx = 0; idx < outSlots.count; idx++) {
                ent = reg.create();
                auto idEnt = reg.emplace<Canvas::ECS::Comps::Id>(ent);
                initAddCompChange<Canvas::ECS::Comps::Id>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Label>(
                    ent, getPortLabel(outSlots, idx));
                initAddCompChange<Canvas::ECS::Comps::Label>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Transform>(
                    ent,
                    glm::vec2(4.f, 4.f),
                    glm::vec3(
                        startXOffset,
                        startY +
                            (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                             (float)idx),
                        0.001f));
                initAddCompChange<Canvas::ECS::Comps::Transform>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Parent>(
                    ent, ent1.id, parentEnt);
                initAddCompChange<Canvas::ECS::Comps::Parent>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::Port>(
                    ent,
                    Bess::SimEngine::PortDirection::output,
                    outSlots.signalKind,
                    simEngineId,
                    idx);
                initAddCompChange<Canvas::ECS::Comps::Port>(
                    changes, txnCtx, idEnt.id, ent);

                reg.emplace<Canvas::ECS::Comps::PortConnections>(ent);
                initAddCompChange<Canvas::ECS::Comps::PortConnections>(
                    changes, txnCtx, idEnt.id, ent);

                children.insert(idEnt.id);
            }

            submitChanges(changes, reg, txnCtx);
            txnScope.commit();
            return ent1.id;
        }
    } // namespace

    AddCompAction::AddCompAction() {
        name = AddCompAction::Name;
        this->description = "Adds a new component to the active scene";
        this->scope = ActionScope::scene;
        this->defaultTriggers = {};
        this->canExecuteCB = [](const ActionExecCtx &ctx) {
            const auto *userData = ctx.getPayload<AddCompAction::UserData>();
            return ctx.sceneCtx.state != nullptr &&
                   ctx.resolveSession() != nullptr && userData != nullptr &&
                   userData->compDef != nullptr;
        };
        this->executeCB = [](ActionExecCtx ctx) -> ActionResult {
            if (!ctx.sceneCtx.state) {
                return ActionResult::failure("No active scene state");
            }
            const auto *userData = ctx.getPayload<AddCompAction::UserData>();
            if (!userData || !userData->compDef) {
                return ActionResult::failure(
                    "Invalid payload or null CompDef for scene.add_comp");
            }
            auto sess = ctx.resolveSession();
            if (!sess) {
                return ActionResult::failure("No active project session");
            }

            auto &reg = ctx.sceneCtx.state->getRegistry();
            const UUID sceneId = ctx.sceneCtx.sceneId;
            const UUID simEngineId = sess->sim().addComponent(userData->compDef);
            if (simEngineId == UUID::null) {
                return ActionResult::failure(
                    "Failed to create simulation component");
            }

            const UUID createdId = constructSimComp(
                reg, sess, userData->pos, sceneId, simEngineId, userData->compDef);
            if (createdId == UUID::null) {
                sess->sim().deleteComponent(simEngineId);
                return ActionResult::failure(
                    "Failed to construct scene component");
            }
            return ActionResult::success(createdId);
        };
    }

} // namespace Bess::Core::ActionSystem::Actions
