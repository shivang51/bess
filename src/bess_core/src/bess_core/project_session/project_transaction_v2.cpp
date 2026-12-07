#include "bess_core/project_session/project_transaction_v2.h"
#include "bess_core/project_session/project_session.h"
#include "bess_core/scene_v2/entt_components.h"

namespace Bess {
    entt::registry *TxnContext::getRegistry(ProjectSession *session,
                                            const UUID &scene) {
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        return &scn->getSceneState()->getRegistry();
    }

    entt::entity TxnContext::getEntity(ProjectSession *session,
                                       const UUID &scene,
                                       const UUID &entityId) {
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        /// FIXME: cache uuid to entity id
        const auto &reg = scn->getSceneState()->getRegistry();

        const auto view = reg.view<Core::Canvas::ECS::Comps::Id>();

        for (const auto entity : view) {
            const auto &idComp = view.get<Core::Canvas::ECS::Comps::Id>(entity);
            if (idComp.id == entityId) {
                return entity;
            }
        }

        throw std::runtime_error("Entity not found");
    }

    entt::registry *ProjectTxV2::getRegistry(const UUID &scene) {
        auto session =
            GAppContext::getInstance().getSubSystem<ProjectSession>();
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        return &scn->getSceneState()->getRegistry();
    }

    entt::entity ProjectTxV2::getEntity(ProjectSession *session,
                                        const UUID &scene,
                                        const UUID &entityId) {
        auto scn = session->scenesV2().getSceneWithId(scene);

        if (!scn) {
            throw std::runtime_error("Scene not found");
        }

        /// FIXME: cache uuid to entity id
        const auto &reg = scn->getSceneState()->getRegistry();

        const auto view = reg.view<Core::Canvas::ECS::Comps::Id>();

        for (const auto entity : view) {
            const auto &idComp = view.get<Core::Canvas::ECS::Comps::Id>(entity);
            if (idComp.id == entityId) {
                return entity;
            }
        }

        throw std::runtime_error("Entity not found");
    }

} // namespace Bess
