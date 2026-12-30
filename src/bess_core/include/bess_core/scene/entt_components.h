#pragma once

#include "bess_core/animator/animator.h"
#include "bess_core/renderer/renderer_path.h"
#include "bess_core/renderer/texture.h"
#include "bess_core/sub_systems/input_sub_system_types.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "entt/entity/entity.hpp"
#include "entt/entt.hpp"
#include "entt/fwd.hpp"
#include "sim_driver/sim_driver.h"
#include <functional>
#include <string>
#include <typeindex>
#include <vector>

namespace Bess::SimEngine::Drivers {
    class CompDef;
}

namespace Bess::Core::Canvas::ECS::Comps {
    using namespace ::Bess::SimEngine;
    using ::Bess::SimEngine::Drivers::CompDef;

    // Runtime metadata used by undo/redo, deletion, clipboard copy/paste, and
    // binary scene persistence.
    struct BESS_API ComponentMeta {
        uint32_t id = 0;
        std::string name;
        std::type_index typeIndex = std::type_index(typeid(void));
        bool serializable = true;
        bool persistToDisk = true;
        uint16_t schemaVersion = 1;

        std::function<bool(const entt::registry &, entt::entity)> hasFn;
        std::function<void *(entt::registry &, entt::entity)> getFn;
        std::function<void *(entt::registry &, entt::entity)> addFn;
        std::function<bool(entt::registry &, entt::entity)> removeFn;
        std::function<void(Utils::Buffer &, void *)> readBytesFn;
        std::function<void(Utils::Buffer &, void *)> writeBytesFn;
        // Optional reader for upgrading payloads saved under an older schema.
        std::function<bool(Utils::Buffer &, uint16_t storedVersion, void *)>
            migrateReadFn;
    };

    namespace _ {
        BESS_API uint32_t registerOrGetType(ComponentMeta meta);
    } // namespace _

    template <typename TComp>
    BESS_API uint32_t registerComponent(
        std::string name,
        bool serializable = true,
        uint16_t schemaVersion = 1,
        bool persistToDisk = true,
        std::function<bool(Utils::Buffer &, uint16_t, void *)> migrateReadFn =
            nullptr) {
        using CleanT = std::remove_cvref_t<TComp>;

        ComponentMeta meta;
        meta.name = std::move(name);
        meta.typeIndex = std::type_index(typeid(CleanT));
        meta.serializable = serializable;
        meta.persistToDisk = serializable && persistToDisk;
        meta.schemaVersion = schemaVersion;
        meta.migrateReadFn = std::move(migrateReadFn);

        meta.hasFn = [](const entt::registry &reg, entt::entity ent) -> bool {
            return reg.valid(ent) && reg.all_of<CleanT>(ent);
        };

        meta.getFn = [](entt::registry &reg, entt::entity ent) -> void * {
            return reg.valid(ent) ? reg.try_get<CleanT>(ent) : nullptr;
        };

        meta.addFn = [](entt::registry &reg, entt::entity ent) -> void * {
            if (!reg.all_of<CleanT>(ent)) {
                reg.emplace<CleanT>(ent);
            }
            return reg.try_get<CleanT>(ent);
        };

        meta.removeFn = [](entt::registry &reg, entt::entity ent) -> bool {
            if (reg.valid(ent) && reg.all_of<CleanT>(ent)) {
                reg.remove<CleanT>(ent);
                return true;
            }
            return false;
        };

        meta.readBytesFn = [](Utils::Buffer &buf, void *valPtr) {
            CleanT *comp = static_cast<CleanT *>(valPtr);
            using ::Bess::Core::Utils::readBytes;
            readBytes(buf, *comp);
        };

        meta.writeBytesFn = [](Utils::Buffer &buf, void *valPtr) {
            CleanT *comp = static_cast<CleanT *>(valPtr);
            using ::Bess::Core::Utils::writeBytes;
            writeBytes(buf, *comp);
        };

        return _::registerOrGetType(std::move(meta));
    }

    template <typename TComp> BESS_API uint32_t getId() {
        using CleanT = std::remove_cvref_t<TComp>;
        static const uint32_t id =
            registerComponent<CleanT>(typeid(CleanT).name(), true);
        return id;
    }

    // Registers all built-in Scene components with stable names and
    // serializability flags. Safe to call multiple times.
    BESS_API void registerBuiltinComponents();

    BESS_API const ComponentMeta *getMetaByTId(uint32_t tid);

    BESS_API const ComponentMeta *getMetaByName(const std::string &name);

    BESS_API const std::vector<ComponentMeta> &getAllComponentMetas();

