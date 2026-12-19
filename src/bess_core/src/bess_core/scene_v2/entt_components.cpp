#include "bess_core/scene_v2/entt_components.h"
#include "common/logger.h"

#include <utility>

namespace Bess::Core::Canvas::ECS::Comps::_ {
    typedef HashMap<std::type_index, uint32_t> TTypeIdMap;
    typedef HashMap<uint32_t, TRemoveCompFn> TRemoveCompFnMap;
    typedef HashMap<uint32_t, TAddCompFn> TAddCompFnMap;
    typedef HashMap<uint32_t, TReadBytesFn> TReadBytesFnMap;
    typedef HashMap<uint32_t, TWriteBytesFn> TWriteBytesFnMap;

    namespace {
        TRemoveCompFnMap removeCompFnMap{};
        TAddCompFnMap addCompFnMap{};
        TReadBytesFnMap readBytesFnMap{};
        TWriteBytesFnMap writeBytesFnMap{};
    } // namespace

    uint32_t getOrCreateTypeId(std::type_index typeIndex,
                               TRemoveCompFn removeFn,
                               TAddCompFn addFn,
                               TReadBytesFn readFn,
                               TWriteBytesFn writeFn) {
        static uint32_t nextId = 1;
        static TTypeIdMap typeIdMap;

        auto [it, inserted] = typeIdMap.emplace(typeIndex, nextId);
        if (inserted) {
            removeCompFnMap[nextId] = std::move(removeFn);
            addCompFnMap[nextId] = std::move(addFn);
            readBytesFnMap[nextId] = std::move(readFn);
            writeBytesFnMap[nextId] = std::move(writeFn);
            nextId++;
        }
        return it->second;
    }
} // namespace Bess::Core::Canvas::ECS::Comps::_

namespace Bess::Core::Canvas::ECS::Comps {
    BESS_API bool
    removeCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent) {
        auto it = _::removeCompFnMap.find(tid);
        if (it != _::removeCompFnMap.end()) {
            auto &removeFn = it->second;
            if (removeFn) {
                return removeFn(reg, ent);
            }
        }
        BESS_WARN("removeCompByTId: No remove function found for type id: {}",
                  tid);
        return false;
    }

    BESS_API void *
    addCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent) {
        auto it = _::addCompFnMap.find(tid);
        if (it != _::addCompFnMap.end()) {
            auto &addFn = it->second;
            if (addFn) {
                return addFn(reg, ent);
            }
        }
        BESS_WARN("addCompByTId: No add function found for type id: {}", tid);
        return nullptr;
    }

    BESS_API void
    readBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr) {
        auto it = _::readBytesFnMap.find(tid);
        if (it != _::readBytesFnMap.end()) {
            auto &readFn = it->second;
            if (readFn) {
                readFn(buf, valPtr);
                return;
            }
        }
        BESS_WARN("readBytesByTid: No read function found for type id: {}",
                  tid);
    }

    BESS_API void
    writeBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr) {
        auto it = _::writeBytesFnMap.find(tid);
        if (it != _::writeBytesFnMap.end()) {
            auto &writeFn = it->second;
            if (writeFn) {
                writeFn(buf, valPtr);
                return;
            }
        }
        BESS_WARN("writeBytesByTid: No write function found for type id: {}",
                  tid);
    }

} // namespace Bess::Core::Canvas::ECS::Comps
