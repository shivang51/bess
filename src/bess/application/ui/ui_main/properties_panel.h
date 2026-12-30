#pragma once

#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "glm.hpp"
#include "ui/ui_panel.h"
#include <string>
#include <unordered_map>

namespace Bess::Core::Canvas {
    class ISceneState;
}

namespace Bess::UI {
    class BESS_API PropertiesPanel : public Panel {
      public:
        PropertiesPanel();
        void onDraw() override;

      private:
        void resetEditBuffers(Core::Canvas::ISceneState *sceneState,
                              const UUID &nextEntityId);

        UUID m_editingEntityId = UUID::null;
        std::string m_nameBuffer;
        bool m_editingName = false;
        bool m_draggingPos = false;
        glm::vec3 m_dragStartPos{0.f};
        bool m_editingConnColor = false;
        glm::vec4 m_editStartConnColor{1.f};
        int m_editingInputScalarPort = -1;
        std::unordered_map<int, double> m_inputScalarBuffers;
        int m_editingInputStrPort = -1;
        std::unordered_map<int, std::string> m_inputStrBuffers;
        int m_editingPortInputScalar = -1;
        std::unordered_map<int, double> m_portInputScalarBuffers;
        int m_editingPortInputStr = -1;
        std::unordered_map<int, std::string> m_portInputStrBuffers;
        UUID m_editingPortLabelId = UUID::null;
        std::unordered_map<UUID, std::string> m_portLabelBuffers;
        std::string m_textContentBuffer;
        bool m_editingTextContent = false;
        bool m_draggingTextFontSize = false;
        float m_dragStartTextFontSize = 14.f;
        bool m_editingTextColor = false;
        glm::vec4 m_editStartTextColor{1.f};
        bool m_editingGroupColor = false;
        glm::vec4 m_editStartGroupColor{0.f};
        bool m_editingGroupBorderColor = false;
        glm::vec4 m_editStartGroupBorderColor{0.f};
        bool m_draggingGroupPadding = false;
        float m_dragStartGroupPadding = 24.f;
        bool m_draggingImageScale = false;
        glm::vec2 m_dragStartImageScale{200.f, 150.f};
        bool m_draggingMonitorTimeScale = false;
        float m_dragStartMonitorTimeScale = 1.f;
        bool m_draggingMonitorVoltageScale = false;
        float m_dragStartMonitorVoltageScale = 1.f;
        bool m_draggingMonitorScale = false;
        glm::vec2 m_dragStartMonitorScale{380.f, 230.f};
    };
} // namespace Bess::UI
