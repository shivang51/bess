#pragma once

#include "bess_core/project_session/project_document.h"
#include "bess_core/project_session/status.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "common/sub_sys_container.h"
#include "common/sub_system.h"

#include <filesystem>
#include <memory>
#include <string>

namespace Bess {
    namespace SimEngine {
        class SimulationEngine;
    } // namespace SimEngine

    struct SessOpts {
        DocOpts doc;
    };

    struct SessView {
        StateId state = 0;
        bool undo = false;
        bool redo = false;
        bool dirty = true;
        bool busy = false;
        bool faulted = false;
    };

    class ProjectSession : public ISubSysContainer, public ISubSystem {
      public:
        explicit ProjectSession(SessOpts opts = {});
        ~ProjectSession() override;

        ProjectSession(const ProjectSession &) = delete;
        ProjectSession &operator=(const ProjectSession &) = delete;
        ProjectSession(ProjectSession &&) = delete;
        ProjectSession &operator=(ProjectSession &&) = delete;

        void onBeginFrame() override;
        void onEndFrame() override;
        void onPreUpdate() override;
        void onUpdate(TimeMs dt) override;
        void onPreDraw() override;
        void onDraw() override;
        void onPostDraw() override;
        void onInit() override;
        void onDestroy() override;

        [[nodiscard]] Status setName(std::string name);

        [[nodiscard]] bool dirty() const;
        [[nodiscard]] bool busy() const;
        [[nodiscard]] bool faulted() const;
        [[nodiscard]] SessView view() const;
        void clearHist();
        [[nodiscard]] Status recover();

        [[nodiscard]] Status newProj(std::string name = "Unnamed");
        [[nodiscard]] Status save();
        [[nodiscard]] Status saveAs(const std::filesystem::path &path);
        [[nodiscard]] Status load(const std::filesystem::path &path);

        [[nodiscard]] ProjectDoc &doc();
        [[nodiscard]] const ProjectDoc &doc() const;
        [[nodiscard]] SimEngine::SimulationEngine &sim();
        [[nodiscard]] const SimEngine::SimulationEngine &sim() const;

        [[nodiscard]] Core::SceneDriverV2 &scenesV2();
        [[nodiscard]] const Core::SceneDriverV2 &scenesV2() const;

      private:
        class Impl;

        std::shared_ptr<Core::SceneDriverV2> m_scenesV2;
        std::shared_ptr<SimEngine::SimulationEngine> m_sim;
        std::unique_ptr<ProjectDoc> m_doc;
        std::unique_ptr<Impl> m;
    };
} // namespace Bess
