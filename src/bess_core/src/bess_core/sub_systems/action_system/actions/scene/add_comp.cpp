#include "bess_core/sub_systems/action_system/actions/scene/add_comp.h"
#include "bess_core/g_app_context.h"
#include "bess_core/project_session/project_document.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene_v2/entt_components.h"
#include "common/bess_uuid.h"
#include "common/logger.h"

namespace Bess::Core::ActionSystem::Actions {
    namespace {
        void constructSimComp(
            entt::registry &reg,
            const glm::vec3 &pos,
            const UUID &sceneId,
            const UUID &simEngineId,
            const std::shared_ptr<SimEngine::Drivers::CompDef> &compDef) {

            auto ent = reg.create();
            auto parentEnt = ent;

            auto &childrenComp = reg.emplace<Canvas::ECS::Comps::Children>(ent);
            childrenComp.children.reserve(4);
            auto &children = childrenComp.children;

            reg.emplace<Canvas::ECS::Comps::Dragable>(ent);
            auto ent1 = reg.emplace<Canvas::ECS::Comps::Id>(ent);

            auto &transform = reg.emplace<Canvas::ECS::Comps::Transform>(ent);
            transform.scale = glm::vec2(100.f, 80.f);
            transform.position = pos;

            const auto &animator =
                GAppContext::getInstance().getSubSystem<Core::Animator>();

            auto &animationComp =
                reg.emplace<Canvas::ECS::Comps::Animations>(ent);

            animationComp.animations[sceneId]["OnHoverEnter"].emplace_back(
                animator->addVec(Core::AnimDesc<glm::vec2>{
                    .valPtr =
                        [ent, &reg]() {
                            return &(reg.get<Canvas::ECS::Comps::Transform>(ent)
                                         .scale);
                        },
                    .start = glm::vec2(100.f, 80.f),
                    .end = glm::vec2(108.f, 88.f),
                    .duration = TimeMs(200),
                    .startFromCurrent = true,
                }));

            animationComp.animations[sceneId]["OnHoverLeave"].emplace_back(
                animator->addVec(Core::AnimDesc<glm::vec2>{
                    .valPtr =
                        [ent, &reg]() {
                            return &(reg.get<Canvas::ECS::Comps::Transform>(ent)
                                         .scale);
                        },
                    .start = glm::vec2(108.f, 88.f),
                    .end = glm::vec2(100.f, 80.f),
                    .duration = TimeMs(200),
                    .startFromCurrent = true,
                }));

            reg.emplace<Canvas::ECS::Comps::Label>(ent, "Test Component");
            auto &simHwd =
                reg.emplace<Canvas::ECS::Comps::SimEngineHandle>(ent);

            simHwd.simId = simEngineId;
            simHwd.def = compDef;

            if (compDef == nullptr) {
                return; // Skip adding ports
            }

            int idx = 0;
            for (auto &port : compDef->getInputPortDescriptor().ports) {
                ent = reg.create();
                reg.emplace<Canvas::ECS::Comps::Id>(ent);
                reg.emplace<Canvas::ECS::Comps::Transform>(
                    ent, glm::vec2(4.f, 4.f), glm::vec3(-40.f, -10.f, 0.001f));
                reg.emplace<Canvas::ECS::Comps::Parent>(
                    ent, ent1.id, parentEnt);
                reg.emplace<Canvas::ECS::Comps::Port>(
                    ent,
                    SimEngine::PortDirection::input,
                    port.signalKind,
                    idx++);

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

            idx = 0;
            for (auto &port : compDef->getOutputPortDescriptor().ports) {
                ent = reg.create();
                reg.emplace<Canvas::ECS::Comps::Id>(ent);
                reg.emplace<Canvas::ECS::Comps::Transform>(
                    ent, glm::vec2(4.f, 4.f), glm::vec3(-40.f, -10.f, 0.001f));
                reg.emplace<Canvas::ECS::Comps::Parent>(
                    ent, ent1.id, parentEnt);
                reg.emplace<Canvas::ECS::Comps::Port>(
                    ent,
                    SimEngine::PortDirection::output,
                    port.signalKind,
                    idx++);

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
