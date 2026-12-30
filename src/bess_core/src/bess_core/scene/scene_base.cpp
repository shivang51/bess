#include "bess_core/scene/scene_base.h"
#include "bess_core/scene/entt_components.h"
#include "common/bess_assert.h"

namespace Bess::Core::Canvas {
    ISceneState::~ISceneState() {
        detachIndexHooks();
    }

    void ISceneState::init() {
        ECS::Comps::registerBuiltinComponents();
        attachIndexHooks();
    }

    void ISceneState::destroy() {
        detachIndexHooks();
        m_registry.clear();
        m_entityIndex.clear();
        m_entityToId.clear();
    }

    void ISceneState::clear() {
        m_registry.clear();
        m_entityIndex.clear();
        m_entityToId.clear();
    }

    entt::entity ISceneState::findEntity(const UUID &id) const {
        if (id == UUID::null) {
            return entt::null;
        }

        const auto it = m_entityIndex.find(id);
        if (it == m_entityIndex.end()) {
            return entt::null;
        }

        if (!m_registry.valid(it->second)) {
            return entt::null;
        }

        return it->second;
    }

    void ISceneState::reindexEntity(entt::entity ent) {
        if (ent == entt::null || !m_registry.valid(ent)) {
            return;
        }

        if (auto prevIt = m_entityToId.find(ent);
            prevIt != m_entityToId.end()) {
            if (auto idxIt = m_entityIndex.find(prevIt->second);
                idxIt != m_entityIndex.end() && idxIt->second == ent) {
                m_entityIndex.erase(idxIt);
            }
            m_entityToId.erase(prevIt);
        }

        if (const auto *idComp = m_registry.try_get<ECS::Comps::Id>(ent);
            idComp && idComp->id != UUID::null) {
            m_entityIndex[idComp->id] = ent;
            m_entityToId[ent] = idComp->id;
        }
    }

    void ISceneState::attachIndexHooks() {
        if (m_hooksAttached) {
            return;
        }
        m_registry.on_construct<ECS::Comps::Id>()
            .connect<&ISceneState::onIdConstruct>(this);
        m_registry.on_update<ECS::Comps::Id>()
            .connect<&ISceneState::onIdUpdate>(this);
        m_registry.on_destroy<ECS::Comps::Id>()
            .connect<&ISceneState::onIdDestroy>(this);
        m_hooksAttached = true;

        // Index any Id entities created before init() was called.
        m_entityIndex.clear();
        m_entityToId.clear();
        m_registry.view<ECS::Comps::Id>().each(
            [this](entt::entity ent, const ECS::Comps::Id &idComp) {
                if (idComp.id != UUID::null) {
                    m_entityIndex[idComp.id] = ent;
                    m_entityToId[ent] = idComp.id;
                }
            });
    }

    void ISceneState::detachIndexHooks() {
        if (!m_hooksAttached) {
            return;
        }
        m_registry.on_construct<ECS::Comps::Id>()
            .disconnect<&ISceneState::onIdConstruct>(this);
        m_registry.on_update<ECS::Comps::Id>()
            .disconnect<&ISceneState::onIdUpdate>(this);
        m_registry.on_destroy<ECS::Comps::Id>()
            .disconnect<&ISceneState::onIdDestroy>(this);
        m_hooksAttached = false;
    }

    void ISceneState::onIdConstruct(entt::registry &, entt::entity ent) {
        reindexEntity(ent);
    }

    void ISceneState::onIdUpdate(entt::registry &, entt::entity ent) {
        reindexEntity(ent);
    }

    void ISceneState::onIdDestroy(entt::registry &reg, entt::entity ent) {
        if (auto prevIt = m_entityToId.find(ent);
            prevIt != m_entityToId.end()) {
            if (auto idxIt = m_entityIndex.find(prevIt->second);
                idxIt != m_entityIndex.end() && idxIt->second == ent) {
                m_entityIndex.erase(idxIt);
            }
            m_entityToId.erase(prevIt);
        }

        if (const auto *idComp = reg.try_get<ECS::Comps::Id>(ent)) {
            if (auto idxIt = m_entityIndex.find(idComp->id);
                idxIt != m_entityIndex.end() && idxIt->second == ent) {
                m_entityIndex.erase(idxIt);
            }
        }
    }

    void ISceneBase::preInit() {
    }

    void ISceneBase::postInit() {
        BESS_ASSERT(m_sceneState != nullptr, "Scene state is not set");
    }

    void ISceneBase::preDestroy() {
    }

    void ISceneBase::postDestroy() {
    }

    void ISceneBase::clear() {
    }
} // namespace Bess::Core::Canvas
