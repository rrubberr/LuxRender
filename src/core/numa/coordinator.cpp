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
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace lux2
{

NodeSession::NodeSession(SceneDescription &desc, std::string sceneFile,
                         unsigned int nodeCount, unsigned int threadsPerNode,
                         int pinMode, uint64_t seed)
    : desc_(desc), sceneFile_(std::move(sceneFile)), nodeCount_(nodeCount),
      threadsPerNode_(threadsPerNode), pinMode_(pinMode), seed_(seed)
{
}

NodeSession::~NodeSession() { Teardown(); }

// Build the filter and master film from the scene description.
bool
NodeSession::Prepare()
{
    if (prepared_)
        return true;
    {
        auto &filterReg = DynamicLoader::registeredFilters();
        const std::string fname
            = desc_.filterName.empty() ? "gaussian" : desc_.filterName;
        auto it = filterReg.find(fname);
        if (it == filterReg.end())
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: no filter plugin '" << fname << "'";
                return false;
            }
        PluginContext pctx;
        pctx.params = &desc_.filterParams;
        filter_ = it->second(pctx);
    }
    {
        auto &filmReg = DynamicLoader::registeredFilms();
        const std::string fname
            = desc_.filmName.empty() ? "fleximage" : desc_.filmName;
        auto it = filmReg.find(fname);
        if (it == filmReg.end())
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: no film plugin '" << fname << "'";
                return false;
            }
        PluginContext pctx;
        pctx.params = &desc_.filmParams;
        pctx.filter = filter_.get();
        auto film = it->second(pctx);
        master_ = std::dynamic_pointer_cast<FlexImageFilm>(film);
        if (!master_)
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "NodeSession: film '" << fname
                    << "' is not a FlexImageFilm; multi-node unsupported";
                return false;
            }
        // Match Scene::Commit default group when lights exist but none
        // were declared.
        std::vector<std::string> groups = desc_.lightGroups;
        if (groups.empty() && !desc_.lights.empty())
            groups.push_back("default");
        master_->SetLightGroupCount(static_cast<int>(groups.size()));
        master_->SetLightGroupNames(groups);
        // Only the master resumes; workers contribute incrementally.
        master_->ResumeFromFlmIfNeeded();
        master_->CaptureResumeBase();
    }
    // Build the surface integrator to report WholeFrame() and PhotonsPerPass().
    {
        auto &siReg = DynamicLoader::registeredSurfaceIntegrators();
        const std::string iname
            = desc_.surfIntName.empty() ? "path" : desc_.surfIntName;
        auto it = siReg.find(iname);
        if (it != siReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc_.surfIntParams;
                integrator_ = it->second(pctx);
            }
    }
    // Build the sampler proto to read its batch (SampleCount)
    // for pass counter seeding on resume.
    {
        auto &samplerReg = DynamicLoader::registeredSamplers();
        std::string sname
            = desc_.samplerName.empty() ? "lowdiscrepancy" : desc_.samplerName;
        auto it = samplerReg.find(sname);
        if (it == samplerReg.end())
            {
                sname = "lowdiscrepancy";
                it = samplerReg.find(sname);
            }
        if (it != samplerReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc_.samplerParams;
                samplerProto_ = it->second(pctx);
            }
    }
    // The master film is built here.
    if (master_)
        {
            const int grain
                = samplerProto_ ? int(samplerProto_->SampleCount()) : 0;
            std::vector<std::string> groups = desc_.lightGroups;
            if (groups.empty() && !desc_.lights.empty())
                groups.push_back("default");
            master_->ConfigureHalt(master_->HaltSpp(),
                                   static_cast<int>(groups.size()), grain);
        }
    prepared_ = true;
    return true;
}

