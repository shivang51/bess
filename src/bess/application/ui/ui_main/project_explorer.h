#pragma once

#include "common/bess_api.h"
#include "common/bess_uuid.h"
#include "ui/ui_panel.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Bess::UI {
    class BESS_API ProjectExplorer : public Panel {
      public:
        ProjectExplorer();
        ~ProjectExplorer() override;

        void onDraw() override;

        void onBeforeDraw() override;

        void onAfterDraw() override;

        void groupSelectedNodes();
        void groupOnNets();

      private:
        void drawContextMenu();

        static bool drawLeafNode(size_t key,
                                 uint64_t nodeId,
                                 const char *label,
                                 bool selected,
                                 bool multiSelectMode,
                                 bool *doubleClicked = nullptr);

        int32_t m_lastSelectedIndex = -1;
        size_t m_nodesKeyCounter = 0;
        std::string m_searchQuery;
        bool m_filterInputs = false;
        bool m_filterOutputs = false;
        bool m_filterProbes = false;
        bool m_filterConnections = false;
        bool m_isMultiSelected = false;
        std::vector<UUID> m_lastDisplayedOrder;

        struct ExplorerCache;
        std::unique_ptr<ExplorerCache> m_cache;
    };
} // namespace Bess::UI
