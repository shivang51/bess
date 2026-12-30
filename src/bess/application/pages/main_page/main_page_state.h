#pragma once

#include "bess_core/project_session/status.h"
#include "common/bess_api.h"
#include "common/events.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace Bess::Pages {
    struct BESS_API PageActionFlags {
        bool openProject = false;
        bool saveProject = false;
    };

    struct BESS_API HierarchicalSceneLayoutResult {
        size_t laidOutNodes = 0;
        size_t uniqueEdges = 0;
        bool applied = false;
    };

    struct BESS_API VerilogImportStatus {
        float progress = 0.f;
        std::string stageMessage;
        bool importing = false;
        bool finished = false;
        bool failed = false;
    };

    class BESS_API MainPageState {
      public:
        MainPageState();
        ~MainPageState();

        MainPageState(const MainPageState &) = delete;
        MainPageState &operator=(const MainPageState &) = delete;

        void update();

        bool importVerilogFile(const std::string &path,
                               std::string *errorMessage = nullptr);
        bool importVerilogFiles(const std::vector<std::string> &paths,
                                std::string *errorMessage = nullptr);
        HierarchicalSceneLayoutResult applyHierarchicalLayoutToActiveScene();
        void startVerilogImport(const std::string &path);
        void startVerilogImport(const std::vector<std::string> &paths);
        VerilogImportStatus
        advanceVerilogImport(std::string *errorMessage = nullptr);
        void cancelVerilogImport();

        void init();

        PageActionFlags actionFlags = {};

      private:
        [[nodiscard]] Status resetProj();
        void onWindowDropped(const Events::WindowDropEvent &event);

      private:
        struct VerilogImportSession;
        std::unique_ptr<VerilogImportSession> m_verilogImportSession;
    };
} // namespace Bess::Pages