bool
NodeSession::SpawnAll()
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
    const size_t slash = sceneFile_.find_last_of('/');
    if (slash != std::string::npos)
        {
            sceneDir = sceneFile_.substr(0, slash);
            if (sceneDir.empty())
                sceneDir = "/";
        }
    const std::string base = slash != std::string::npos
                                 ? sceneFile_.substr(slash + 1)
                                 : sceneFile_;

    // Shared pass counter page for workers.
    ctlBytes_ = sizeof(SharedControl);
    ctlFd_ = ShmCreate(ctlBytes_);
    if (ctlFd_ < 0)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: ctl shm failed";
            return false;
        }
    ctlMap_ = ShmMap(ctlFd_, ctlBytes_);
    if (!ctlMap_)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: ctl map failed";
            return false;
        }
    std::memset(ctlMap_, 0, ctlBytes_);

    // Seed each group's pass counter from THAT group's resumed spp so
    // workers halt per-group at PerGroupHaltSpp().
    {
        const int haltSpp = master_->PerGroupHaltSpp();
        if (haltSpp > 0)
            {
                // The renderer's per-pass batch is the sampler's SampleCount
                // (clamped to >=1).
                const uint32_t batch
                    = samplerProto_ ? std::max(1u, samplerProto_->SampleCount())
                                    : 1u;
                auto *ctl = static_cast<SharedControl *>(ctlMap_);
                for (int g = 0; g < kMaxGroups; ++g)
                    {
                        const double groupBase
                            = master_->GroupSampleCount(g);
                        const uint64_t donePasses = groupBase > 0.0
                                                        ? static_cast<uint64_t>(
                                                              std::ceil(groupBase
                                                                        / double(
                                                                            batch)))
                                                        : 0ull;
                        ctl->pass[g].next.store(donePasses,
                                                std::memory_order_relaxed);
                    }
            }
    }

    // The master film is built by Prepare().
    const size_t filmBytes = master_->SnapshotBytes();
    const long page = ::sysconf(_SC_PAGESIZE);
    const size_t ps = page > 0 ? static_cast<size_t>(page) : 4096;
    sliceBytes_ = (filmBytes + ps - 1) / ps * ps; // page align
    const size_t totalFilm = sliceBytes_ * nodeCount_;
    filmFd_ = ShmCreate(totalFilm);
    if (filmFd_ < 0)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: film shm failed";
            return false;
        }
    // Map the whole region once on the coordinator side.
    filmMap_ = ShmMap(filmFd_, totalFilm);
    if (!filmMap_)
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "NodeSession: film map failed";
            return false;
        }
    snap_.resize(nodeCount_);
    for (unsigned int i = 0; i < nodeCount_; ++i)
        snap_[i] = static_cast<const std::byte *>(filmMap_)
                   + size_t(i) * sliceBytes_;

    // Spawn one worker per node.
    for (unsigned int i = 0; i < nodeCount_; ++i)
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
                "--node", std::to_string(i), "--scene-dir", sceneDir, base,
            };
            if (threadsPerNode_ > 0)
                {
                    args.push_back("--threads");
                    args.push_back(std::to_string(threadsPerNode_));
                }
            if (pinMode_ != 0)
                {
                    args.push_back("--pin");
                    args.push_back(pinMode_ == 1 ? "cores" : "threads");
                }
            args.push_back("--seed");
            args.push_back(std::to_string(seed_));
            args.push_back("--film-offset");
            args.push_back(std::to_string(size_t(i) * sliceBytes_));

            pid_t pid;
            try
                {
                    pid = SpawnWorker(exe, args, sp[1], ctlFd_, filmFd_);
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
            workers_.push_back({ pid, sp[0] });
        }
    return true;
}

void
NodeSession::Broadcast(Cmd c)
{
    const uint8_t b = static_cast<uint8_t>(c);
    for (Worker &w : workers_)
        if (w.sock >= 0)
            SendAll(w.sock, &b, 1);
}

