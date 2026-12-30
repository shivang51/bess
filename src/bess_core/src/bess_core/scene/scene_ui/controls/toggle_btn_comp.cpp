#include "bess_core/scene/scene_ui/controls/toggle_btn_comp.h"
#include "bess_core/renderer/renderer_2d.h"
#include "bess_core/scene/scene_state/scene_state.h"

#include <algorithm>

namespace Bess::Canvas::UI {
    namespace {
        constexpr float kToggleLayerStepZ = 0.01f;
    } // namespace

    std::shared_ptr<ToggleBtnComp>
    ToggleBtnComp::create(const CompConfig &config) {
        return create("", nullptr, false, config);
    }

    std::shared_ptr<ToggleBtnComp>
    ToggleBtnComp::create(const std::string &label,
                          const ToggleBtnCallback &callback,
                          bool toggled,
                          const CompConfig &config) {
        auto toggleBtn = std::make_shared<ToggleBtnComp>();
        toggleBtn->m_name = label;
        toggleBtn->m_callback = callback;
        toggleBtn->m_toggled = toggled;
        applyCompConfig(toggleBtn, config);
        return toggleBtn;
    }

    void ToggleBtnComp::onDraw(SceneDrawContext &state) {
        if (m_trackNode == nullptr || state.renderer == nullptr) {
            return;
        }

        if (m_showLabel) {
            drawText(state, m_name, m_labelNode);
        }

        Core::Renderer::QuadProps trackProps;
        trackProps.position = m_trackNode->getDrawPos();
        trackProps.size = m_trackNode->getDrawSize();
        trackProps.zIndex = m_trackNode->getDrawPos().z + kToggleLayerStepZ;
        trackProps.color = m_toggled ? m_trackOnColor : m_trackOffColor;
        trackProps.borderColor = m_style.borderColor;
        trackProps.thickness = m_style.metrics.borderSize.toVec4();
        trackProps.radius = m_style.metrics.borderRadius;
        trackProps.shadow = m_style.shadowProps;
        trackProps.renderPass = Core::Renderer::QuadRenderPass::Transparent;
        trackProps.transformMode = state.transformMode;
        trackProps.id = PickingId{.runtimeId = resolveRuntimeId(), .info = 1};

        state.renderer->drawQuad(trackProps);

        const glm::vec2 trackSize = m_trackNode->getDrawSize();
        const float thumbInset =
            std::max(0.f, (trackSize.y - m_thumbSize.y) * 0.5f);
        const float borderInset = m_toggled ? m_style.metrics.borderSize.right
                                            : m_style.metrics.borderSize.left;
        const float thumbOffsetX = (trackSize.x * 0.5f) -
                                   (m_thumbSize.x * 0.5f) - thumbInset -
                                   borderInset;
        trackProps.position.x += m_toggled ? thumbOffsetX : -thumbOffsetX;
        trackProps.size = m_thumbSize;
        trackProps.zIndex += kToggleLayerStepZ;
        trackProps.thickness = glm::vec4(0.f);
        trackProps.radius =
            glm::min(trackProps.radius,
                     glm::vec4(std::min(m_thumbSize.x, m_thumbSize.y) * 0.5f));
        trackProps.shadow = Core::Renderer::ShadowProps{};
        trackProps.color = m_toggled ? m_thumbOnColor : m_thumbOffColor;

        state.renderer->drawQuad(trackProps);
    }

    void ToggleBtnComp::setCustomTrackColors(const Color &onColor,
                                             const Color &offColor) {
        m_customTrackOnColor = onColor;
        m_customTrackOffColor = offColor;
        m_trackOnColor = onColor;
        m_trackOffColor = offColor;
    }

    void ToggleBtnComp::setCustomThumbColors(const Color &onColor,
                                             const Color &offColor) {
        m_customThumbOnColor = onColor;
        m_customThumbOffColor = offColor;
        m_thumbOnColor = onColor;
        m_thumbOffColor = offColor;
    }

    void ToggleBtnComp::clearCustomColors() {
        m_customTrackOnColor.reset();
        m_customTrackOffColor.reset();
        m_customThumbOnColor.reset();
        m_customThumbOffColor.reset();
        makeUIDirty();
    }

    bool ToggleBtnComp::onMouseButton(const Events::MouseButtonEvent &e) {
        if (e.action == Events::MouseClickAction::press &&
            e.button == Events::MouseButton::left && e.details == 1) {
            m_toggled = !m_toggled;
            if (m_callback) {
                m_callback(m_toggled);
            }
            return true;
        }

        return false;
    }

    void ToggleBtnComp::prepareUI(SceneUIPrepareCtx &state) {
        prepStyle(state.theme);
        initNode(state.sceneState->getUINodeRegistry());

        if (m_labelNode == nullptr || m_trackNode == nullptr) {
            m_labelNode =
                state.sceneState->getUINodeRegistry()->addNode(UUID());
            m_trackNode =
                state.sceneState->getUINodeRegistry()->addNode(UUID());
        }

        m_node->setDirection(LayoutDirection::horizontal);
        m_node->setWidthFitContent();
        m_node->setHeightFitContent();
        m_node->setCrossAxisAlignment(LayoutAlignment::center);
        m_node->setPadding(m_style.metrics.padding);
        m_node->setMargin(m_style.metrics.margin);

        if (m_showLabel) {
            auto labelSize = state.renderer->measureText(
                m_name,
                {
                    .fontSize = m_style.textStyle.fontSize,
                });

            m_labelNode->setWidth(labelSize.x);
            m_labelNode->setHeight(labelSize.y);
            m_labelNode->setMargin(
                Core::Style::Margin::onlyRight(m_labelTrackSpacing));

            m_node->addChild(m_labelNode);
        }

        m_node->addChild(m_trackNode);

        m_trackNode->setWidth(m_trackSize.x);
        m_trackNode->setHeight(m_trackSize.y);
        m_trackNode->setPadding(0.f);
        m_trackNode->setMargin(0.f);

        applyCustomLayoutStyle();

        if (state.parentNode != nullptr) {
            state.parentNode->addChild(m_node);
        }

        m_isUIDirty = false;
    }

    void ToggleBtnComp::prepStyle(
        const std::shared_ptr<Core::Style::BessTheme> &theme) {
        UISceneComponent::prepStyle(theme);

        const auto &colors = theme->getColorScheme().getColors();
        m_style.metrics.borderSize = Core::Style::BorderSize(0.f);
        if (m_customStyle.borderSize.has_value()) {
            m_style.metrics.borderSize = m_customStyle.borderSize.value();
        }
        if (!m_customStyle.borderRadius.has_value()) {
            m_style.metrics.borderRadius = glm::vec4(m_trackSize.y * 0.5f);
        }
        m_trackOffColor =
            m_customTrackOffColor.value_or(colors.secondaryContainer);
        m_trackOnColor = m_customTrackOnColor.value_or(colors.primary);
        m_thumbOffColor =
            m_customThumbOffColor.value_or(colors.onSecondaryContainer);
        m_thumbOnColor = m_customThumbOnColor.value_or(colors.onPrimary);
    }
} // namespace Bess::Canvas::UI
