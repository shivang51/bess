#pragma once

#include "bess_core/project_session/status.h"
#include "bess_core/utils/buffer.h"
#include "common/bess_api.h"
#include "common/sub_system.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace Bess {
    class ProjectDoc;

    namespace SimEngine {
        class SimulationEngine;
    }

    namespace Core {
        class SceneDriver;

        // Handles reading and writing BESS's chunked binary project archive
        // ("BESS" header + CRC32 + FourCC chunks). Unknown chunks are skipped
        // on load so older builds stay resilient against newer/plugin data.
        class BESS_API ProjectArchiveService : public ISubSystem {
          public:
            static constexpr std::array<char, 4> kMagic = {'B', 'E', 'S', 'S'};
            static constexpr uint16_t kFormatVersion = 1;
            static constexpr size_t kHeaderSize = 24;

            static constexpr std::array<char, 4> kChunkMeta = {
                'M', 'E', 'T', 'A'};
            static constexpr std::array<char, 4> kChunkSimEngine = {
                'S', 'I', 'M', 'E'};
            static constexpr std::array<char, 4> kChunkScene = {
                'S', 'C', 'N', 'V'};

            ProjectArchiveService() = default;
            ~ProjectArchiveService() override = default;

            void onInit() override {
            }

            void onDestroy() override {
            }

            // Standard IEEE CRC32 used to verify the chunk payload block.
            [[nodiscard]] static uint32_t computeCrc32(const void *data,
                                                       size_t len) noexcept;

            // Quick magic-byte check to tell binary archives apart from older
            // JSON project files.
            [[nodiscard]] bool
            isBinaryBuffer(const Utils::Buffer &buf) const noexcept;
            [[nodiscard]] bool
            isBinaryArchiveFile(const std::filesystem::path &path) const;

            // Packs project metadata, SimulationEngine state, and Scene
            // registries into a single archive buffer.
            [[nodiscard]] Status
            encodeProject(const ProjectDoc &doc,
                          const SceneDriver *scenes,
                          const ::Bess::SimEngine::SimulationEngine &sim,
                          Utils::Buffer &out) const;

            // Verifies the header, CRC32, and sim drivers before touching live
            // simulation or scene state.
            [[nodiscard]] Status
            decodeProject(const Utils::Buffer &in,
                          ProjectDoc &doc,
                          SceneDriver *scenes,
                          ::Bess::SimEngine::SimulationEngine &sim) const;

            // Writes the archive atomically via a temp sibling file and backup
            // swap so a failed save cannot corrupt an existing file.
            [[nodiscard]] Status writeFile(const std::filesystem::path &path,
                                           const Utils::Buffer &data,
                                           size_t maxBytes,
                                           bool mkDirs = false) const;

            // Reads an archive file into `out`, rejecting files over
            // `maxBytes`.
            [[nodiscard]] Status readFile(const std::filesystem::path &path,
                                          Utils::Buffer &out,
                                          size_t maxBytes) const;
        };
    } // namespace Core
} // namespace Bess