    BESS_API bool
    hasCompByTId(uint32_t tid, const entt::registry &reg, entt::entity ent);

    BESS_API void *
    getCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent);

    BESS_API bool
    removeCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent);

    BESS_API void *
    addCompByTId(uint32_t tid, entt::registry &reg, entt::entity ent);

    /// Reads the bytes of the component identified by the type id from the
    /// buffer into the provided value pointer.
    BESS_API void
    readBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr);

    /// Reads a component payload from disk, invoking its migrator when the
    /// stored version differs from the current schema version.
    BESS_API bool readBytesVersionedByTId(uint32_t tid,
                                          Utils::Buffer &buf,
                                          uint16_t storedVersion,
                                          void *valPtr);

    /// Sets a registered component's current schema version and migration hook.
    BESS_API bool setComponentMigrationFn(
        const std::string &name,
        uint16_t currentVersion,
        std::function<bool(Utils::Buffer &, uint16_t, void *)> fn);

    /// Writes the bytes of the component identified by the type id to the
    /// buffer.
    BESS_API void
    writeBytesByTid(uint32_t tid, Utils::Buffer &buf, void *valPtr);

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
        entt::entity entId = entt::null;
    };

    struct Children {
        OrderedSet<UUID> children;
    };

    struct Port {
        PortDirection dir;
        SignalKind kind;
        UUID simId = UUID::null;
        int idx = -1;
        bool isResizeTrigger = false;
    };

    // Runtime-only snapshot updated once per frame by SimSyncSystem so draw()
    // reads live signal state with zero simulation locks.
    struct PortStateCache {
        PortState state = {};
        uint64_t revision = 0;
    };

    // O(degree) adjacency list of Connection entity UUIDs attached to a Port.
    struct PortConnections {
        OrderedSet<UUID> connections;
    };

    enum class WireRouteMode : uint8_t {
        orthogonal = 0,
        bezier = 1,
    };

    enum class WireSegOrientation : uint8_t {
        horizontal = 0,
        vertical = 1,
    };

    struct WireSegment {
        WireSegOrientation orientation = WireSegOrientation::horizontal;
        float delta = 0.f;

        bool operator==(const WireSegment &other) const = default;
    };

    // Visual + logical edge between two endpoints. Always normalized so
    // startPortId is the output Port or ConnectionJoint UUID, endPortId is
    // the input Port UUID, and sourcePortId is the real driving output Port.
    struct Connection {
        UUID startPortId = UUID::null;
        UUID endPortId = UUID::null;
        UUID sourcePortId = UUID::null;
        WireRouteMode routeMode = WireRouteMode::orthogonal;
        bool useCustomColor = false;
        glm::vec4 customColor{1.f, 1.f, 1.f, 1.f};
        bool hasCustomSegments = false;
        std::vector<WireSegment> segments;
        OrderedSet<UUID> joints;
    };

    // First-class junction riding on a host Connection segment so branch wires
    // can tap off an existing wire (including arbitrarily nested joints).
    struct ConnectionJoint {
        UUID hostConnectionId = UUID::null;
        UUID sourcePortId = UUID::null;
        uint32_t segIdx = 0;
        float t = 0.5f;
        OrderedSet<UUID> branchConnections;
    };

    // Runtime-only cached wire waypoints, AABB, persistent Path2D, and entity
    // handles; recomputed only when endpoint or parent geometry changes.
    struct ConnectionRouteCache {
        glm::vec2 cachedStart{0.f};
        glm::vec2 cachedEnd{0.f};
        glm::vec2 cachedStartParentPos{0.f};
        glm::vec2 cachedEndParentPos{0.f};
        glm::vec2 cachedStartParentSize{0.f};
        glm::vec2 cachedEndParentSize{0.f};
        WireRouteMode cachedMode = WireRouteMode::orthogonal;
        bool cachedHasCustomSegments = false;
        std::vector<WireSegment> cachedSegments;
        float cachedBaseZ = 0.f;
        bool valid = false;
        std::vector<glm::vec2> points;

        glm::vec2 boundsMin{0.f};
        glm::vec2 boundsMax{0.f};
        uint64_t routeVersion = 0;

        std::shared_ptr<Core::Renderer::Path2D> cachedPath;
        uint64_t cachedPathVersion = 0;
        PickingId cachedPathPickId = PickingId::invalid();
        int32_t cachedPathHoveredSeg = -1;
        float cachedPathThickness = 0.f;

        entt::entity cachedStartEnt = entt::null;
        entt::entity cachedEndEnt = entt::null;
        entt::entity cachedSourceEnt = entt::null;
    };

    struct NodePins {
        std::vector<UUID> inputPins;
        std::vector<UUID> outputPins;
    };

    struct TextNode {
        std::string text = "New Text";
        float fontSize = 14.f;
        glm::vec4 color{1.f, 1.f, 1.f, 1.f};
        bool useThemeColor = true;
    };

    struct GroupNode {
        glm::vec4 color{0.25f, 0.45f, 0.85f, 0.14f};
        glm::vec4 borderColor{0.35f, 0.58f, 0.95f, 0.65f};
        float padding = 18.f;
        OrderedSet<UUID> memberIds;
    };

    struct ImageNode {
        uint32_t width = 0;
        uint32_t height = 0;
        bool maintainAspectRatio = true;
    };

    struct ImagePixels {
        std::vector<uint8_t> rgba8;
    };

    struct ImageTextureCache {
        std::shared_ptr<Core::Renderer::ITexture> texture;
        uint32_t uploadedWidth = 0;
        uint32_t uploadedHeight = 0;
        size_t uploadedByteCount = 0;
        uint64_t uploadedHash = 0;
    };

    struct SimEngineHandle {
        UUID simId = UUID::null; // ID of the component in the simulation engine
        UUID netId = UUID::null;

        std::shared_ptr<Drivers::CompDef> def = nullptr;
    };

    struct Module {
        UUID innerSceneId = UUID::null;
        UUID inputEntityId = UUID::null;
        UUID outputEntityId = UUID::null;
    };

    enum class ModuleBoundaryRole : uint8_t {
        input = 0,
        output = 1,
    };

    struct ModuleBoundary {
        UUID ownerSceneId = UUID::null;
        UUID ownerModuleId = UUID::null;
        ModuleBoundaryRole role = ModuleBoundaryRole::input;
    };

    struct EntityHovered {
        UUID sceneId = UUID::null;
        uint32_t pickingInfo = 0;
    };

    struct ParentHovered {
        // Child due to which parent got hovered
        entt::entity childEnt = entt::null;
    };

    struct Animations {
        typedef std::vector<std::shared_ptr<Bess::Core::AnimationBase>>
            TAnimClips;

        // Map of <sceneId, map<animationName, clips>>
        HashMap<UUID, HashMap<std::string, TAnimClips>> animations;

        // Plays the specified clips for a scene and stops all other animations
        // in that scene in the map. If animation is not found, it will stop all
        // other animations.
        void playAndStopOthers(const UUID &sceneId,
                               const std::string &animName) {
            if (!animations.contains(sceneId)) {
                return;
            }

            const auto &anims = animations.at(sceneId);
            for (const auto &[name, clips] : anims) {
                for (const auto &clip : clips) {
                    clip->stop();
                }
            }

            const auto it = anims.find(animName);
            if (it != anims.end()) {
                for (const auto &clip : it->second) {
                    clip->play(true);
                }
            }
        }
    };

    struct Selected {
        bool justlikethat = false;
    };

    // Use this if we wish the component to receive mouse events.
    struct MouseEvents {
        bool (*onMouseMove)(const glm::vec2 &pos,
                            const glm::vec2 &delta,
                            const PickingId &info) = nullptr;

        bool (*onMouseWheel)(const glm::vec2 &pos,
                             const glm::vec2 &offset,
                             const PickingId &info) = nullptr;

        bool (*onMouseButton)(const glm::vec2 &pos,
                              MouseButton button,
                              MouseButtonAction action,
                              const PickingId &info) = nullptr;
    };

    struct Dragable {
        bool justlikethat = false;
    };

    struct PortProbe {
        UUID probedPortId = UUID::null;
    };

    struct PortProbeSample {
        TimeNs time{0};
        PortState state{};
    };

    struct PortProbeHistory {
        static constexpr size_t kMaxSamples = 256;
        std::vector<PortProbeSample> samples;
    };

    struct MonitorNode {
        OrderedSet<UUID> probedPortIds;
        OrderedSet<UUID> hiddenPortIds;
        float timeScale = 1.f;
        float voltageScale = 1.f;
        bool followLatest = true;
        double viewEndTimeSeconds = 0.0;
        double viewTimeSpanSeconds = 0.0;
        bool showGrid = true;
        bool showLegend = true;
        bool showProbeLinks = true;
    };

    struct MonitorTraceCursor {
        UUID simCompId = UUID::null;
        TimeNs firstSourceTime{0};
        size_t sourceSampleCount = 0;
        uint64_t generation = 0;
        uint64_t revision = 0;
        int portIdx = -1;
        bool isInput = false;
    };

    struct MonitorTraceSeries {
        std::vector<std::pair<TimeNs, float>> samples;
        float minVal = 0.f;
        float maxVal = 0.f;
        bool hasFinite = false;
        bool isDigital = true;
        MonitorTraceCursor cursor;
    };

    struct MonitorTraceCache {
        HashMap<UUID, MonitorTraceSeries> traces;
    };

    struct VisualEffect {
        glm::vec2 scaleOffset{0.f, 0.f};
    };

    struct EntityUI {
        UUID rootWidgetId = UUID::null;
        std::string providerId;
        uint64_t syncedRevision = 0;
        uint64_t providerVersion = 0;
        size_t portSignature = 0;
        bool layoutDirty = true;
        bool forceSync = true;
    };
}; // namespace Bess::Core::Canvas::ECS::Comps

