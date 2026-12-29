#include "bess_core/scene_v2/entt_components.h"
#include "common/logger.h"

#include <utility>

namespace Bess::Core::Canvas::ECS::Comps::_ {
    namespace {
        std::vector<ComponentMeta> metas{};
        HashMap<std::type_index, uint32_t> typeIdMap{};
        HashMap<std::string, uint32_t> nameToIdMap{};
    } // namespace

    uint32_t registerOrGetType(ComponentMeta meta) {
        if (auto it = typeIdMap.find(meta.typeIndex); it != typeIdMap.end()) {
            return it->second;
        }

        const uint32_t id = static_cast<uint32_t>(metas.size()) + 1;
        meta.id = id;
        typeIdMap.emplace(meta.typeIndex, id);
        if (!meta.name.empty()) {
            nameToIdMap.emplace(meta.name, id);
        }
        metas.push_back(std::move(meta));
        return id;
    }
} // namespace Bess::Core::Canvas::ECS::Comps::_

namespace Bess::Core::Canvas::ECS::Comps {
    BESS_API void registerBuiltinComponents() {
        static bool initialized = false;
        if (initialized) {
            return;
        }
        initialized = true;

        registerComponent<Id>("core.Id", true);
        registerComponent<Transform>("core.Transform", true);
        registerComponent<Label>("core.Label", true);
        registerComponent<Visibility>("core.Visibility", true);
        registerComponent<Parent>("core.Parent", true);
        registerComponent<Children>("core.Children", true);
        registerComponent<Port>("core.Port", true);
        registerComponent<PortStateCache>("core.PortStateCache", false);
        registerComponent<PortConnections>("core.PortConnections", true);
        registerComponent<Connection>("core.Connection", true);
        registerComponent<ConnectionJoint>("core.ConnectionJoint", true);
        registerComponent<ConnectionRouteCache>("core.ConnectionRouteCache",
                                                false);
        registerComponent<NodePins>("core.NodePins", true);
        registerComponent<TextNode>("core.TextNode", true);
        registerComponent<GroupNode>("core.GroupNode", true);
        registerComponent<ImageNode>("core.ImageNode", true);
        registerComponent<ImagePixels>("core.ImagePixels", true);
        registerComponent<ImageTextureCache>("core.ImageTextureCache", false);
        registerComponent<SimEngineHandle>("core.SimEngineHandle", true);
        registerComponent<Module>("core.Module", true);
        registerComponent<ModuleBoundary>("core.ModuleBoundary", true);
        registerComponent<EntityHovered>("core.EntityHovered", false);
        registerComponent<ParentHovered>("core.ParentHovered", false);
        registerComponent<Animations>("core.Animations", false);
        registerComponent<Selected>("core.Selected", true, 1, false);
        registerComponent<MouseEvents>("core.MouseEvents", false);
        registerComponent<Dragable>("core.Dragable", true);
        registerComponent<PortProbe>("core.PortProbe", true);
        registerComponent<PortProbeHistory>("core.PortProbeHistory", false);
        registerComponent<MonitorNode>("core.MonitorNode", true);
        registerComponent<MonitorTraceCache>("core.MonitorTraceCache", false);
        registerComponent<VisualEffect>("core.VisualEffect", false);
        registerComponent<EntityUI>("core.EntityUI", false);
    }

    BESS_API const ComponentMeta *getMetaByTId(uint32_t tid) {
        if (tid == 0 || tid > _::metas.size()) {
            return nullptr;
        }
        return &_::metas[tid - 1];
    }

    BESS_API const ComponentMeta *getMetaByName(const std::string &name) {
        const auto it = _::nameToIdMap.find(name);
        if (it == _::nameToIdMap.end()) {
            return nullptr;
        }
        return getMetaByTId(it->second);
    }

    BESS_API const std::vector<ComponentMeta> &getAllComponentMetas() {
        registerBuiltinComponents();
        return _::metas;
    }

    BESS_API bool
    hasCompByTId(uint32_t tid, const entt::registry &reg, entt::entity ent) {
        if (const auto *meta = getMetaByTId(tid); meta && meta->hasFn) {
            return meta->hasFn(reg, ent);
        }
        BESS_WARN("hasCompByTId: No meta found for type id: {}", tid);
        return false;
    }

    BESS_API void *
    getCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent) {
        if (const auto *meta = getMetaByTId(tid); meta && meta->getFn) {
            return meta->getFn(reg, ent);
        }
        BESS_WARN("getCompByTId: No meta found for type id: {}", tid);
        return nullptr;
    }

    BESS_API bool
    removeCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent) {
        if (const auto *meta = getMetaByTId(tid); meta && meta->removeFn) {
            return meta->removeFn(reg, ent);
        }
        BESS_WARN("removeCompByTId: No remove function found for type id: {}",
                  tid);
        return false;
    }

    BESS_API void *
    addCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent) {
        if (const auto *meta = getMetaByTId(tid); meta && meta->addFn) {
            return meta->addFn(reg, ent);
        }
        BESS_WARN("addCompByTId: No add function found for type id: {}", tid);
        return nullptr;
    }

    BESS_API void
    readBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr) {
        if (const auto *meta = getMetaByTId(tid); meta && meta->readBytesFn) {
            meta->readBytesFn(buf, valPtr);
            return;
        }
        BESS_WARN("readBytesByTid: No read function found for type id: {}",
                  tid);
    }

    BESS_API bool readBytesVersionedByTId(uint32_t tid,
                                          Utils::Buffer &buf,
                                          uint16_t storedVersion,
                                          void *valPtr) {
        const auto *meta = getMetaByTId(tid);
        if (!meta) {
            BESS_WARN("readBytesVersionedByTId: No meta found for type id: {}",
                      tid);
            return false;
        }
        if (storedVersion == meta->schemaVersion) {
            if (!meta->readBytesFn) {
                return false;
            }
            meta->readBytesFn(buf, valPtr);
            return true;
        }
        if (meta->migrateReadFn) {
            return meta->migrateReadFn(buf, storedVersion, valPtr);
        }
        BESS_WARN("Schema version mismatch for component '{}': file has v{}, "
                  "runtime expects v{} with no migrator",
                  meta->name,
                  storedVersion,
                  meta->schemaVersion);
        return false;
    }

    BESS_API bool setComponentMigrationFn(
        const std::string &name,
        uint16_t currentVersion,
        std::function<bool(Utils::Buffer &, uint16_t, void *)> fn) {
        registerBuiltinComponents();
        const auto it = _::nameToIdMap.find(name);
        if (it == _::nameToIdMap.end() || it->second == 0 ||
            it->second > _::metas.size()) {
            return false;
        }
        auto &meta = _::metas[it->second - 1];
        meta.schemaVersion = currentVersion;
        meta.migrateReadFn = std::move(fn);
        return true;
    }

    BESS_API void
    writeBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr) {
        if (const auto *meta = getMetaByTId(tid); meta && meta->writeBytesFn) {
            meta->writeBytesFn(buf, valPtr);
            return;
        }
        BESS_WARN("writeBytesByTid: No write function found for type id: {}",
                  tid);
    }

} // namespace Bess::Core::Canvas::ECS::Comps
