#include "bess_core/scene/schematic_diagram.h"
#include "bess_core/renderer/renderer_types.h"
#include "bess_core/settings/viewport_theme.h"
#include "common/bess_assert.h"

namespace Bess::Canvas {
    const std::vector<Path> &SchematicDiagram::getPaths() const {
        return m_paths;
    }

    void SchematicDiagram::setPaths(const std::vector<Path> &paths) {
        m_paths = paths;
        m_normalized = false;
    }

    const glm::vec2 &SchematicDiagram::getSize() const {
        return m_size;
    }

    void SchematicDiagram::setSize(const glm::vec2 &size) {
        m_size = size;
        m_normalized = false;
    }

    std::vector<Path> &SchematicDiagram::getPathsMut() {
        m_normalized = false;
        return m_paths;
    }

    bool SchematicDiagram::getShowName() const {
        return m_showName;
    }

    void SchematicDiagram::setShowName(const bool show) {
        m_showName = show;
    }

    float SchematicDiagram::getStrokeSize() const {
        return m_strokeSize;
    }

    void SchematicDiagram::setStrokeSize(const float size) {
        m_strokeSize = size;
    }

    void SchematicDiagram::addPath(const Path &path) {
        m_paths.emplace_back(path);
        m_normalized = false;
    }

    bool SchematicDiagram::isNormalized() const {
        return m_normalized;
    }

    void SchematicDiagram::normalizePaths() {
        if (m_normalized || m_size.x <= 0.f || m_size.y <= 0.f) {
            return;
        }
        for (auto &path : m_paths) {
            path.normalize(m_size);
        }
        m_normalized = true;
    }

    glm::vec2 SchematicDiagram::draw(
        const Bess::Canvas::Transform &transform,
        const Bess::PickingId &pickingId,
        const std::shared_ptr<Bess::Core::Renderer::IRenderer2D> &renderer) {
        if (!renderer) {
            return transform.scale;
        }

        const auto &pos = transform.position;
        float dAr = getSize().x / getSize().y;
        float tAr = transform.scale.x / transform.scale.y;
        float adAr = dAr / tAr;

        auto digScale = transform.scale;
        digScale.x *= adAr;

        auto mid = digScale * 0.5f;
        const glm::vec2 diagramPosition{pos.x - mid.x, pos.y - mid.y};

        Core::Renderer::PathProps props;
        props.strokeColor =
            Bess::ViewportTheme::schematicViewColors.componentStroke;
        props.fillColor =
            Bess::ViewportTheme::schematicViewColors.componentFill;
        props.strokeSize = m_strokeSize;
        props.renderFill = true;
        props.lineJoin = Core::Renderer::PathLineJoin::Round;
        props.id = pickingId;
        props.closePath = false;
        props.zIndex = pos.z;
        props.position = diagramPosition;
        props.scale = digScale;
        props.rotation = transform.angle;
        props.hasRotationPivot = true;
        props.rotationPivot = {0.5f, 0.5f};

        for (const auto &path : getPaths()) {
            props.renderFill = path.getFill();
            renderer->drawPath(path, props);
        }

        return digScale;
    }
} // namespace Bess::Canvas