namespace Bess::Core::Canvas::ECS::PickingTags {
    // Left-edge attach ring on a PortProbe entity.
    constexpr uint32_t kProbeAnchorInfo = 1u;

    // Shared corner resize handle tags for resizable box nodes (Image,
    // Monitor).
    constexpr uint32_t kBoxResizeTL = 1u;
    constexpr uint32_t kBoxResizeTR = 2u;
    constexpr uint32_t kBoxResizeBR = 3u;
    constexpr uint32_t kBoxResizeBL = 4u;

    // Interactive regions on a MonitorNode entity.
    constexpr uint32_t kMonitorPlotArea = 10u;
    constexpr uint32_t kMonitorLiveButton = 11u;
    constexpr uint32_t kMonitorResetButton = 12u;
    constexpr uint32_t kMonitorLegendBase = 100u;
    constexpr uint32_t kMonitorLegendMaxCount = 128u;
} // namespace Bess::Core::Canvas::ECS::PickingTags

namespace Bess::Core::Canvas::ECS::Comps {

    REFLECT_BYTES(Id, id)

    REFLECT_BYTES(Transform, scale, position, rotation)

    REFLECT_BYTES(Label, text)

    REFLECT_BYTES(Visibility, isVisible)

    REFLECT_BYTES(Parent, parentId)

