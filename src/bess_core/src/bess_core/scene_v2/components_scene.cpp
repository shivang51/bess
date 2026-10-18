#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene/scene_state/components/scene_component_types.h"
#include "bess_core/scene_v2/entt_components.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/settings/viewport_theme.h"
#include "common/types.h"
#include "entt/fwd.hpp"

namespace Bess::Canvas {
    namespace {
#define INP_SLOT_TAG "i_slot"
#define OUT_SLOT_TAG "o_slot"
#define COMP_TAG "comp"

        inline float getYOff(bool reset = false) {
            static float yOff = 0.f;
            if (reset) {
                yOff = 0.f;
            }

            yOff += 20.f;
            return yOff;
        }

        void drawComp(const std::shared_ptr<STreeNode> &node,
                      View2D &view,
                      const glm::vec3 &pos) {
            const auto &transform = node->entity->getTransform();
            view.renderer->drawQuad({
                .position = pos,
                .size = transform.scale,
                .zIndex = pos.z,
                .color = ViewportTheme::colors.componentBG,
            });
        }

        void drawSlot(const std::shared_ptr<STreeNode> &node,
                      View2D &view,
                      const glm::vec3 &pos) {
            const auto &transform = node->entity->getTransform();
            view.renderer->drawCircle({
                .position = pos,
                .radius = transform.scale.x,
                .zIndex = pos.z,
                .color = ViewportTheme::colors.stateLow,
            });
        }

        void drawNode(const std::shared_ptr<STreeNode> &node,
                      View2D &view,
                      const glm::vec3 &parentPos = glm::vec3(0.f, 0.f, 0.f)) {
            const auto &transform = node->entity->getTransform();

            const glm::vec3 pos = transform.position + parentPos;

            if (node->entity->getTag() == COMP_TAG) {
                drawComp(node, view, pos);
            } else if (node->entity->getTag() == INP_SLOT_TAG ||
                       node->entity->getTag() == OUT_SLOT_TAG) {
                drawSlot(node, view, pos);
            }

            for (const auto &child : node->children) {
                drawNode(child, view, pos);
            }
        }

        void drawTree(const std::vector<std::shared_ptr<STreeNode>> &roots,
                      View2D &view) {
            for (const auto &rootNode : roots) {
                drawNode(rootNode, view);
            }
        }

        struct NodeHandle {
            entt::registry *registry;
            entt::entity entity;
        };

        void drawEntity(entt::registry &reg,
                        entt::entity entity,
                        View2D &view,
                        const glm::vec3 &parentPos = glm::vec3(0.f, 0.f, 0.f)) {

            const auto &transform = reg.get<ECS::Comps::Transform>(entity);

            if (reg.all_of<ECS::Comps::SimEngineHandle>(entity)) {
                view.renderer->drawQuad({
                    .position = parentPos + transform.position,
                    .size = transform.scale,
                    .zIndex = parentPos.z + transform.position.z,
                    .color = ViewportTheme::colors.componentBG,
                    .id =
                        PickingId{
                            .runtimeId = (uint32_t)entity,
                        },
                });
            } else if (reg.all_of<ECS::Comps::Port>(entity)) {
                view.renderer->drawCircle({
                    .position = parentPos + transform.position,
                    .radius = transform.scale.x,
                    .zIndex = parentPos.z + transform.position.z,
                    .color = ViewportTheme::colors.stateLow,
                    .id =
                        PickingId{
                            .runtimeId = (uint32_t)entity,
                        },
                });
            }

            const auto &children = reg.try_get<ECS::Comps::Children>(entity);

            if (children) {
                for (const auto &child : children->children) {
                    drawEntity(
                        reg, child, view, parentPos + transform.position);
                }
            }
        }

        void drawReg(entt::registry &reg, View2D &view) {
            auto regView = reg.view<ECS::Comps::Transform>(
                entt::exclude<ECS::Comps::Parent>);

            for (auto entity : regView) {
                const auto &transform =
                    regView.get<ECS::Comps::Transform>(entity);
                drawEntity(reg, entity, view);
            }
        }
    } // namespace

