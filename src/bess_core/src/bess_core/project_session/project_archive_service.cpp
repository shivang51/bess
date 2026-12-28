#include "bess_core/project_session/project_archive_service.h"
#include "bess_core/project_session/project_document.h"
#include "bess_core/scene_v2/components_scene.h"
#include "bess_core/scene_v2/module_ops.h"
#include "bess_core/scene_v2/scene_binary_serializer.h"
#include "bess_core/scene_v2/scene_driver.h"
#include "common/bess_uuid.h"
#include "common/logger.h"
#include "json/reader.h"
#include "json/value.h"
#include "json/writer.h"
#include "simulation_engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace Bess::Core {
    namespace {
        constexpr uint16_t kChunkVerMeta = 1;
        constexpr uint16_t kChunkVerSimEngine = 1;
        constexpr uint16_t kChunkVerSceneV2 = 1;

        std::filesystem::path normPath(const std::filesystem::path &path) {
            std::error_code ec;
            auto abs = std::filesystem::absolute(path, ec);
            return (ec ? path : abs).lexically_normal();
        }

        std::filesystem::path tmpPath(const std::filesystem::path &path) {
            static std::atomic<uint64_t> seq{0};
            const auto tick =
                std::chrono::steady_clock::now().time_since_epoch().count();
            return path.parent_path() /
                   (path.filename().string() + ".tmp." + std::to_string(tick) +
                    "." + std::to_string(seq.fetch_add(1)));
        }

        Status fsFail(std::string action,
                      const std::filesystem::path &path,
                      const std::error_code &ec) {
            return Status::fail(Err::io,
                                std::move(action) + " '" + path.string() +
                                    "': " + ec.message());
        }

        std::string writeCompactJson(const Json::Value &val) {
            Json::StreamWriterBuilder builder;
            builder["indentation"] = "";
            return Json::writeString(builder, val);
        }

        bool parseJsonString(const std::string &str,
                             Json::Value &out,
                             std::string &errs) {
            Json::CharReaderBuilder builder;
            builder["collectComments"] = false;
            std::istringstream iss(str);
            return Json::parseFromStream(builder, iss, &out, &errs);
        }

        bool appendChunk(Utils::Buffer &chunksBuf,
                         const std::array<char, 4> &tag,
                         uint16_t version,
                         const Utils::Buffer &payload) {
            if (payload.size() > std::numeric_limits<uint32_t>::max()) {
                return false;
            }
            chunksBuf.write(tag.data(), tag.size());
            Utils::writeBytes(chunksBuf, version);
            const uint16_t chunkFlags = 0;
            Utils::writeBytes(chunksBuf, chunkFlags);
            const uint32_t byteLen = static_cast<uint32_t>(payload.size());
            Utils::writeBytes(chunksBuf, byteLen);
            if (byteLen > 0) {
                chunksBuf.write(payload.bytes(), byteLen);
            }
            return true;
        }

        void resetV2ToEmptyScene(SceneDriverV2 &v2Scenes) {
            v2Scenes.clearScenes();
            auto scene = std::make_shared<Canvas::ComponentsScene>();
            scene->init();
            v2Scenes.registerScene(scene);
            v2Scenes.setRootSceneId(scene->getSceneId());
            v2Scenes.setActiveSceneId(scene->getSceneId());
        }

        struct DecodedChunk {
            std::array<char, 4> tag{};
            uint16_t version = 0;
            uint16_t flags = 0;
            Utils::Buffer payload;
        };
    } // namespace

    uint32_t ProjectArchiveService::computeCrc32(const void *data,
                                                 size_t len) noexcept {
        static const std::array<uint32_t, 256> table = []() {
            std::array<uint32_t, 256> t{};
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t c = i;
                for (int bit = 0; bit < 8; ++bit) {
                    c = (c & 1u) ? (0xEDB88320u ^ (c >> 1u)) : (c >> 1u);
                }
                t[i] = c;
            }
            return t;
        }();

        uint32_t crc = 0xFFFFFFFFu;
        const auto *bytes = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < len; ++i) {
            crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8u);
        }
        return crc ^ 0xFFFFFFFFu;
    }

    bool ProjectArchiveService::isBinaryBuffer(
        const Utils::Buffer &buf) const noexcept {
        if (buf.size() < kMagic.size()) {
            return false;
        }
        return std::memcmp(buf.bytes(), kMagic.data(), kMagic.size()) == 0;
    }

    bool ProjectArchiveService::isBinaryArchiveFile(
        const std::filesystem::path &path) const {
        if (path.empty()) {
            return false;
        }
        std::ifstream in(normPath(path), std::ios::binary);
        if (!in) {
            return false;
        }
        std::array<char, 4> header{};
        in.read(header.data(), static_cast<std::streamsize>(header.size()));
        return in.gcount() == static_cast<std::streamsize>(header.size()) &&
               header == kMagic;
    }

    Status ProjectArchiveService::encodeProject(
        const ProjectDoc &doc,
        const SceneDriverV2 *v2Scenes,
        const ::Bess::SimEngine::SimulationEngine &sim,
        Utils::Buffer &out) const {
        try {
            Utils::Buffer chunksBuf;
            uint32_t chunkCount = 0;

            // Project name and document schema.
            {
                Utils::Buffer metaBuf;
                Utils::writeBytes(metaBuf, doc.name());
                const uint32_t docSchema = doc.info().schema;
                Utils::writeBytes(metaBuf, docSchema);
                if (!appendChunk(
                        chunksBuf, kChunkMeta, kChunkVerMeta, metaBuf)) {
                    return Status::fail(Err::tooLarge,
                                        "Metadata chunk exceeds 4 GiB limit");
                }
                ++chunkCount;
            }

            // SimulationEngine currently only exposes JSON serialization, so
            // pack compact JSON inside the versioned SIME chunk for now.
            {
                Utils::Buffer simBuf;
                const std::string simJson = writeCompactJson(sim.toJson());
                Utils::writeBytes(simBuf, simJson);
                if (!appendChunk(chunksBuf,
                                 kChunkSimEngine,
                                 kChunkVerSimEngine,
                                 simBuf)) {
                    return Status::fail(
                        Err::tooLarge, "Simulation chunk exceeds 4 GiB limit");
                }
                ++chunkCount;
            }

            // Scene V2 binary registries and hierarchy.
            if (v2Scenes && v2Scenes->getSceneCount() > 0) {
                Utils::Buffer scnV2Buf;
                Canvas::SceneBinarySerializer::encodeSceneCollection(
                    *v2Scenes, scnV2Buf);
                if (!appendChunk(chunksBuf,
                                 kChunkSceneV2,
                                 kChunkVerSceneV2,
                                 scnV2Buf)) {
                    return Status::fail(Err::tooLarge,
                                        "Scene V2 chunk exceeds 4 GiB limit");
                }
                ++chunkCount;
            }

            const uint32_t crc32 =
                computeCrc32(chunksBuf.bytes(), chunksBuf.size());

            out.clear();
            out.reserve(kHeaderSize + chunksBuf.size());

            // 24-byte header: magic(4), version(2), flags(2), chunkCount(4),
            // crc32(4), reserved(8).
            out.write(kMagic.data(), kMagic.size());
            Utils::writeBytes(out, kFormatVersion);
            const uint16_t flags = 0;
            Utils::writeBytes(out, flags);
            Utils::writeBytes(out, chunkCount);
            Utils::writeBytes(out, crc32);
            const uint64_t reserved = 0;
            Utils::writeBytes(out, reserved);

            if (chunksBuf.size() > 0) {
                out.write(chunksBuf.bytes(), chunksBuf.size());
            }
            return Status::ok();
        } catch (const std::exception &ex) {
            return Status::fail(
                Err::except,
                std::string("Failed to encode binary project archive: ") +
                    ex.what());
        }
    }

    Status ProjectArchiveService::decodeProject(
        const Utils::Buffer &in,
        ProjectDoc &doc,
        SceneDriverV2 *v2Scenes,
        ::Bess::SimEngine::SimulationEngine &sim) const {
        if (in.size() < kHeaderSize || !isBinaryBuffer(in)) {
            return Status::fail(
                Err::parse, "File is not a valid BESS binary project archive");
        }

        Utils::Buffer stream;
        stream.assign(in.bytes(), in.size());

        try {
            std::array<char, 4> magic{};
            uint16_t formatVersion = 0;
            uint16_t flags = 0;
            uint32_t chunkCount = 0;
            uint32_t storedCrc32 = 0;
            uint64_t reserved = 0;

            stream.read(magic.data(), magic.size());
            Utils::readBytes(stream, formatVersion);
            Utils::readBytes(stream, flags);
            Utils::readBytes(stream, chunkCount);
            Utils::readBytes(stream, storedCrc32);
            Utils::readBytes(stream, reserved);
            (void)flags;
            (void)reserved;

            if (magic != kMagic) {
                return Status::fail(Err::parse, "Invalid BESS archive magic");
            }
            if (formatVersion == 0 || formatVersion > kFormatVersion) {
                return Status::fail(
                    Err::schema,
                    std::format("Unsupported binary archive version {}",
                                formatVersion));
            }

            const uint32_t actualCrc32 = computeCrc32(
                stream.bytes() + stream.readPos(), stream.remaining());
            if (actualCrc32 != storedCrc32) {
                return Status::fail(
                    Err::parse,
                    "Binary project archive checksum mismatch (corrupted or "
                    "truncated file)");
            }

            std::vector<DecodedChunk> chunks;
            chunks.reserve(std::min<uint32_t>(chunkCount, 64u));

            for (uint32_t i = 0; i < chunkCount; ++i) {
                DecodedChunk chunk;
                stream.read(chunk.tag.data(), chunk.tag.size());
                Utils::readBytes(stream, chunk.version);
                Utils::readBytes(stream, chunk.flags);
                uint32_t byteLen = 0;
                Utils::readBytes(stream, byteLen);
                if (!stream.canRead(byteLen)) {
                    return Status::fail(
                        Err::parse,
                        "Truncated chunk payload in binary project archive");
                }
                chunk.payload.assign(
                    stream.bytes() + stream.readPos(), byteLen);
                stream.skip(byteLen);
                chunks.push_back(std::move(chunk));
            }

            if (stream.remaining() != 0) {
                return Status::fail(
                    Err::parse,
                    "Unexpected trailing bytes in binary project archive");
            }

            const DecodedChunk *metaChunk = nullptr;
            const DecodedChunk *simChunk = nullptr;
            const DecodedChunk *scnV2Chunk = nullptr;

            for (const auto &chunk : chunks) {
                if (chunk.tag == kChunkMeta) {
                    metaChunk = &chunk;
                } else if (chunk.tag == kChunkSimEngine) {
                    simChunk = &chunk;
                } else if (chunk.tag == kChunkSceneV2) {
                    scnV2Chunk = &chunk;
                } else {
                    BESS_WARN("ProjectArchiveService: skipping unknown chunk "
                              "'{}{}{}{}' (v{}, {} bytes)",
                              chunk.tag[0],
                              chunk.tag[1],
                              chunk.tag[2],
                              chunk.tag[3],
                              chunk.version,
                              chunk.payload.size());
                }
            }

            // Parse and validate metadata and simulation data up front so a
            // bad file fails before we mutate any live state.
            std::string projectName = "Unnamed";
            uint32_t docSchema = 1;
            if (metaChunk) {
                Utils::Buffer metaBuf;
                metaBuf.assign(metaChunk->payload.bytes(),
                               metaChunk->payload.size());
                Utils::readBytes(metaBuf, projectName);
                Utils::readBytes(metaBuf, docSchema);
            }

            Json::Value simData{Json::objectValue};
            if (simChunk) {
                Utils::Buffer simBuf;
                simBuf.assign(simChunk->payload.bytes(),
                              simChunk->payload.size());
                std::string simJsonStr;
                Utils::readBytes(simBuf, simJsonStr);
                std::string errs;
                if (!parseJsonString(simJsonStr, simData, errs) ||
                    !simData.isObject()) {
                    return Status::fail(
                        Err::parse,
                        "Failed to parse simulation chunk in archive: " + errs);
                }

                Json::Value wrapper{Json::objectValue};
                wrapper["sim_engine_data"] = simData;
                const auto driverStatus = doc.validateDrivers(wrapper);
                if (!driverStatus) {
                    return driverStatus;
                }
            }

            try {
                sim.setSimulationState(
                    ::Bess::SimEngine::SimulationState::paused);
                sim.loadJson(simData);

                if (v2Scenes) {
                    if (scnV2Chunk) {
                        Utils::Buffer v2Buf;
                        v2Buf.assign(scnV2Chunk->payload.bytes(),
                                     scnV2Chunk->payload.size());
                        const auto v2Status =
                            Canvas::SceneBinarySerializer::decodeSceneCollection(
                                v2Buf, *v2Scenes, &sim);
                        if (!v2Status) {
                            return v2Status;
                        }
                        Canvas::ModulesV2::rebindAllModules(*v2Scenes, sim);
                    } else {
                        resetV2ToEmptyScene(*v2Scenes);
                    }
                }

                doc.setName(projectName);
                doc.m_info.schema = docSchema;
                sim.setSimulationState(
                    ::Bess::SimEngine::SimulationState::stopped);
                return Status::ok();
            } catch (const std::exception &ex) {
                return Status::fail(
                    Err::apply,
                    std::string("Could not apply binary archive data: ") +
                        ex.what());
            }
        } catch (const std::exception &ex) {
            return Status::fail(
                Err::parse,
                std::string("Failed to decode binary project archive: ") +
                    ex.what());
        }
    }

    Status ProjectArchiveService::writeFile(const std::filesystem::path &raw,
                                            const Utils::Buffer &data,
                                            size_t maxBytes,
                                            bool mkDirs) const {
        if (raw.empty()) {
            return Status::fail(Err::noPath, "project path is empty");
        }
        if (data.size() > maxBytes) {
            return Status::fail(
                Err::tooLarge,
                "encoded project exceeds the configured size limit");
        }

        const auto path = normPath(raw);
        const auto parent = path.parent_path();
        std::error_code ec;
        if (!parent.empty()) {
            const bool exists = std::filesystem::exists(parent, ec);
            if (ec) {
                return fsFail("could not inspect", parent, ec);
            }
            if (!exists) {
                if (!mkDirs) {
                    return Status::fail(Err::notFound,
                                        "target directory does not exist: " +
                                            parent.string());
                }
                std::filesystem::create_directories(parent, ec);
                if (ec) {
                    return fsFail("could not create directory", parent, ec);
                }
            } else if (!std::filesystem::is_directory(parent, ec)) {
                return ec ? fsFail("could not inspect", parent, ec)
                          : Status::fail(Err::notFile,
                                         "target parent is not a directory: " +
                                             parent.string());
            }
        }

        const bool targetExists = std::filesystem::exists(path, ec);
        if (ec) {
            return fsFail("could not inspect", path, ec);
        }
        if (targetExists && !std::filesystem::is_regular_file(path, ec)) {
            return ec ? fsFail("could not inspect", path, ec)
                      : Status::fail(Err::notFile,
                                     "project path is not a regular file: " +
                                         path.string());
        }

        const auto tmp = tmpPath(path);
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) {
                return Status::fail(Err::io,
                                    "could not open temporary project file: " +
                                        tmp.string());
            }
            if (data.size() > 0) {
                out.write(data.bytes(),
                          static_cast<std::streamsize>(data.size()));
            }
            out.flush();
            if (!out) {
                out.close();
                std::filesystem::remove(tmp, ec);
                return Status::fail(Err::io,
                                    "could not write temporary project file: " +
                                        tmp.string());
            }
        }

        std::filesystem::rename(tmp, path, ec);
        if (!ec) {
            return Status::ok();
        }

        // Some filesystems refuse to overwrite an existing target with rename;
        // stage the old file as a backup first so we can put it back on error.
        ec.clear();
        if (!std::filesystem::exists(path, ec)) {
            const auto err =
                ec ? fsFail("could not inspect", path, ec)
                   : Status::fail(Err::io,
                                  "could not install project file: " +
                                      path.string());
            std::error_code cleanEc;
            std::filesystem::remove(tmp, cleanEc);
            return err;
        }

        const auto bak = tmpPath(path).concat(".bak");
        ec.clear();
        std::filesystem::rename(path, bak, ec);
        if (ec) {
            const auto err =
                fsFail("could not stage old project file", path, ec);
            std::filesystem::remove(tmp, ec);
            return err;
        }

        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            const auto installErr = ec;
            std::error_code restoreErr;
            std::filesystem::rename(bak, path, restoreErr);
            std::error_code cleanErr;
            std::filesystem::remove(tmp, cleanErr);
            if (restoreErr) {
                return Status::fail(
                    Err::rollback,
                    "could not install the new project file or restore the "
                    "old file; recovery copy is at '" +
                        bak.string() + "'");
            }
            return fsFail("could not install project file", path, installErr);
        }

        std::filesystem::remove(bak, ec);
        return Status::ok();
    }

    Status ProjectArchiveService::readFile(const std::filesystem::path &raw,
                                           Utils::Buffer &out,
                                           size_t maxBytes) const {
        if (raw.empty()) {
            return Status::fail(Err::noPath, "project path is empty");
        }

        const auto path = normPath(raw);
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            return ec ? fsFail("could not inspect", path, ec)
                      : Status::fail(Err::notFound,
                                     "project file does not exist: " +
                                         path.string());
        }
        if (!std::filesystem::is_regular_file(path, ec)) {
            return ec ? fsFail("could not inspect", path, ec)
                      : Status::fail(Err::notFile,
                                     "project path is not a file: " +
                                         path.string());
        }

        const auto bytes = std::filesystem::file_size(path, ec);
        if (ec) {
            return fsFail("could not get file size for", path, ec);
        }
        if (bytes > maxBytes) {
            return Status::fail(
                Err::tooLarge,
                "project file exceeds the configured size limit");
        }

        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return Status::fail(
                Err::io, "could not open project file: " + path.string());
        }

        out.clear();
        out.setSize(static_cast<size_t>(bytes));
        if (bytes > 0) {
            in.read(out.bytes(), static_cast<std::streamsize>(bytes));
            if (!in || static_cast<uintmax_t>(in.gcount()) != bytes) {
                out.clear();
                return Status::fail(
                    Err::io, "could not read project file: " + path.string());
            }
        }
        out.resetReadHead();
        return Status::ok();
    }
} // namespace Bess::Core
