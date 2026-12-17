/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
 *                                                                         *
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   LuxRender is free software; you can redistribute it and/or modify     *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   any later version.                                                    *
 *                                                                         *
 *   LuxRender is distributed in the hope that it will be useful,          *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the          *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program. If not, see <http://www.gnu.org/licenses/>   *
 *                                                                         *
 *   This project is based on PBRT; see <http://www.pbrt.org>              *
 ***************************************************************************/

#include "core/numa/coordinator.h"

#include "core/dynload.h"
#include "core/error.h"
#include "film/fleximage.h"
#include "core/numa/bind.h"
#include "core/numa/proto.h"
#include "core/numa/shm.h"
#include "core/numa/spawn.h"
#include "core/passclaim.h"
#include "core/renderstats.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

namespace lux2
{

    NodeSession::NodeSession(SceneDescription &desc, std::string sceneFile,
                             unsigned int nodeCount,
                             unsigned int threadsPerNode, int pinMode,
                             uint64_t seed)
        : m_desc(desc), m_sceneFile(std::move(sceneFile)),
          m_nodeCount(nodeCount), m_threadsPerNode(threadsPerNode),
          m_pinMode(pinMode), m_seed(seed)
    {
    }

    NodeSession::~NodeSession()
    {
        Teardown();
    }