// Read every readable worker socket nonblocking into that worker's inbox,
// classifying each byte into monotonic flags.
NodeSession::PumpResult
NodeSession::PumpAll(int timeoutMs)
{
    std::vector<pollfd> fds;
    std::vector<Worker *> active;
    fds.reserve(workers_.size());
    active.reserve(workers_.size());
    for (Worker &w : workers_)
        {
            if (w.done || w.sock < 0)
                continue;
            fds.push_back({ w.sock, POLLIN, 0 });
            active.push_back(&w);
        }
    if (fds.empty())
        return PumpResult::Ok;

    int rc;
    do
        {
            rc = ::poll(fds.data(), nfds_t(fds.size()), timeoutMs);
        }
    while (rc < 0 && errno == EINTR);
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

bool
NodeSession::AllReady() const
{
    for (const Worker &w : workers_)
        if (!w.ready)
            return false;
    return true;
}

bool
NodeSession::AllDone() const
{
    for (const Worker &w : workers_)
        if (!w.done)
            return false;
    return true;
}

bool
NodeSession::AnyFailed() const
{
    for (const Worker &w : workers_)
        if (w.failed)
            return true;
    return false;
}

bool
NodeSession::AllActiveReplied() const
{
    // A worker that reached RenderDone already exported its final snapshot,
    // so it need not answer the current round.
    for (const Worker &w : workers_)
        {
            if (w.done)
                continue;
            const bool replied
                = std::find(w.inbox.begin(), w.inbox.end(), Evt::SnapshotDone)
                  != w.inbox.end();
            if (!replied)
                return false;
        }
    return true;
}

void
NodeSession::ClearSnapshotEvents()
{
    for (Worker &w : workers_)
        {
            std::deque<Evt> keep;
            for (Evt e : w.inbox)
                if (e != Evt::SnapshotDone)
                    keep.push_back(e);
            w.inbox.swap(keep);
        }
}

double
NodeSession::ElapsedNow() const
{
    return std::chrono::duration<double>(Clock::now() - startTime_).count();
}

bool
NodeSession::DisplayDue() const
{
    const int iv = master_ ? master_->DisplayInterval() : 0;
    return iv > 0 && (ElapsedNow() - lastDisplay_) >= double(iv);
}

bool
NodeSession::WriteDue() const
{
    const int iv = master_ ? master_->WriteInterval() : 0;
    return iv > 0 && (ElapsedNow() - lastWrite_) >= double(iv);
}

void
NodeSession::MarkDisplayed()
{
    lastDisplay_ = ElapsedNow();
}
void
NodeSession::MarkWritten()
{
    lastWrite_ = ElapsedNow();
}

bool
NodeSession::HaltTimeReached() const
{
    const int ht = master_ ? master_->HaltTime() : -1;
    return ht > 0 && ElapsedNow() >= double(ht);
}

// Milliseconds until the next preview/write/halt deadline.
int
NodeSession::NextTickTimeoutMs() const
{
    const double now = ElapsedNow();
    double next = 1e18;
    const int div = master_ ? master_->DisplayInterval() : 0;
    const int wiv = master_ ? master_->WriteInterval() : 0;
    const int ht = master_ ? master_->HaltTime() : -1;
    if (div > 0)
        next = std::min(next, lastDisplay_ + double(div) - now);
    if (wiv > 0)
        next = std::min(next, lastWrite_ + double(wiv) - now);
    if (ht > 0)
        next = std::min(next, double(ht) - now);
    if (next >= 1e17)
        return -1; // no timers armed
    if (next <= 0.0)
        return 0;
    return int(next * 1000.0) + 1;
}

bool
NodeSession::Run()
{
    if (!SpawnAll())
        {
            Abort();
            return false;
        }
    running_ = true;
    startTime_ = Clock::now();
    lastDisplay_ = 0.0;
    lastWrite_ = 0.0;
    if (stats_)
        {
            stats_->Reset();
            stats_->Start();
        }

    // Every worker parsed its scene and built its BVH.
    while (!AllReady() && !aborted_)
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
    while (!AllDone() && !aborted_)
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
                        std::lock_guard<std::mutex> lock(filmMutex_);
                        master_->CombineSnapshots(snap_);
                    }
                    snapInFlight = false;
                    if (DisplayDue())
                        {
                            std::lock_guard<std::mutex> lock(filmMutex_);
                            master_->UpdateFrameBuffer();
                            if (stats_)
                                stats_->UpdateWindow();
                            MarkDisplayed();
                        }
                    if (WriteDue())
                        {
                            std::lock_guard<std::mutex> lock(filmMutex_);
                            master_->WriteImage(IMAGE_FILEOUTPUT);
                            MarkWritten();
                        }
                }
        }

    // All workers quiescent.
    const bool ok = !aborted_ && !AnyFailed();
    if (ok)
        {
            std::lock_guard<std::mutex> lock(filmMutex_);
            master_->CombineSnapshots(snap_);
            master_->WriteImage(
                ImageType(IMAGE_FINAL | IMAGE_FILE_ALL | IMAGE_FRAMEBUFFER));
        }
    if (stats_)
        stats_->Stop();

    Broadcast(Cmd::Quit);
    ReapAll();
    running_ = false;
    return ok;
}

void
NodeSession::Pause()
{
    Broadcast(Cmd::Pause);
}

void
NodeSession::Resume()
{
    Broadcast(Cmd::Resume);
}

void
NodeSession::Abort()
{
    aborted_ = true;
    Broadcast(Cmd::Abort);
}

void
NodeSession::Halt()
{
    Broadcast(Cmd::Halt);
}

void
NodeSession::ReapAll()
{
    for (Worker &w : workers_)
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

void
NodeSession::Teardown()
{
    // Ensure no worker outlives the session even on an early error path.
    if (!workers_.empty())
        {
            Broadcast(Cmd::Abort);
            ReapAll();
        }
    if (filmMap_)
        {
            ShmUnmap(filmMap_, sliceBytes_ * nodeCount_);
            filmMap_ = nullptr;
        }
    snap_.clear();
    if (ctlMap_)
        {
            ShmUnmap(ctlMap_, ctlBytes_);
            ctlMap_ = nullptr;
        }
    if (ctlFd_ >= 0)
        {
            ::close(ctlFd_);
            ctlFd_ = -1;
        }
    if (filmFd_ >= 0)
        {
            ::close(filmFd_);
            filmFd_ = -1;
        }
}

// Rebuild the display buffer from the master film.
void
NodeSession::UpdateFramebuffer()
{
    if (!master_)
        return;
    std::lock_guard<std::mutex> lock(filmMutex_);
    master_->UpdateFrameBuffer();
}

unsigned char *
NodeSession::Framebuffer()
{
    return master_ ? master_->GetFrameBuffer() : nullptr;
}

float *
NodeSession::FloatFramebuffer()
{
    return master_ ? master_->GetFloatFrameBuffer() : nullptr;
}

float *
NodeSession::AlphaBuffer()
{
    return master_ ? master_->GetAlphaBuffer() : nullptr;
}

} // namespace lux2
