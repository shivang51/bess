#include "bess_core/scene_v2/schematic_symbol_registry.h"
#include "bess_core/scene_v2/component_extension_registry.h"

#include <atomic>
#include <cmath>

namespace Bess::Core::Canvas {
    namespace {
        constexpr float kKappa = 0.5522847498f;

        Renderer::Path2D makeCirclePath(float cx, float cy, float r) {
            const float kr = r * kKappa;
            Renderer::Path2D path;
            path.moveTo({cx + r, cy});
            path.cubicTo({cx + r, cy + kr}, {cx + kr, cy + r}, {cx, cy + r});
            path.cubicTo({cx - kr, cy + r}, {cx - r, cy + kr}, {cx - r, cy});
            path.cubicTo({cx - r, cy - kr}, {cx - kr, cy - r}, {cx, cy - r});
            path.cubicTo({cx + kr, cy - r}, {cx + r, cy - kr}, {cx + r, cy});
            path.close();
            return path;
        }

        SchematicSymbolDesc makeAndSymbol() {
            constexpr float r = 50.f;
            constexpr float kr = r * kKappa;
            Renderer::Path2D body;
            body.moveTo({0.f, 0.f});
            body.lineTo({50.f, 0.f});
            body.cubicTo({50.f + kr, 0.f}, {100.f, 50.f - kr}, {100.f, 50.f});
            body.cubicTo({100.f, 50.f + kr}, {50.f + kr, 100.f}, {50.f, 100.f});
            body.lineTo({0.f, 100.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(body);
            return desc;
        }

        SchematicSymbolDesc makeNandSymbol() {
            constexpr float rx = 42.f;
            constexpr float ry = 50.f;
            constexpr float kx = rx * kKappa;
            constexpr float ky = ry * kKappa;
            Renderer::Path2D body;
            body.moveTo({0.f, 0.f});
            body.lineTo({44.f, 0.f});
            body.cubicTo({44.f + kx, 0.f}, {86.f, 50.f - ky}, {86.f, 50.f});
            body.cubicTo({86.f, 50.f + ky}, {44.f + kx, 100.f}, {44.f, 100.f});
            body.lineTo({0.f, 100.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(body);
            desc.diagram.addPath(makeCirclePath(93.f, 50.f, 7.f));
            return desc;
        }

        SchematicSymbolDesc makeOrSymbol() {
            Renderer::Path2D body;
            body.moveTo({0.f, 0.f});
            body.lineTo({28.f, 0.f});
            body.cubicTo({62.f, 0.f}, {86.f, 20.f}, {100.f, 50.f});
            body.cubicTo({86.f, 80.f}, {62.f, 100.f}, {28.f, 100.f});
            body.lineTo({0.f, 100.f});
            body.quadTo({24.f, 50.f}, {0.f, 0.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(body);
            desc.leftPinInset = 0.16f;
            return desc;
        }

        SchematicSymbolDesc makeNorSymbol() {
            Renderer::Path2D body;
            body.moveTo({0.f, 0.f});
            body.lineTo({24.f, 0.f});
            body.cubicTo({54.f, 0.f}, {74.f, 20.f}, {86.f, 50.f});
            body.cubicTo({74.f, 80.f}, {54.f, 100.f}, {24.f, 100.f});
            body.lineTo({0.f, 100.f});
            body.quadTo({22.f, 50.f}, {0.f, 0.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(body);
            desc.diagram.addPath(makeCirclePath(93.f, 50.f, 7.f));
            desc.leftPinInset = 0.16f;
            return desc;
        }

        SchematicSymbolDesc makeXorSymbol() {
            Renderer::Path2D arc;
            arc.moveTo({0.f, 2.f});
            arc.quadTo({22.f, 50.f}, {0.f, 98.f});
            arc.setFill(false);

            Renderer::Path2D body;
            body.moveTo({12.f, 0.f});
            body.lineTo({36.f, 0.f});
            body.cubicTo({66.f, 0.f}, {88.f, 20.f}, {100.f, 50.f});
            body.cubicTo({88.f, 80.f}, {66.f, 100.f}, {36.f, 100.f});
            body.lineTo({12.f, 100.f});
            body.quadTo({34.f, 50.f}, {12.f, 0.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(arc);
            desc.diagram.addPath(body);
            desc.leftPinInset = 0.24f;
            return desc;
        }

        SchematicSymbolDesc makeXnorSymbol() {
            Renderer::Path2D arc;
            arc.moveTo({0.f, 2.f});
            arc.quadTo({20.f, 50.f}, {0.f, 98.f});
            arc.setFill(false);

            Renderer::Path2D body;
            body.moveTo({11.f, 0.f});
            body.lineTo({31.f, 0.f});
            body.cubicTo({56.f, 0.f}, {75.f, 20.f}, {86.f, 50.f});
            body.cubicTo({75.f, 80.f}, {56.f, 100.f}, {31.f, 100.f});
            body.lineTo({11.f, 100.f});
            body.quadTo({31.f, 50.f}, {11.f, 0.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(arc);
            desc.diagram.addPath(body);
            desc.diagram.addPath(makeCirclePath(93.f, 50.f, 7.f));
            desc.leftPinInset = 0.24f;
            return desc;
        }

        SchematicSymbolDesc makeNotSymbol() {
            Renderer::Path2D body;
            body.moveTo({0.f, 6.f});
            body.lineTo({86.f, 50.f});
            body.lineTo({0.f, 94.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(body);
            desc.diagram.addPath(makeCirclePath(93.f, 50.f, 7.f));
            return desc;
        }

        SchematicSymbolDesc makeBufSymbol() {
            Renderer::Path2D body;
            body.moveTo({0.f, 6.f});
            body.lineTo({100.f, 50.f});
            body.lineTo({0.f, 94.f});
            body.close();

            SchematicSymbolDesc desc;
            desc.diagram.setSize({100.f, 100.f});
            desc.diagram.setShowName(false);
            desc.diagram.addPath(body);
            return desc;
        }
    } // namespace

    namespace {
        std::atomic<bool> g_schematicRegistryAlive{false};
    }

    SchematicSymbolRegistry::SchematicSymbolRegistry() {
        g_schematicRegistryAlive.store(true, std::memory_order_release);
    }

    SchematicSymbolRegistry::~SchematicSymbolRegistry() {
        g_schematicRegistryAlive.store(false, std::memory_order_release);
    }

    bool SchematicSymbolRegistry::isAlive() noexcept {
        return g_schematicRegistryAlive.load(std::memory_order_acquire);
    }

    SchematicSymbolRegistry &SchematicSymbolRegistry::instance() {
        static SchematicSymbolRegistry inst;
        return inst;
    }

    void SchematicSymbolRegistry::registerBuiltinSymbolUnlocked(
        const std::string &key, SchematicSymbolDesc desc) {
        const std::string norm = normalizeRegistryKey(key);
        if (norm.empty()) {
            return;
        }
        if (desc.diagram.getSize().x > 0.f && desc.diagram.getSize().y > 0.f) {
            desc.diagram.normalizePaths();
        }
        desc.ownerPlugin.clear();
        m_builtinSymbols[norm] =
            std::make_shared<const SchematicSymbolDesc>(std::move(desc));
    }

    void SchematicSymbolRegistry::registerSymbol(const std::string &key,
                                                 SchematicSymbolDesc desc) {
        const std::string norm = normalizeRegistryKey(key);
        if (norm.empty()) {
            return;
        }
        if (desc.diagram.getSize().x > 0.f && desc.diagram.getSize().y > 0.f) {
            desc.diagram.normalizePaths();
        }
        auto entry =
            std::make_shared<const SchematicSymbolDesc>(std::move(desc));
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pluginSymbols[norm] = std::move(entry);
        m_version.fetch_add(1, std::memory_order_release);
    }

    void SchematicSymbolRegistry::unregisterSymbol(const std::string &key) {
        const std::string norm = normalizeRegistryKey(key);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_pluginSymbols.erase(norm) > 0) {
            m_version.fetch_add(1, std::memory_order_release);
        }
    }

    void SchematicSymbolRegistry::unregisterByOwner(
        const std::string &ownerPlugin) {
        if (ownerPlugin.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        bool removed = false;
        for (auto it = m_pluginSymbols.begin(); it != m_pluginSymbols.end();) {
            if (it->second && it->second->ownerPlugin == ownerPlugin) {
                m_pluginSymbols.erase(it++);
                removed = true;
            } else {
                ++it;
            }
        }
        if (removed) {
            m_version.fetch_add(1, std::memory_order_release);
        }
    }

    void SchematicSymbolRegistry::clearPluginSymbols() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_pluginSymbols.empty()) {
            return;
        }
        m_pluginSymbols.clear();
        m_version.fetch_add(1, std::memory_order_release);
    }

    std::shared_ptr<const SchematicSymbolDesc>
    SchematicSymbolRegistry::findSymbol(std::string_view key) const {
        const std::string norm = normalizeRegistryKey(key);
        if (norm.empty()) {
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (const auto it = m_pluginSymbols.find(norm);
            it != m_pluginSymbols.end()) {
            return it->second;
        }
        const auto it = m_builtinSymbols.find(norm);
        return it != m_builtinSymbols.end() ? it->second : nullptr;
    }

    void SchematicSymbolRegistry::registerBuiltinSymbols() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_builtinsRegistered) {
            return;
        }
        m_builtinsRegistered = true;

        auto addPair = [&](const std::string &fullName,
                           const std::string &shortName,
                           const SchematicSymbolDesc &desc) {
            registerBuiltinSymbolUnlocked(fullName, desc);
            registerBuiltinSymbolUnlocked(shortName, desc);
        };

        addPair("AND Gate", "AND", makeAndSymbol());
        addPair("NAND Gate", "NAND", makeNandSymbol());
        addPair("OR Gate", "OR", makeOrSymbol());
        addPair("NOR Gate", "NOR", makeNorSymbol());
        addPair("XOR Gate", "XOR", makeXorSymbol());
        addPair("XNOR Gate", "XNOR", makeXnorSymbol());
        addPair("NOT Gate", "NOT", makeNotSymbol());
        const auto buf = makeBufSymbol();
        registerBuiltinSymbolUnlocked("Buffer Gate", buf);
        registerBuiltinSymbolUnlocked("Buffer", buf);
        registerBuiltinSymbolUnlocked("BUF Gate", buf);
        registerBuiltinSymbolUnlocked("BUF", buf);
        m_version.fetch_add(1, std::memory_order_release);
    }
} // namespace Bess::Core::Canvas
