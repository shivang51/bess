#pragma once

#include "bess_core/project_session/status.h"

#include "json/value.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>

namespace Bess {
    class ProjectSession;

    namespace SimEngine {
        class SimulationEngine;
    }

    namespace Core {
        class ProjectArchiveService;
    }

    struct DocOpts {
        std::size_t maxBytes = std::size_t{256} * 1024U * 1024U;
        bool mkDirs = false;
    };

    struct DocInfo {
        std::filesystem::path path;
        std::string name = "Unnamed";
        std::uint32_t schema = 1;
        std::uintmax_t bytes = 0;

        [[nodiscard]] bool hasPath() const noexcept {
            return !path.empty();
        }
    };

    class ProjectDoc {
      public:
        explicit ProjectDoc(std::shared_ptr<SimEngine::SimulationEngine> sim,
                            DocOpts opts = {});
        ~ProjectDoc();

        ProjectDoc(const ProjectDoc &) = delete;
        ProjectDoc &operator=(const ProjectDoc &) = delete;
        ProjectDoc(ProjectDoc &&) = delete;
        ProjectDoc &operator=(ProjectDoc &&) = delete;

        [[nodiscard]] const std::string &name() const noexcept;
        [[nodiscard]] std::string &nameRef();
        [[nodiscard]] const std::filesystem::path &path() const noexcept;
        [[nodiscard]] bool hasPath() const noexcept;
        [[nodiscard]] DocInfo info() const;

      private:
        friend class ProjectSession;
        friend class Core::ProjectArchiveService;

        void setName(std::string name);
        void setPath(std::filesystem::path path);
        void clearPath();

        // Checks if all involved simulation drivers are registered.
        [[nodiscard]] Status validateDrivers(const Json::Value &json) const;

        // Checks if all involved plugins are available.
        [[nodiscard]] Status validatePlugins(const Json::Value &json) const;

        std::shared_ptr<SimEngine::SimulationEngine> m_sim;
        DocOpts m_opts;
        DocInfo m_info;
    };
} // namespace Bess