    void ComponentsScene::init() {
        if (!m_sceneState) {
            m_sceneState = std::make_shared<ISceneState>();
            m_sceneState->init();
        }

        auto &reg = m_sceneState->getRegistry();
        auto ent = reg.create();
        auto parentEnt = ent;

        auto &childrenComp = reg.emplace<ECS::Comps::Children>(ent);
        childrenComp.children.reserve(4);
        auto &children = childrenComp.children;

        auto ent1 = reg.emplace<ECS::Comps::Id>(ent);

        auto &transform = reg.emplace<ECS::Comps::Transform>(ent);
        transform.scale = glm::vec2(100.f, 80.f);
        transform.position = glm::vec3(0.f, 0.f, 1.f);

        const auto &animator =
            GAppContext::getInstance().getSubSystem<Core::Animator>();

        auto &animationComp = reg.emplace<ECS::Comps::Animations>(ent);

        animationComp.animations[m_uuid]["OnHoverEnter"].emplace_back(
            animator->addVec(Core::AnimDesc<glm::vec2>{
                .valPtr = &transform.scale,
                .start = glm::vec2(100.f, 80.f),
                .end = glm::vec2(108.f, 88.f),
                .duration = TimeMs(200),
                .startFromCurrent = true,
            }));

        animationComp.animations[m_uuid]["OnHoverLeave"].emplace_back(
            animator->addVec(Core::AnimDesc<glm::vec2>{
                .valPtr = &transform.scale,
                .start = glm::vec2(108.f, 88.f),
                .end = glm::vec2(100.f, 80.f),
                .duration = TimeMs(200),
                .startFromCurrent = true,
            }));

        reg.emplace<ECS::Comps::Label>(ent, "Test Component");
        reg.emplace<ECS::Comps::SimEngineHandle>(ent);

        ent = reg.create();
        reg.emplace<ECS::Comps::Id>(ent);
        reg.emplace<ECS::Comps::Transform>(
            ent, glm::vec2(4.f, 4.f), glm::vec3(-40.f, -10.f, 0.001f));
        reg.emplace<ECS::Comps::Parent>(ent, ent1.id, parentEnt);
        reg.emplace<ECS::Comps::Port>(ent,
                                      SimEngine::PortDirection::input,
                                      SimEngine::SignalKind::digital,
                                      0);

        children.insert(ent);

        ent = reg.create();
        reg.emplace<ECS::Comps::Id>(ent);
        reg.emplace<ECS::Comps::Transform>(
            ent, glm::vec2(4.f, 4.f), glm::vec3(-40.f, 10.f, 0.001f));
        reg.emplace<ECS::Comps::Parent>(ent, ent1.id, parentEnt);
        reg.emplace<ECS::Comps::Port>(ent,
                                      SimEngine::PortDirection::input,
                                      SimEngine::SignalKind::digital,
                                      1);
        children.insert(ent);

        ent = reg.create();
        reg.emplace<ECS::Comps::Id>(ent);
        reg.emplace<ECS::Comps::Transform>(
            ent, glm::vec2(4.f, 4.f), glm::vec3(40.f, -10.f, 0.001f));
        reg.emplace<ECS::Comps::Parent>(ent, ent1.id, parentEnt);
        reg.emplace<ECS::Comps::Port>(ent,
                                      SimEngine::PortDirection::output,
                                      SimEngine::SignalKind::digital,
                                      0);
        children.insert(ent);
    }

    void ComponentsScene::destroy() {
    }

    void ComponentsScene::update(TimeMs ts) {
    }

    void ComponentsScene::draw(View2D &view) {
        view.beginFrame(ViewportTheme::colors.background);

        drawReg(m_sceneState->getRegistry(), view);

        view.renderer->drawFont(
            std::format("{}", view.viewportCtx->inputCtx.pickingId.runtimeId),
            {
                .position = glm::vec3(-100.f, -100.f, 2.f),
                .color = ViewportTheme::colors.text,
            });

        if (view.viewportCtx->isFocused) {
            view.renderer->drawFont(
                std::format("{}", m_uuid),
                {
                    .position = glm::vec3(-100.f, -150.f, 2.f),
                    .color = ViewportTheme::colors.text,
                });
        }

        view.endFrame();
    }
} // namespace Bess::Canvas
