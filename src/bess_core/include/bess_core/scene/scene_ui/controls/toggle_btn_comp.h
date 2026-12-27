#pragma once

#include "common/bess_api.h"

#include "bess_core/scene/scene_ui/ui_scene_component.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace Bess::Canvas::UI {

    typedef std::function<void(bool)> ToggleBtnCallback;

    class BESS_API ToggleBtnComp : public UISceneComponent {
      public:
        DEFAULT_CONTRS(ToggleBtnComp)

        MAKE_GETTER_SETTER(bool, Toggled, m_toggled)

        MAKE_GETTER_SETTER_WC(bool, ShowLabel, m_showLabel, makeUIDirty)
        MAKE_GETTER_SETTER_WC(float,
                              LabelTrackSpacing,
                              m_labelTrackSpacing,
                              makeUIDirty)
        MAKE_GETTER_SETTER_WC(glm::vec2, TrackSize, m_trackSize, makeUIDirty)
        MAKE_GETTER_SETTER_WC(glm::vec2, ThumbSize, m_thumbSize, makeUIDirty)
        MAKE_GETTER_SETTER(ToggleBtnCallback, Callback, m_callback)

        void setCustomTrackColors(const Color &onColor, const Color &offColor);
        void setCustomThumbColors(const Color &onColor, const Color &offColor);
        void clearCustomColors();

        static std::shared_ptr<ToggleBtnComp> create(const CompConfig &config);
        static std::shared_ptr<ToggleBtnComp>
        create(const std::string &label,
               const ToggleBtnCallback &callback = nullptr,
               bool toggled = false,
               const CompConfig &config = CompConfig{});

        void onDraw(SceneDrawContext &state) override;
        bool onMouseButton(const Events::MouseButtonEvent &e) override;
        void prepareUI(SceneUIPrepareCtx &state) override;

      private:
        void prepStyle(
            const std::shared_ptr<Core::Style::BessTheme> &theme) override;

        bool m_toggled = false;
        bool m_showLabel = true;
        float m_labelTrackSpacing = 4.f;
        glm::vec2 m_trackSize{24.f, 12.f};
        glm::vec2 m_thumbSize{12.f, 12.f};
        UINode *m_trackNode = nullptr;
        UINode *m_labelNode = nullptr;
        ToggleBtnCallback m_callback;
        Color m_trackOffColor;
        Color m_trackOnColor;
        Color m_thumbOffColor;
        Color m_thumbOnColor;
        std::optional<Color> m_customTrackOnColor;
        std::optional<Color> m_customTrackOffColor;
        std::optional<Color> m_customThumbOnColor;
        std::optional<Color> m_customThumbOffColor;
    };
} // namespace Bess::Canvas::UI