    REFLECT_BYTES(Children, children)

    REFLECT_BYTES(Port, dir, kind, simId, idx, isResizeTrigger)

    REFLECT_BYTES_EMPTY(PortStateCache)

    REFLECT_BYTES(PortConnections, connections)

    REFLECT_BYTES(WireSegment, orientation, delta)

    REFLECT_BYTES(Connection,
                  startPortId,
                  endPortId,
                  sourcePortId,
                  routeMode,
                  useCustomColor,
                  customColor,
                  hasCustomSegments,
                  segments,
                  joints)

    REFLECT_BYTES(ConnectionJoint,
                  hostConnectionId,
                  sourcePortId,
                  segIdx,
                  t,
                  branchConnections)

    REFLECT_BYTES_EMPTY(ConnectionRouteCache)

    REFLECT_BYTES(NodePins, inputPins, outputPins)

    REFLECT_BYTES(TextNode, text, fontSize, color, useThemeColor)

    REFLECT_BYTES(GroupNode, color, borderColor, padding, memberIds)

    REFLECT_BYTES(ImageNode, width, height, maintainAspectRatio)

    REFLECT_BYTES(ImagePixels, rgba8)

    REFLECT_BYTES_EMPTY(ImageTextureCache)

    REFLECT_BYTES(SimEngineHandle, simId, netId)

    REFLECT_BYTES(Module, innerSceneId, inputEntityId, outputEntityId)

    REFLECT_BYTES(ModuleBoundary, ownerSceneId, ownerModuleId, role)

    REFLECT_BYTES(EntityHovered, sceneId)

    REFLECT_BYTES_EMPTY(ParentHovered)

    REFLECT_BYTES_EMPTY(Animations)

    REFLECT_BYTES(Selected, justlikethat)

    REFLECT_BYTES_EMPTY(MouseEvents)

    REFLECT_BYTES(Dragable, justlikethat)

    REFLECT_BYTES(PortProbe, probedPortId)

    REFLECT_BYTES_EMPTY(PortProbeHistory)

    REFLECT_BYTES(MonitorNode,
                  probedPortIds,
                  hiddenPortIds,
                  timeScale,
                  voltageScale,
                  followLatest,
                  viewEndTimeSeconds,
                  viewTimeSpanSeconds,
                  showGrid,
                  showLegend,
                  showProbeLinks)

    REFLECT_BYTES_EMPTY(MonitorTraceCache)

    REFLECT_BYTES_EMPTY(VisualEffect)

    REFLECT_BYTES_EMPTY(EntityUI)

} // namespace Bess::Core::Canvas::ECS::Comps
