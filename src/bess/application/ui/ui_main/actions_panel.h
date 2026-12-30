#pragma once

#include "common/bess_api.h"
#include "ui/ui_panel.h"

namespace Bess::UI {
    class BESS_API ActionsPanel : public Panel {
      public:
        ActionsPanel();

      private:
        void onDraw() override;

        char m_filter[128] = {};
        // 0 all, 1 app, 2 project, 3 scene.
        uint8_t m_scopeFilter = 0;
    };
} // namespace Bess::UI
