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
    };
} // namespace Bess::UI
