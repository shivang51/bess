#pragma once

#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "glm.hpp"
#include "ui/ui_panel.h"
#include <string>
#include <unordered_map>

namespace Bess::UI {
    class BESS_API PropertiesPanel : public Panel {
      public:
        PropertiesPanel();
        void onDraw() override;

      private:
        void resetEditBuffers(const UUID &nextEntityId);

        UUID m_editingEntityId = UUID::null;
        std::string m_nameBuffer;
        bool m_draggingPos = false;
        glm::vec3 m_dragStartPos{0.f};
        bool m_editingConnColor = false;
        glm::vec4 m_editStartConnColor{1.f};
        std::unordered_map<int, std::string> m_inputStrBuffers;
    };
} // namespace Bess::UI
