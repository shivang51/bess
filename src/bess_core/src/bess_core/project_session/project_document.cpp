#include "bess_core/project_session/project_document.h"

#include "bess_core/project_session/status.h"
#include "simulation_engine.h"

#include "json/value.h"

#include <format>
#include <system_error>

namespace Bess {
    namespace {
        std::filesystem::path normPath(const std::filesystem::path &path) {
            std::error_code ec;
            auto abs = std::filesystem::absolute(path, ec);
            return (ec ? path : abs).lexically_normal();
        }
    } // namespace

    ProjectDoc::ProjectDoc(std::shared_ptr<SimEngine::SimulationEngine> sim,
                           DocOpts opts)
        : m_sim(std::move(sim)),
          m_opts(opts) {
    }

    ProjectDoc::~ProjectDoc() = default;

    const std::string &ProjectDoc::name() const noexcept {
        return m_info.name;
    }

    std::string &ProjectDoc::nameRef() {
        return m_info.name;
    }

    const std::filesystem::path &ProjectDoc::path() const noexcept {
        return m_info.path;
    }

    bool ProjectDoc::hasPath() const noexcept {
        return m_info.hasPath();
    }

    DocInfo ProjectDoc::info() const {
        return m_info;
    }

    void ProjectDoc::setName(std::string name) {
        m_info.name = name.empty() ? "Unnamed" : std::move(name);
    }

    void ProjectDoc::setPath(std::filesystem::path path) {
        m_info.path = normPath(path);
    }

    void ProjectDoc::clearPath() {
        m_info.path.clear();
        m_info.bytes = 0;
    }

    Status ProjectDoc::validateDrivers(const Json::Value &json) const {
        if (json.isMember("sim_engine_data") &&
            !json["sim_engine_data"].isObject()) {
            return Status::fail(Err::schema,
                                "sim_engine_data must be an object");
        }

        const auto &simData = json["sim_engine_data"];

        if (simData.isMember("drivers") && !simData["drivers"].isObject()) {
            return Status::fail(Err::schema,
                                "drivers must be an object in sim_engine_data");
        }

        const auto &driversJson = simData["drivers"];
        const auto &drivers = m_sim->getDrivers();

        HashSet<std::string> driverNames;
        for (const auto &driver : drivers) {
            driverNames.insert(driver->getName());
        }

        for (const auto &driverName : driversJson.getMemberNames()) {
            const auto &driverJson = driversJson[driverName];
            if (!driverJson.empty() && !driverNames.contains(driverName)) {
                return Status::fail(
                    Err::faulted,
                    std::format("Required sim driver '{}' not found",
                                driverName));
            }
        }

        return Status::ok();
    }

    Status ProjectDoc::validatePlugins(const Json::Value &json) const {
        (void)json;
        return Status::ok();
    }
} // namespace Bess
