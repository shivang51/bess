#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_document.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/scene_state/components/styles/comp_style.h"
#include "bess_core/scene/scene_state/components/styles/sim_comp_style.h"
#include "bess_core/scene_v2/entt_components.h"
#include "common/bess_uuid.h"
#include "common/logger.h"
#include "ext/vector_float2.hpp"

namespace Bess::Core::ActionSystem::Actions {
    namespace {
        void constructSimComp(
            entt::registry &reg,
            const glm::vec3 &pos,
            const UUID &sceneId,
            const UUID &simEngineId,
            const std::shared_ptr<Bess::SimEngine::Drivers::CompDef> &compDef) {

            if (compDef == nullptr) {
                BESS_WARN("No comp def provided");
                return; // Skip adding ports
            }

            auto ent = reg.create();
            auto parentEnt = ent;

            auto &childrenComp = reg.emplace<Canvas::ECS::Comps::Children>(ent);
            childrenComp.children.reserve(4);
            auto &children = childrenComp.children;

            reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
            auto ent1 = reg.emplace<Canvas::ECS::Comps::Id>(ent);

            auto &compTransform =
                reg.emplace<Canvas::ECS::Comps::Transform>(ent);
            compTransform.scale = glm::vec2(100.f, 80.f);
            compTransform.position = pos;

            const auto &animator =
                GAppContext::getInstance().getSubSystem<Core::Animator>();

            const auto &inpSlots = compDef->getInputPortDescriptor();
            const auto &outSlots = compDef->getOutputPortDescriptor();

            auto &animationComp =
                reg.emplace<Canvas::ECS::Comps::Animations>(ent);

            const auto maxSlots = std::max(inpSlots.count, outSlots.count);
            const auto nodeHeight =
                ((float)maxSlots *
                 ::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE) +
                ::Bess::Canvas::Styles::componentStyles.headerHeight +
                (::Bess::Canvas::Styles::componentStyles.paddingY * 2.f);

            compTransform.scale.y = nodeHeight;

            animationComp.animations[sceneId]["OnHoverEnter"].emplace_back(
                animator->addVec(Core::AnimDesc<glm::vec2>{
                    .valPtr =
                        [parentEnt, &reg]() {
                            return &(reg.get<Canvas::ECS::Comps::Transform>(
                                            parentEnt)
                                         .scale);
                        },
                    .start = compTransform.scale,
                    .end = compTransform.scale + glm::vec2(8.f),
                    .duration = TimeMs(200),
                    .startFromCurrent = true,
                }));

            animationComp.animations[sceneId]["OnHoverLeave"].emplace_back(
                animator->addVec(Core::AnimDesc<glm::vec2>{
                    .valPtr =
                        [parentEnt, &reg]() {
                            return &(reg.get<Canvas::ECS::Comps::Transform>(
                                            parentEnt)
                                         .scale);
                        },
                    .start = compTransform.scale + glm::vec2(8.f),
                    .end = compTransform.scale,
                    .duration = TimeMs(200),
                    .startFromCurrent = true,
                }));

            auto &label =
                reg.emplace<Canvas::ECS::Comps::Label>(ent, compDef->getName());

            auto &simHwd =
                reg.emplace<Canvas::ECS::Comps::SimEngineHandle>(ent);

            simHwd.simId = simEngineId;
            simHwd.def = compDef;

            const auto &compStyles = ::Bess::Canvas::Styles::componentStyles;
            const float startY = (-compTransform.scale.y / 2.f) +
                                 compStyles.headerHeight +
                                 compStyles.rowMargin + compStyles.rowGap;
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
                reg.emplace<Canvas::ECS::Comps::Id>(ent);

                reg.emplace<Canvas::ECS::Comps::Label>(
                    ent, getPortLabel(inpSlots, idx));

                reg.emplace<Canvas::ECS::Comps::Transform>(
                    ent,
                    glm::vec2(4.f, 4.f),
                    glm::vec3(
                        -startXOffset,
                        startY +
                            (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                             (float)idx),
                        0.001f));

                reg.emplace<Canvas::ECS::Comps::Parent>(
                    ent, ent1.id, parentEnt);

                reg.emplace<Canvas::ECS::Comps::Port>(
                    ent,
                    Bess::SimEngine::PortDirection::input,
                    inpSlots.signalKind,
                    simEngineId,
                    idx);

                auto &mouseEvts =
                    reg.emplace<Canvas::ECS::Comps::MouseEvents>(ent);
                mouseEvts.onMouseButton = [](const glm::vec2 &pos,
                                             MouseButton button,
                                             MouseButtonAction action,
                                             const PickingId &info) -> bool {
                    if (button == MouseButton::left) {
                        if (action == MouseButtonAction::press) {
                            BESS_TRACE("Slot {} Clicked", info.runtimeId);
                        }
                    }
                    return true;
                };

                children.insert(ent);
            }

            for (int idx = 0; idx < outSlots.count; idx++) {
                ent = reg.create();
                reg.emplace<Canvas::ECS::Comps::Id>(ent);

                reg.emplace<Canvas::ECS::Comps::Label>(
                    ent, getPortLabel(outSlots, idx));

                reg.emplace<Canvas::ECS::Comps::Transform>(
                    ent,
                    glm::vec2(4.f, 4.f),
                    glm::vec3(
                        startXOffset,
                        startY +
                            (::Bess::Canvas::Styles::SIM_COMP_SLOT_ROW_SIZE *
                             (float)idx),
                        0.001f));

                reg.emplace<Canvas::ECS::Comps::Parent>(
                    ent, ent1.id, parentEnt);

                reg.emplace<Canvas::ECS::Comps::Port>(
                    ent,
                    Bess::SimEngine::PortDirection::output,
                    outSlots.signalKind,
                    idx);

                auto &mouseEvts =
                    reg.emplace<Canvas::ECS::Comps::MouseEvents>(ent);
                mouseEvts.onMouseButton = [](const glm::vec2 &pos,
                                             MouseButton button,
                                             MouseButtonAction action,
                                             const PickingId &info) -> bool {
                    if (button == MouseButton::left) {
                        if (action == MouseButtonAction::press) {
                            BESS_TRACE("Out Slot {} Clicked", info.runtimeId);
                        }
                    }
                    return true;
                };

                children.insert(ent);
            }
        }
    } // namespace

    AddCompAction::AddCompAction() {
        name = AddCompAction::Name;
        this->description = "Adds a new component to the active scene";
        this->trigger = ActionTrigger::manual().withScope(ActionScope::scene);
        this->executeCB = [](ActionExecCtx ctx) {
            auto &reg = ctx.sceneCtx.state->getRegistry();
            glm::vec3 pos(0.f, 0.f, 0.f);
            const UUID sceneId = ctx.sceneCtx.sceneId;

            auto *userData = (AddCompAction::UserData *)(ctx.userData);

            UUID simEngineId = UUID::null;
            if (userData != nullptr) {
                pos = userData->pos;
                auto &simEngine = GAppContext::getInstance()
                                      .getSubSystem<ProjectSession>()
                                      ->sim();

                simEngineId = simEngine.addComponent(userData->compDef);
            }

            constructSimComp(reg,
                             pos,
                             sceneId,
                             simEngineId,
                             userData ? userData->compDef : nullptr);
        };
    }

} // namespace Bess::Core::ActionSystem::Actions