    // Build the filter and master film from the scene description.
    bool NodeSession::Prepare()
    {
        if (m_prepared)
            return true;
        {
            auto &filterReg = DynamicLoader::registeredFilters();
            const std::string fname =
                m_desc.filterName.empty() ? "gaussian" : m_desc.filterName;
            auto it = filterReg.find(fname);
            if (it == filterReg.end())
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: no filter plugin '" << fname << "'";
                return false;
            }
            PluginContext pctx;
            pctx.params = &m_desc.filterParams;
            m_filter = it->second(pctx);
        }
        {
            auto &filmReg = DynamicLoader::registeredFilms();
            const std::string fname =
                m_desc.filmName.empty() ? "fleximage" : m_desc.filmName;
            auto it = filmReg.find(fname);
            if (it == filmReg.end())
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: no film plugin '" << fname << "'";
                return false;
            }
            PluginContext pctx;
            pctx.params = &m_desc.filmParams;
            pctx.filter = m_filter.get();
            auto film = it->second(pctx);
            m_master = std::dynamic_pointer_cast<FlexImageFilm>(film);
            if (!m_master)
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: film '" << fname
                    << "' is not a FlexImageFilm; multi-node unsupported";
                return false;
            }
            // Match Scene::Commit default group when lights exist but none
            // were declared.
            std::vector<std::string> groups = m_desc.lightGroups;
            if (groups.empty() && !m_desc.lights.empty())
                groups.push_back("default");
            m_master->SetLightGroupCount(static_cast<int>(groups.size()));
            m_master->SetLightGroupNames(groups);
        }
        // Build the surface integrator to report WholeFrame() and PhotonsPerPass().
        {
            auto &siReg = DynamicLoader::registeredSurfaceIntegrators();
            const std::string iname =
                m_desc.surfIntName.empty() ? "path" : m_desc.surfIntName;
            auto it = siReg.find(iname);
            if (it != siReg.end())
            {
                PluginContext pctx;
                pctx.params = &m_desc.surfIntParams;
                m_integrator = it->second(pctx);
            }
        }
        m_prepared = true;
        return true;
    }

    bool NodeSession::SpawnAll()
    {
        if (!Prepare())
            return false;

        const std::string exe = FindWorkerBinary();
        if (exe.empty())
        {
            LOG(LUX_ERROR, LUX_BADHANDLE)
                << "NodeSession: lux2worker binary not found";
            return false;
        }

        // Scene directory the workers chdir into.
        std::string sceneDir;
        const size_t slash = m_sceneFile.find_last_of('/');
        if (slash != std::string::npos)
        {
            sceneDir = m_sceneFile.substr(0, slash);
            if (sceneDir.empty())
                sceneDir = "/";
        }
        const std::string base =
            slash != std::string::npos ? m_sceneFile.substr(slash + 1)
                                       : m_sceneFile;

        // Shared pass counter page for workers.
        m_ctlBytes = sizeof(SharedControl);
        m_ctlFd = ShmCreate(m_ctlBytes);
        if (m_ctlFd < 0)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: ctl shm failed";
            return false;
        }
        m_ctlMap = ShmMap(m_ctlFd, m_ctlBytes);
        if (!m_ctlMap)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: ctl map failed";
            return false;
        }
        std::memset(m_ctlMap, 0, m_ctlBytes);

        // The master film is built by Prepare().
        m_filmBytes = m_master->SnapshotBytes();
        const long page = ::sysconf(_SC_PAGESIZE);
        const size_t ps = page > 0 ? static_cast<size_t>(page) : 4096;
        m_sliceBytes = (m_filmBytes + ps - 1) / ps * ps; // page align
        const size_t totalFilm = m_sliceBytes * m_nodeCount;
        m_filmFd = ShmCreate(totalFilm);
        if (m_filmFd < 0)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: film shm failed";
            return false;
        }
        // Map the whole region once on the coordinator side.
        m_filmMap = ShmMap(m_filmFd, totalFilm);
        if (!m_filmMap)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: film map failed";
            return false;
        }
        m_snap.resize(m_nodeCount);
        for (unsigned int i = 0; i < m_nodeCount; ++i)
            m_snap[i] = static_cast<const std::byte *>(m_filmMap) +
                        size_t(i) * m_sliceBytes;

        // Spawn one worker per node.
        for (unsigned int i = 0; i < m_nodeCount; ++i)
        {
            int sp[2];
            // SOCK_CLOEXEC so a worker doesn't render forever if the host dies.
            if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0)
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: socketpair: " << strerror(errno);
                return false;
            }

            std::vector<std::string> args = {
                "--node", std::to_string(i),
                "--scene-dir", sceneDir,
                base,
            };
            if (m_threadsPerNode > 0)
            {
                args.push_back("--threads");
                args.push_back(std::to_string(m_threadsPerNode));
            }
            if (m_pinMode != 0)
            {
                args.push_back("--pin");
                args.push_back(m_pinMode == 1 ? "cores" : "threads");
            }
            args.push_back("--seed");
            args.push_back(std::to_string(m_seed));
            args.push_back("--film-offset");
            args.push_back(std::to_string(size_t(i) * m_sliceBytes));

            pid_t pid;
            try
            {
                pid = SpawnWorker(exe, args, sp[1], m_ctlFd, m_filmFd);
            }
            catch (const std::exception &e)
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: spawn: " << e.what();
                ::close(sp[0]);
                ::close(sp[1]);
                return false;
            }
            ::close(sp[1]);
            m_workers.push_back({pid, sp[0]});
        }
        return true;
    }

    void NodeSession::Broadcast(Cmd c)
    {
        const uint8_t b = static_cast<uint8_t>(c);
        for (Worker &w : m_workers)
            if (w.sock >= 0)
                SendAll(w.sock, &b, 1);
    }

    // Read every readable worker socket nonblocking into that worker's inbox,
    // classifying each byte into monotonic flags.
    NodeSession::PumpResult NodeSession::PumpAll(int timeoutMs)
    {
        std::vector<pollfd> fds;
        std::vector<Worker *> active;
        fds.reserve(m_workers.size());
        active.reserve(m_workers.size());
        for (Worker &w : m_workers)
        {
            if (w.done || w.sock < 0)
                continue;
            fds.push_back({w.sock, POLLIN, 0});
            active.push_back(&w);
        }
        if (fds.empty())
            return PumpResult::Ok;

        int rc;
        do
        {
            rc = ::poll(fds.data(), nfds_t(fds.size()), timeoutMs);
        } while (rc < 0 && errno == EINTR);
        if (rc < 0)
            return PumpResult::Failed;

        PumpResult result = PumpResult::Ok;
        for (size_t i = 0; i < fds.size(); ++i)
        {
            if (fds[i].revents == 0)
                continue;
            Worker &w = *active[i];
            // Drain all bytes currently available on this socket.
            while (true)
            {
                uint8_t b = 0;
                const ssize_t r = ::recv(w.sock, &b, 1, MSG_DONTWAIT);
                if (r == 1)
                {
                    const Evt e = static_cast<Evt>(b);
                    w.inbox.push_back(e);
                    if (e == Evt::Ready)
                        w.ready = true;
                    else if (e == Evt::RenderDone)
                        w.done = true;
                    else if (e == Evt::Failed)
                    {
                        w.failed = true;
                        w.done = true;
                        result = PumpResult::Failed;
                    }
                }
                else if (r == 0)
                {
                    // EOF: the worker died or closed before RenderDone.
                    w.failed = true;
                    w.done = true;
                    result = PumpResult::Failed;
                    break;
                }
                else
                {
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break; // drained
                    if (errno == EINTR)
                        continue;
                    w.failed = true;
                    w.done = true;
                    result = PumpResult::Failed;
                    break;
                }
            }
        }
        return result;
    }

    bool NodeSession::AllReady() const
    {
        for (const Worker &w : m_workers)
            if (!w.ready)
                return false;
        return true;
    }

    bool NodeSession::AllDone() const
    {
        for (const Worker &w : m_workers)
            if (!w.done)
                return false;
        return true;
    }

    bool NodeSession::AnyFailed() const
    {
        for (const Worker &w : m_workers)
            if (w.failed)
                return true;
        return false;
    }

    bool NodeSession::AllActiveReplied() const
    {
        // A worker that reached RenderDone already exported its final snapshot,
        // so it need not answer the current round.
        for (const Worker &w : m_workers)
        {
            if (w.done)
                continue;
            const bool replied = std::find(w.inbox.begin(), w.inbox.end(),
                                           Evt::SnapshotDone) != w.inbox.end();
            if (!replied)
                return false;
        }
        return true;
    }

    void NodeSession::ClearSnapshotEvents()
    {
        for (Worker &w : m_workers)
        {
            std::deque<Evt> keep;
            for (Evt e : w.inbox)
                if (e != Evt::SnapshotDone)
                    keep.push_back(e);
            w.inbox.swap(keep);
        }
    }

    double NodeSession::ElapsedNow() const
    {
        return std::chrono::duration<double>(Clock::now() - m_startTime).count();
    }

    bool NodeSession::DisplayDue() const
    {
        const int iv = m_master ? m_master->DisplayInterval() : 0;
        return iv > 0 && (ElapsedNow() - m_lastDisplay) >= double(iv);
    }

    bool NodeSession::WriteDue() const
    {
        const int iv = m_master ? m_master->WriteInterval() : 0;
        return iv > 0 && (ElapsedNow() - m_lastWrite) >= double(iv);
    }

    void NodeSession::MarkDisplayed() { m_lastDisplay = ElapsedNow(); }
    void NodeSession::MarkWritten() { m_lastWrite = ElapsedNow(); }

   bool NodeSession::HaltTimeReached() const
    {
        const int ht = m_master ? m_master->HaltTime() : -1;
        return ht > 0 && ElapsedNow() >= double(ht);
    }

    // Milliseconds until the next preview/write/halt deadline.
    int NodeSession::NextTickTimeoutMs() const
    {
        const double now = ElapsedNow();
        double next = 1e18;
        const int div = m_master ? m_master->DisplayInterval() : 0;
        const int wiv = m_master ? m_master->WriteInterval() : 0;
        const int ht = m_master ? m_master->HaltTime() : -1;
        if (div > 0)
            next = std::min(next, m_lastDisplay + double(div) - now);
        if (wiv > 0)
            next = std::min(next, m_lastWrite + double(wiv) - now);
        if (ht > 0)
            next = std::min(next, double(ht) - now);
        if (next >= 1e17)
            return -1; // no timers armed
        if (next <= 0.0)
            return 0;
        return int(next * 1000.0) + 1;
    }

    bool NodeSession::Run()
    {
        if (!SpawnAll())
        {
            Abort();
            return false;
        }
        m_running = true;
        m_startTime = Clock::now();
        m_lastDisplay = 0.0;
        m_lastWrite = 0.0;
        if (m_stats)
        {
            m_stats->Reset();
            m_stats->Start();
        }

        // Every worker parsed its scene and built its BVH.
        while (!AllReady() && !m_aborted)
        {
            if (PumpAll(-1) == PumpResult::Failed)
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: a worker failed to become ready";
                Abort();
                break;
            }
        }

        // Render with periodic preview/write.
       bool snapInFlight = false;
        bool haltSent = false;
        while (!AllDone() && !m_aborted)
        {
            // Global halttime.
            if (!haltSent && HaltTimeReached())
            {
                Halt();
                haltSent = true;
            }
            if (!snapInFlight && (DisplayDue() || WriteDue()))
            {
                ClearSnapshotEvents();
                Broadcast(Cmd::Snapshot);
                snapInFlight = true;
            }
            const int timeoutMs = snapInFlight ? -1 : NextTickTimeoutMs();
            if (PumpAll(timeoutMs) == PumpResult::Failed)
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: a worker failed during render";
                Abort();
                break;
            }
            if (snapInFlight && AllActiveReplied())
            {
                {
                    std::lock_guard<std::mutex> lock(m_filmMutex);
                    m_master->CombineSnapshots(m_snap);
                }
                snapInFlight = false;
                if (DisplayDue())
                {
                    std::lock_guard<std::mutex> lock(m_filmMutex);
                    m_master->UpdateFrameBuffer();
                    if (m_stats)
                        m_stats->UpdateWindow();
                    MarkDisplayed();
                }
                if (WriteDue())
                {
                    std::lock_guard<std::mutex> lock(m_filmMutex);
                    m_master->WriteImage(IMAGE_FILEOUTPUT);
                    MarkWritten();
                }
            }
        }

        // All workers quiescent.
        const bool ok = !m_aborted && !AnyFailed();
        if (ok)
        {
            std::lock_guard<std::mutex> lock(m_filmMutex);
            m_master->CombineSnapshots(m_snap);
            m_master->WriteImage(
                ImageType(IMAGE_FINAL | IMAGE_FILE_ALL | IMAGE_FRAMEBUFFER));
        }
        if (m_stats)
            m_stats->Stop();

        Broadcast(Cmd::Quit);
        ReapAll();
        m_running = false;
        return ok;
    }

    void NodeSession::Pause()
    {
        Broadcast(Cmd::Pause);
    }

    void NodeSession::Resume()
    {
        Broadcast(Cmd::Resume);
    }

    void NodeSession::Abort()
    {
        m_aborted = true;
        Broadcast(Cmd::Abort);
    }

    void NodeSession::Halt()
    {
        Broadcast(Cmd::Halt);
    }

    void NodeSession::Wait()
    {
        // Run() is synchronous; nothing to join.
    }

    void NodeSession::ReapAll()
    {
        for (Worker &w : m_workers)
        {
            if (w.sock >= 0)
            {
                ::close(w.sock);
                w.sock = -1;
            }
            if (w.pid > 0)
            {
                int status = 0;
                ::waitpid(w.pid, &status, 0);
                w.pid = -1;
            }
        }
    }

    void NodeSession::Teardown()
    {
        // Ensure no worker outlives the session even on an early error path.
        if (!m_workers.empty())
        {
            Broadcast(Cmd::Abort);
            ReapAll();
        }
        if (m_filmMap)
        {
            ShmUnmap(m_filmMap, m_sliceBytes * m_nodeCount);
            m_filmMap = nullptr;
        }
        m_snap.clear();
        if (m_ctlMap)
        {
            ShmUnmap(m_ctlMap, m_ctlBytes);
            m_ctlMap = nullptr;
        }
        if (m_ctlFd >= 0)
        {
            ::close(m_ctlFd);
            m_ctlFd = -1;
        }
        if (m_filmFd >= 0)
        {
            ::close(m_filmFd);
            m_filmFd = -1;
        }
    }

    // Rebuild the display buffer from the master film.
    void NodeSession::UpdateFramebuffer()
    {
        if (!m_master)
            return;
        std::lock_guard<std::mutex> lock(m_filmMutex);
        m_master->UpdateFrameBuffer();
    }

    unsigned char *NodeSession::Framebuffer()
    {
        return m_master ? m_master->GetFrameBuffer() : nullptr;
    }

    float *NodeSession::FloatFramebuffer()
    {
        return m_master ? m_master->GetFloatFrameBuffer() : nullptr;
    }

    float *NodeSession::AlphaBuffer()
    {
        return m_master ? m_master->GetAlphaBuffer() : nullptr;
    }

} // namespace lux2
