#pragma once

#include "bess_core/scene/schematic_diagram.h"
#include "common/bess_api.h"
#include "common/types.h"

#include <cstdint>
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
    };

    // Extensible registry mapping component names/types to normalized schematic
    // symbols. Built-in IEEE digital gates are registered once on demand;
    // plugins can add or override symbols at runtime.
    class BESS_API SchematicSymbolRegistry {
      public:
        static SchematicSymbolRegistry &instance();

        void registerBuiltinSymbols();
        void registerSymbol(const std::string &key, SchematicSymbolDesc desc);
        void unregisterSymbol(const std::string &key);

        [[nodiscard]] const SchematicSymbolDesc *
        findSymbol(std::string_view key) const;

        [[nodiscard]] uint64_t version() const noexcept {
            return m_version;
        }

      private:
        SchematicSymbolRegistry() = default;
        static std::string normalizeKey(std::string_view key);

        HashMap<std::string, SchematicSymbolDesc> m_symbols;
        uint64_t m_version = 1;
        bool m_builtinsRegistered = false;
    };
} // namespace Bess::Core::Canvas
