#pragma once

#include "bess_core/scene/schematic_diagram.h"
#include "common/bess_api.h"
#include "common/types.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace Bess::Core::Canvas {
    struct BESS_API SchematicSymbolDesc {
        ::Bess::Canvas::SchematicDiagram diagram;
        // Normalized inward inset [0..0.35] so horizontal pin leads meet curved
        // gate edges (OR/NOR/XOR/XNOR) flush without visual gaps.
        float leftPinInset = 0.f;
        float rightPinInset = 0.f;
        bool showName = false;
        std::string ownerPlugin;
    };

    // Extensible registry mapping component names/types to normalized schematic
    // symbols. Plugin symbols always take priority over built-in fallbacks.
    class BESS_API SchematicSymbolRegistry {
      public:
        static SchematicSymbolRegistry &instance();
        static bool isAlive() noexcept;
        ~SchematicSymbolRegistry();

        void registerBuiltinSymbols();
        void registerSymbol(const std::string &key, SchematicSymbolDesc desc);
        void unregisterSymbol(const std::string &key);
        void unregisterByOwner(const std::string &ownerPlugin);
        void clearPluginSymbols();

        [[nodiscard]] std::shared_ptr<const SchematicSymbolDesc>
        findSymbol(std::string_view key) const;

        [[nodiscard]] uint64_t version() const noexcept {
            return m_version.load(std::memory_order_acquire);
        }

      private:
        SchematicSymbolRegistry();
        void registerBuiltinSymbolUnlocked(const std::string &key,
                                           SchematicSymbolDesc desc);

        mutable std::mutex m_mutex;
        HashMap<std::string, std::shared_ptr<const SchematicSymbolDesc>>
            m_builtinSymbols;
        HashMap<std::string, std::shared_ptr<const SchematicSymbolDesc>>
            m_pluginSymbols;
        std::atomic<uint64_t> m_version{1};
        bool m_builtinsRegistered = false;
    };
} // namespace Bess::Core::Canvas
