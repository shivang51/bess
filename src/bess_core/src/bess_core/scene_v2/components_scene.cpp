#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene/scene_event_builder.h"
#include "bess_core/scene/scene_state/components/scene_component_types.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/settings/viewport_theme.h"
#include "bess_core/sub_systems/input_sub_system.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "entt/fwd.hpp"
#include "sim_driver/sim_driver.h"

namespace Bess::Canvas {
    namespace {
#define INP_SLOT_TAG "i_slot"
#define OUT_SLOT_TAG "o_slot"
#define COMP_TAG "comp"

        class TestEntity : public Bess::Canvas::ISceneEntity {};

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

        namespace Entt {
            struct Id {
                UUID id;
            };

            struct Transform {
                glm::vec2 scale;
                glm::vec3 position;
                float rotation = 0.f;
            };

            struct Label {
                std::string text;
            };

            struct Visibility {
                bool isVisible = true;
            };

            struct Parent {
                UUID parentId = UUID::null;
            };

            struct Children {
                OrderedSet<entt::entity> children;
            };

            struct Port {
                SimEngine::PortDirection dir;
                SimEngine::SignalKind kind;
                int idx = -1;
            };

            struct NodePins {
                std::vector<entt::entity> inputPins;
                std::vector<entt::entity> outputPins;
            };

            struct ImageNode {
                UUID assetId = UUID::null;
            };

            struct SimEngineHandle {
                UUID simId =
                    UUID::null; // ID of the component in the simulation engine
                UUID netId = UUID::null;

                std::shared_ptr<SimEngine::Drivers::CompDef> def = nullptr;
            };

        }; // namespace Entt

        struct NodeHandle {
            entt::registry *registry;
            entt::entity entity;
        };

        void drawEntity(entt::registry &reg,
                        entt::entity entity,
                        View2D &view,
                        const glm::vec3 &parentPos = glm::vec3(0.f, 0.f, 0.f)) {
            const auto &transform = reg.get<Entt::Transform>(entity);

            if (reg.all_of<Entt::SimEngineHandle>(entity)) {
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
            } else if (reg.all_of<Entt::Port>(entity)) {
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

            const auto &children = reg.try_get<Entt::Children>(entity);

            if (children) {
                for (const auto &child : children->children) {
                    drawEntity(
                        reg, child, view, parentPos + transform.position);
                }
            }
        }

        void drawReg(entt::registry &reg, View2D &view) {
            auto regView =
                reg.view<Entt::Transform>(entt::exclude<Entt::Parent>);

            for (auto entity : regView) {
                const auto &transform = regView.get<Entt::Transform>(entity);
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

        auto &childrenComp = reg.emplace<Entt::Children>(ent);
        childrenComp.children.reserve(4);
        auto &children = childrenComp.children;

        auto ent1 = reg.emplace<Entt::Id>(ent);

        auto &transform = reg.emplace<Entt::Transform>(ent);
        transform.scale = glm::vec2(100.f, 80.f);
        transform.position = glm::vec3(0.f, 0.f, 1.f);
        reg.emplace<Entt::Label>(ent, "Test Component");
        reg.emplace<Entt::SimEngineHandle>(ent);

        ent = reg.create();
        reg.emplace<Entt::Id>(ent);
        reg.emplace<Entt::Transform>(
            ent, glm::vec2(4.f, 4.f), glm::vec3(-40.f, -10.f, 0.001f));
        reg.emplace<Entt::Parent>(ent, ent1.id);
        reg.emplace<Entt::Port>(ent,
                                SimEngine::PortDirection::input,
                                SimEngine::SignalKind::digital,
                                0);

        children.insert(ent);

        ent = reg.create();
        reg.emplace<Entt::Id>(ent);
        reg.emplace<Entt::Transform>(
            ent, glm::vec2(4.f, 4.f), glm::vec3(-40.f, 10.f, 0.001f));
        reg.emplace<Entt::Parent>(ent, ent1.id);
        reg.emplace<Entt::Port>(ent,
                                SimEngine::PortDirection::input,
                                SimEngine::SignalKind::digital,
                                1);
        children.insert(ent);

        ent = reg.create();
        reg.emplace<Entt::Id>(ent);
        reg.emplace<Entt::Transform>(
            ent, glm::vec2(4.f, 4.f), glm::vec3(40.f, -10.f, 0.001f));
        reg.emplace<Entt::Parent>(ent, ent1.id);
        reg.emplace<Entt::Port>(ent,
                                SimEngine::PortDirection::output,
                                SimEngine::SignalKind::digital,
                                0);
        children.insert(ent);

        // auto ent2 = std::make_shared<TestEntity>();
        // ent2->setTag(INP_SLOT_TAG);
        // ent2->getTransform().scale = glm::vec2(4.f, 10.f);
        // ent2->getTransform().position = glm::vec3(-40.f, -10.f, 0.001f);
        //
        // auto ent3 = std::make_shared<TestEntity>();
        // ent3->setTag(INP_SLOT_TAG);
        // ent3->getTransform().scale = glm::vec2(4.f, 10.f);
        // ent3->getTransform().position = glm::vec3(-40.f, 10.f, 0.001f);
        //
        // auto ent4 = std::make_shared<TestEntity>();
        // ent4->setTag(OUT_SLOT_TAG);
        // ent4->getTransform().scale = glm::vec2(4.f, 10.f);
        // ent4->getTransform().position = glm::vec3(40.f, -10.f, 0.001f);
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

        view.endFrame();
    }
} // namespace Bess::Canvas
