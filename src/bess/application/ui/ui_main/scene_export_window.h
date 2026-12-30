#pragma once

#include "common/bess_api.h"

#include "common/bess_uuid.h"
#include "ui/ui_panel.h"
#include <filesystem>
#include <memory>

namespace Bess::Core::Canvas {
    class ISceneBase;
}

namespace Bess::UI {
    struct BESS_API SceneBounds {
        glm::vec2 min, max;
    };

    struct BESS_API SceneSnapsInfo {
        glm::ivec2 count;
        glm::vec2 span;
        glm::vec2 size;
    };

    struct BESS_API SceneExportInfo {
        SceneBounds sceneBounds;
        SceneSnapsInfo snapsInfo;
        float scale;
        glm::ivec2 imgSize;
        std::filesystem::path path;
        UUID sceneId = UUID::null;
        bool schematicMode = false;
    };

    class BESS_API SceneExportWindow : public Panel {
      public:
        SceneExportWindow();

        void onShow() override;
        void onBeforeDraw() override;
        void onDraw() override;

      private:
        void refreshSelectedScene();
        std::shared_ptr<Core::Canvas::ISceneBase> getSelectedScene() const;
        std::string getSceneLabel(
            const std::shared_ptr<Core::Canvas::ISceneBase> &scene) const;

        static SceneBounds computeSceneBounds(
            const std::shared_ptr<Core::Canvas::ISceneBase> &scene);
        static SceneExportInfo getSceneExportInfo(
            const std::shared_ptr<Core::Canvas::ISceneBase> &scene,
            const SceneBounds &bounds,
            float zoom);
        static void
        exportScene(const std::shared_ptr<Core::Canvas::ISceneBase> &scene,
                    const SceneExportInfo &info);

      private:
        std::string fileName = "bess_scene_export";
        std::string exportPath;
        std::filesystem::path defaultExportPath;

        SceneBounds sceneBounds;
        glm::vec2 imgSize;
        UUID m_selectedSceneId = UUID::null;

        int zoom = 4;
        bool m_exportSchematic = false;
    };
} // namespace Bess::UI
