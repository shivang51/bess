#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/scene_base.h"
#include "bess_core/settings/viewport_theme.h"

namespace Bess::Canvas {
    namespace {
        class TestEntity : public Bess::Canvas::ISceneEntity {};

        inline float getYOff(bool reset = false) {
            static float yOff = 0.f;
            if (reset) {
                yOff = 0.f;
            }

            yOff += 20.f;
            return yOff;
        }

        void drawNode(const std::shared_ptr<STreeNode> &node,
                      View2D &view,
                      int level = 0) {
            const auto &transform = node->entity->getTransform();

            view.renderer->drawFont(
                "Entity: " + node->entity->getId().toString(),
                {
                    .position =
                        glm::vec2(10.f + (float)(level * 20), 10.f + getYOff()),
                });

            for (const auto &child : node->children) {
                drawNode(child, view, level + 1);
            }
        }

        void drawTree(const std::vector<std::shared_ptr<STreeNode>> &roots,
                      View2D &view) {
            getYOff(true);

            for (const auto &rootNode : roots) {
                drawNode(rootNode, view);
            }
        }
    } // namespace

    void ComponentsScene::init() {
        m_sceneState = std::make_shared<ISceneState>();
        m_sceneState->init();

        auto ent1 = std::make_shared<TestEntity>();
        auto ent2 = std::make_shared<TestEntity>();
        auto ent3 = std::make_shared<TestEntity>();
        auto ent4 = std::make_shared<TestEntity>();

        auto err = addEntity(ent1);
        err = addEntity(ent2);
        err = addEntity(ent3);
        err = addEntity(ent4);

        m_sceneState->reparentEntity(ent2->getId(), ent1->getId());
        m_sceneState->reparentEntity(ent3->getId(), ent2->getId());
        m_sceneState->reparentEntity(ent4->getId(), ent1->getId());
    }

    void ComponentsScene::destroy() {
    }

    void ComponentsScene::update(TimeMs ts) {
    }

    void ComponentsScene::draw(View2D &view) {
        view.beginFrame(ViewportTheme::colors.background);

        const auto &sceneTree = m_sceneState->getSceneTree();
        drawTree(sceneTree->roots, view);

        view.endFrame();
    }
} // namespace Bess::Canvas
