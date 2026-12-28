#pragma once

#include "bess_core/renderer/renderer_2d.h"
#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "common/types.h"
#include "sim_driver/sim_driver.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Bess::Core::Canvas {
    BESS_API std::string normalizeRegistryKey(std::string_view key);
    BESS_API void clearPluginSceneV2Registries(const std::string &ownerPlugin);

    struct BESS_API NodeDrawCtx {
        UUID entityId = UUID::null;
        UUID simId = UUID::null;
        UUID sceneId = UUID::null;
        std::shared_ptr<::Bess::SimEngine::Drivers::CompDef> compDef = nullptr;
        std::shared_ptr<Core::Renderer::IRenderer2D> renderer = nullptr;
        glm::vec3 position{0.f};
        glm::vec2 scale{0.f};
        glm::vec2 bodyCenter{0.f};
        glm::vec2 bodySize{0.f};
        float contentZ = 0.f;
        PickingId pickingId = PickingId::invalid();
        bool isSelected = false;
        bool isHovered = false;
        std::vector<::Bess::SimEngine::PortState> inputStates;
        std::vector<::Bess::SimEngine::PortState> outputStates;
    };

    struct BESS_API NodePropertiesCtx {
        UUID entityId = UUID::null;
        UUID simId = UUID::null;
        UUID sceneId = UUID::null;
        std::shared_ptr<::Bess::SimEngine::Drivers::CompDef> compDef = nullptr;
        std::string name;
        std::vector<::Bess::SimEngine::PortState> inputStates;
        std::vector<::Bess::SimEngine::PortState> outputStates;
    };

    // Custom rendering, icon, sizing, and inspector hooks attached to a
    // Scene V2 simulation component by its CompDef name.
    struct BESS_API ComponentExtension {
        std::string id;
        std::string compDefName;
        std::string ownerPlugin;
        std::string icon;
        glm::vec2 minBodySize{0.f, 0.f};
        bool suppressDefaultOutputIndicators = false;
        std::function<void(const NodeDrawCtx &)> drawBody;
        std::function<void(const NodePropertiesCtx &)> drawProperties;
        std::function<void()> onCleanup;
    };

    class BESS_API ComponentExtensionRegistry {
      public:
        static ComponentExtensionRegistry &instance();
        static bool isAlive() noexcept;
        ~ComponentExtensionRegistry();

        bool registerExtension(ComponentExtension ext);
        bool unregisterExtension(const std::string &compDefNameOrId);
        void unregisterByOwner(const std::string &ownerPlugin);
        void clearPluginExtensions();

        [[nodiscard]] std::shared_ptr<const ComponentExtension>
        findForCompDef(std::string_view compDefName) const;

        [[nodiscard]] uint64_t version() const noexcept {
            return m_version.load(std::memory_order_acquire);
        }

      private:
        ComponentExtensionRegistry();

        mutable std::mutex m_mutex;
        HashMap<std::string, std::shared_ptr<const ComponentExtension>>
            m_extensions;
        std::atomic<uint64_t> m_version{1};
    };
} // namespace Bess::Core::Canvas
