#include "bess_core/project_session/project_session.h"

#include "bess_core/project_session/project_archive_service.h"
#include "bess_core/project_session/project_transaction.h"
#include "bess_core/scene/components_scene.h"
#include "bess_core/scene/scene_clipboard.h"
#include "bess_core/scene/scene_driver.h"
#include "simulation_engine.h"

#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace Bess {
    namespace {
        void resetScenesToEmpty(Core::SceneDriver &scenes) {
            scenes.clearScenes();
            auto scene = std::make_shared<Core::Canvas::ComponentsScene>();
            scene->init();
            scenes.registerScene(scene);
            scenes.setRootSceneId(scene->getSceneId());
            scenes.setActiveSceneId(scene->getSceneId());
        }
    } // namespace

    class ProjectSession::Impl {
      public:
        explicit Impl(SessOpts opts) : opts(std::move(opts)) {
        }

        SessOpts opts;
        mutable std::mutex mu;
        StateId state = 1;
        StateId next = 1;
        std::optional<StateId> saved;
        bool busy = false;
        bool faulted = false;
    };

    ProjectSession::ProjectSession(SessOpts opts)
        : m(std::make_unique<Impl>(std::move(opts))) {
        m_scenes = addSubSystem<Core::SceneDriver>();
        addSubSystem<ProjectTx>();
        addSubSystem<Core::ProjectArchiveService>();
        m_sim = addSubSystem<SimEngine::SimulationEngine>();
    }

    ProjectSession::~ProjectSession() = default;

    void ProjectSession::onBeginFrame() {
        ISubSysContainer::beginFrame();
    }

    void ProjectSession::onEndFrame() {
        ISubSysContainer::endFrame();
    }

    void ProjectSession::onPreUpdate() {
        ISubSysContainer::preUpdate();
    }

    void ProjectSession::onUpdate(TimeMs dt) {
        ISubSysContainer::update(dt);
    }

    void ProjectSession::onPreDraw() {
        ISubSysContainer::preDraw();
    }

    void ProjectSession::onDraw() {
        ISubSysContainer::draw();
    }

    void ProjectSession::onPostDraw() {
        ISubSysContainer::postDraw();
    }

    void ProjectSession::onInit() {
        if (m_doc || m_destroyed) {
            return;
        }
        ISubSysContainer::init();
        m_doc = std::make_unique<ProjectDoc>(m_sim, m->opts.doc);
    }

    void ProjectSession::onDestroy() {
        {
            std::lock_guard lock(m->mu);
            m->busy = false;
        }
        if (Core::Canvas::SceneClipboard::isAlive()) {
            Core::Canvas::SceneClipboard::instance().clear();
        }
        m_doc.reset();
        ISubSysContainer::destroy();
        m_sim.reset();
        m_scenes.reset();
    }

    Status ProjectSession::setName(std::string name) {
        if (!m_doc) {
            return Status::fail(Err::invalid,
                                "project session is not initialized");
        }
        std::lock_guard lock(m->mu);
        if (m->faulted) {
            return Status::fail(Err::faulted, "project session is faulted");
        }
        if (m->busy) {
            return Status::fail(Err::busy,
                                "another project edit is in progress");
        }
        if (name.empty()) {
            name = "Unnamed";
        }
        if (name == m_doc->name()) {
            return Status::ok();
        }
        m_doc->setName(std::move(name));
        m->state = ++m->next;
        return Status::ok();
    }

    bool ProjectSession::dirty() const {
        bool docDirty = false;
        {
            std::lock_guard lock(m->mu);
            docDirty = !m->saved || *m->saved != m->state;
        }
        if (docDirty) {
            return true;
        }
        if (hasSubSystem<ProjectTx>()) {
            const auto txn = getSubSystem<ProjectTx>();
            if (txn && txn->isDirty()) {
                return true;
            }
        }
        return false;
    }

    bool ProjectSession::busy() const {
        std::lock_guard lock(m->mu);
        return m->busy;
    }

    bool ProjectSession::faulted() const {
        std::lock_guard lock(m->mu);
        return m->faulted;
    }

    SessView ProjectSession::view() const {
        bool txUndo = false;
        bool txRedo = false;
        bool txDirty = false;
        if (hasSubSystem<ProjectTx>()) {
            if (const auto txn = getSubSystem<ProjectTx>()) {
                txUndo = txn->canUndo();
                txRedo = txn->canRedo();
                txDirty = txn->isDirty();
            }
        }
        std::lock_guard lock(m->mu);
        SessView view;
        view.state = m->state;
        view.undo = !m->busy && !m->faulted && txUndo;
        view.redo = !m->busy && !m->faulted && txRedo;
        view.dirty = (!m->saved || *m->saved != m->state) || txDirty;
        view.busy = m->busy;
        view.faulted = m->faulted;
        return view;
    }

    void ProjectSession::clearHist() {
        {
            std::lock_guard lock(m->mu);
            if (m->busy) {
                return;
            }
        }
        if (hasSubSystem<ProjectTx>()) {
            if (auto txn = getSubSystem<ProjectTx>()) {
                txn->clear(false);
            }
        }
    }

    Status ProjectSession::recover() {
        {
            std::lock_guard lock(m->mu);
            if (m->busy) {
                return Status::fail(Err::busy,
                                    "another project edit is in progress");
            }
            m->faulted = false;
            m->saved.reset();
            m->state = ++m->next;
        }
        if (hasSubSystem<ProjectTx>()) {
            if (auto txn = getSubSystem<ProjectTx>()) {
                txn->clear(false);
            }
        }
        return Status::ok();
    }

    Status ProjectSession::newProj(std::string name) {
        if (!m_doc || !m_scenes || !m_sim) {
            return Status::fail(Err::invalid,
                                "project session is not initialized");
        }

        const auto archive = hasSubSystem<Core::ProjectArchiveService>()
                                 ? getSubSystem<Core::ProjectArchiveService>()
                                 : nullptr;
        Core::Utils::Buffer oldSnap;
        DocInfo oldInfo;
        {
            std::lock_guard lock(m->mu);
            if (m->faulted) {
                return Status::fail(Err::faulted, "project session is faulted");
            }
            if (m->busy) {
                return Status::fail(Err::busy,
                                    "another project edit is in progress");
            }
            m->busy = true;
        }

        try {
            if (archive) {
                const auto snapStatus = archive->encodeProject(
                    *m_doc, m_scenes.get(), *m_sim, oldSnap);
                if (!snapStatus) {
                    std::lock_guard lock(m->mu);
                    m->busy = false;
                    return snapStatus;
                }
            }
            oldInfo = m_doc->info();
        } catch (const std::exception &ex) {
            std::lock_guard lock(m->mu);
            m->busy = false;
            return Status::fail(
                Err::except,
                std::string("could not snapshot current project: ") +
                    ex.what());
        } catch (...) {
            std::lock_guard lock(m->mu);
            m->busy = false;
            return Status::fail(Err::except,
                                "could not snapshot current project");
        }

        Status status = Status::ok();
        try {
            m_sim->clear();
            resetScenesToEmpty(*m_scenes);
            m_doc->setName(name.empty() ? "Unnamed" : std::move(name));
            m_doc->clearPath();
        } catch (const std::exception &ex) {
            status = Status::fail(Err::except,
                                  std::string("could not create project: ") +
                                      ex.what());
        } catch (...) {
            status = Status::fail(Err::except, "could not create project");
        }

        if (!status) {
            Status roll = Status::ok();
            if (archive && oldSnap.size() > 0) {
                roll = archive->decodeProject(
                    oldSnap, *m_doc, m_scenes.get(), *m_sim);
            }
            m_doc->m_info = oldInfo;
            if (!roll) {
                std::lock_guard lock(m->mu);
                m->faulted = true;
                m->busy = false;
                return Status::fail(
                    Err::rollback,
                    "new project failed and rollback also failed");
            }
        }

        if (status && hasSubSystem<ProjectTx>()) {
            if (auto txn = getSubSystem<ProjectTx>()) {
                txn->clear(true);
            }
        }

        std::lock_guard lock(m->mu);
        m->busy = false;
        if (!status) {
            return status;
        }
        m->state = ++m->next;
        m->saved.reset();
        return Status::ok();
    }

    Status ProjectSession::save() {
        if (!m_doc) {
            return Status::fail(Err::invalid,
                                "project session is not initialized");
        }
        if (!m_doc->hasPath()) {
            return Status::fail(Err::noPath, "project has no save path");
        }
        return saveAs(m_doc->path());
    }

    Status ProjectSession::saveAs(const std::filesystem::path &path) {
        if (!m_doc || !m_scenes || !m_sim) {
            return Status::fail(Err::invalid,
                                "project session is not initialized");
        }

        const auto archive = hasSubSystem<Core::ProjectArchiveService>()
                                 ? getSubSystem<Core::ProjectArchiveService>()
                                 : nullptr;
        if (!archive) {
            return Status::fail(Err::invalid,
                                "project archive service is unavailable");
        }

        StateId state = 0;
        {
            std::lock_guard lock(m->mu);
            if (m->faulted) {
                return Status::fail(Err::faulted, "project session is faulted");
            }
            if (m->busy) {
                return Status::fail(Err::busy,
                                    "another project edit is in progress");
            }
            m->busy = true;
            state = m->state;
        }

        Status status = Status::ok();
        try {
            Core::Utils::Buffer encoded;
            status = archive->encodeProject(
                *m_doc, m_scenes.get(), *m_sim, encoded);
            if (status) {
                status = archive->writeFile(
                    path, encoded, m->opts.doc.maxBytes, m->opts.doc.mkDirs);
            }
            if (status) {
                m_doc->setPath(path);
                std::error_code ec;
                m_doc->m_info.bytes =
                    std::filesystem::file_size(m_doc->path(), ec);
                if (ec) {
                    m_doc->m_info.bytes = 0;
                }
            }
        } catch (const std::exception &ex) {
            status = Status::fail(Err::except,
                                  std::string("could not save project: ") +
                                      ex.what());
        } catch (...) {
            status = Status::fail(Err::except, "could not save project");
        }

        if (status && hasSubSystem<ProjectTx>()) {
            if (auto txn = getSubSystem<ProjectTx>()) {
                txn->markSaved();
            }
        }

        std::lock_guard lock(m->mu);
        m->busy = false;
        if (!status) {
            return status;
        }
        m->saved = state;
        return Status::ok();
    }

    Status ProjectSession::load(const std::filesystem::path &path) {
        if (!m_doc || !m_scenes || !m_sim) {
            return Status::fail(Err::invalid,
                                "project session is not initialized");
        }

        const auto archive = hasSubSystem<Core::ProjectArchiveService>()
                                 ? getSubSystem<Core::ProjectArchiveService>()
                                 : nullptr;
        if (!archive) {
            return Status::fail(Err::invalid,
                                "project archive service is unavailable");
        }

        {
            std::lock_guard lock(m->mu);
            if (m->faulted) {
                return Status::fail(Err::faulted, "project session is faulted");
            }
            if (m->busy) {
                return Status::fail(Err::busy,
                                    "another project edit is in progress");
            }
            m->busy = true;
        }

        Core::Utils::Buffer nextBin;
        Status status = Status::ok();
        try {
            status = archive->readFile(path, nextBin, m->opts.doc.maxBytes);
        } catch (const std::exception &ex) {
            status = Status::fail(Err::except,
                                  std::string("could not read project: ") +
                                      ex.what());
        } catch (...) {
            status = Status::fail(Err::except, "could not read project");
        }
        if (!status) {
            std::lock_guard lock(m->mu);
            m->busy = false;
            return status;
        }

        Core::Utils::Buffer oldSnap;
        DocInfo oldInfo;
        try {
            status = archive->encodeProject(
                *m_doc, m_scenes.get(), *m_sim, oldSnap);
            if (!status) {
                std::lock_guard lock(m->mu);
                m->busy = false;
                return status;
            }
            oldInfo = m_doc->info();
        } catch (const std::exception &ex) {
            std::lock_guard lock(m->mu);
            m->busy = false;
            return Status::fail(
                Err::except,
                std::string("could not snapshot current project: ") +
                    ex.what());
        } catch (...) {
            std::lock_guard lock(m->mu);
            m->busy = false;
            return Status::fail(Err::except,
                                "could not snapshot current project");
        }

        auto rollbackLoad = [&]() -> Status {
            const Status roll = archive->decodeProject(
                oldSnap, *m_doc, m_scenes.get(), *m_sim);
            m_doc->m_info = oldInfo;
            return roll;
        };

        status = archive->decodeProject(
            nextBin, *m_doc, m_scenes.get(), *m_sim);

        if (!status) {
            const auto roll = rollbackLoad();
            std::lock_guard lock(m->mu);
            m->busy = false;
            if (!roll) {
                m->faulted = true;
                return Status::fail(
                    Err::rollback,
                    "load failed and the old project could not be restored");
            }
            return status;
        }

        try {
            m_doc->setPath(path);
            std::error_code ec;
            m_doc->m_info.bytes = std::filesystem::file_size(m_doc->path(), ec);
            if (ec) {
                m_doc->m_info.bytes = 0;
            }
        } catch (const std::exception &ex) {
            status = Status::fail(
                Err::except,
                std::string("could not finish loading project: ") + ex.what());
        } catch (...) {
            status =
                Status::fail(Err::except, "could not finish loading project");
        }

        if (!status) {
            const auto roll = rollbackLoad();
            std::lock_guard lock(m->mu);
            m->busy = false;
            if (!roll) {
                m->faulted = true;
                return Status::fail(
                    Err::rollback,
                    "load failed and the old project could not be restored");
            }
            return status;
        }

        if (hasSubSystem<ProjectTx>()) {
            if (auto txn = getSubSystem<ProjectTx>()) {
                txn->clear(true);
            }
        }

        std::lock_guard lock(m->mu);
        m->state = ++m->next;
        m->saved = m->state;
        m->busy = false;
        return Status::ok();
    }

    ProjectDoc &ProjectSession::doc() {
        if (!m_doc) {
            throw std::logic_error("ProjectSession is not initialized");
        }
        return *m_doc;
    }

    const ProjectDoc &ProjectSession::doc() const {
        if (!m_doc) {
            throw std::logic_error("ProjectSession is not initialized");
        }
        return *m_doc;
    }

    SimEngine::SimulationEngine &ProjectSession::sim() {
        if (!m_sim) {
            throw std::logic_error("ProjectSession is not initialized");
        }
        return *m_sim;
    }

    const SimEngine::SimulationEngine &ProjectSession::sim() const {
        if (!m_sim) {
            throw std::logic_error("ProjectSession is not initialized");
        }
        return *m_sim;
    }

    Core::SceneDriver &ProjectSession::scenes() {
        if (!m_scenes) {
            throw std::logic_error("ProjectSession is not initialized");
        }
        return *m_scenes;
    }

    const Core::SceneDriver &ProjectSession::scenes() const {
        if (!m_scenes) {
            throw std::logic_error("ProjectSession is not initialized");
        }
        return *m_scenes;
    }
} // namespace Bess
