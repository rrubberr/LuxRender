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

// lux2worker occupies a single NUMA render node.

#include "core/api.h"
#include "core/context2.h"
#include "core/cpuutil.h"
#include "core/film.h"
#include "film/fleximage.h"
#include "core/numa/bind.h"
#include "core/numa/proto.h"
#include "core/numa/shm.h"
#include "core/numa/spawn.h"
#include "core/passclaim.h"
#include "core/sampler.h"
#include "core/scene.h"

#include <sched.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace lux2;

struct WorkerArgs
{
    int node = -1;
    unsigned int threads = 0;
    int pinMode = 0;
    std::string sceneDir;
    std::string sceneFile;
    uint64_t seed = 0;
    bool hasSeed = false;
    size_t filmOffset = 0;
};

bool
ParseArgs(int argc, char *argv[], WorkerArgs &a)
{
    for (int i = 1; i < argc; ++i)
        {
            const std::string s(argv[i]);
            if (s == "--node" && i + 1 < argc)
                a.node = std::atoi(argv[++i]);
            else if ((s == "--threads" || s == "-t") && i + 1 < argc)
                a.threads = static_cast<unsigned int>(std::atoi(argv[++i]));
            else if (s == "--pin" && i + 1 < argc)
                {
                    const std::string v(argv[++i]);
                    a.pinMode = (v == "cores") ? 1 : (v == "threads") ? 2 : 0;
                }
            else if (s == "--seed" && i + 1 < argc)
                {
                    a.seed = std::strtoull(argv[++i], nullptr, 10);
                    a.hasSeed = true;
                }
            else if (s == "--scene-dir" && i + 1 < argc)
                a.sceneDir = argv[++i];
            else if (s == "--film-offset" && i + 1 < argc)
                a.filmOffset = static_cast<size_t>(
                    std::strtoull(argv[++i], nullptr, 10));
            else if (!s.empty() && s[0] != '-')
                a.sceneFile = s;
            else
                return false;
        }
    // A scene is optional.
    return a.node >= 0;
}

void
PrintUsage()
{
    std::fprintf(stderr, "usage: lux2worker --node <n> [--scene-dir <dir> "
                         "<scene.lxs>] [--threads <t>] [--pin cores|threads] "
                         "[--seed <n>]\n");
}

bool
SendEvt(int fd, Evt e)
{
    const uint8_t b = static_cast<uint8_t>(e);
    return SendAll(fd, &b, 1);
}

// Report CPU affinity as a length-prefixed array of CPU ids.
bool
SendAffinity(int fd)
{
    const std::vector<uint32_t> cpus = cpuutil::GetAllowedCpus();
    if (cpus.empty())
        return false;
    const uint32_t len = static_cast<uint32_t>(cpus.size() * sizeof(uint32_t));
    return SendAll(fd, &len, sizeof(len))
           && SendAll(fd, cpus.data(), cpus.size() * sizeof(uint32_t));
}

} // namespace

int
main(int argc, char *argv[])
{
    WorkerArgs a;
    if (!ParseArgs(argc, argv, a))
        {
            PrintUsage();
            return EXIT_FAILURE;
        }

    const int sock = kWorkerSockFd;

    // Bind to the assigned NUMA node before any threads exist.
    try
        {
            BindToNode(a.node);
        }
    catch (const std::exception &e)
        {
            std::fprintf(stderr, "lux2worker: bind failed: %s\n", e.what());
            return EXIT_FAILURE;
        }

    // Probe mode. Report affinity and exit.
    if (a.sceneFile.empty())
        {
            const bool ok = SendAffinity(sock);
            return ok ? EXIT_SUCCESS : EXIT_FAILURE;
        }

    // Map the shared pass counter control page.
    SharedControl *ctl = static_cast<SharedControl *>(
        ShmMap(kWorkerCtlFd, sizeof(SharedControl)));
    if (ctl)
        g_shared = ctl;

    // chdir to the scene directory so relative asset paths resolve.
    if (!a.sceneDir.empty() && chdir(a.sceneDir.c_str()) != 0)
        {
            std::fprintf(stderr, "lux2worker: chdir(%s) failed\n",
                         a.sceneDir.c_str());
            return EXIT_FAILURE;
        }

    // Configure the scheduler and parse.
    luxSetThreadPinMode(a.pinMode);
    if (a.threads > 0)
        luxSetThreadCount(a.threads);
    luxInit();
    // Only the master holds the resumed base.
    Context2::GetActive()->SetSuppressFilmResume(true);
    luxStartRenderingAfterParse(false);

    if (!luxParse(a.sceneFile.c_str()) || luxStatistics("sceneIsReady") == 0.0)
        {
            std::fprintf(stderr, "lux2worker: parse failed\n");
            SendEvt(sock, Evt::Failed);
            return EXIT_FAILURE;
        }

    Context2 *ctx = Context2::GetActive();
    Scene *scene = ctx ? ctx->GetScene() : nullptr;
    if (!scene || !scene->IsCommitted())
        {
            SendEvt(sock, Evt::Failed);
            return EXIT_FAILURE;
        }

    // A fixed seed makes --nodes N match --nodes 1.
    if (a.hasSeed)
        scene->GetSampler().SetBaseSeed(a.seed);

    Film &film = scene->GetFilm();
    FlexImageFilm *fif = dynamic_cast<FlexImageFilm *>(&film);

    // Map worker's snapshot buffer in the shared film fd.
    std::byte *snap = nullptr;
    size_t snapBytes = 0;
    if (fif)
        {
            snapBytes = fif->SnapshotBytes();
            snap = static_cast<std::byte *>(
                ShmMapAt(kWorkerFilmFd, snapBytes, a.filmOffset));
        }

    // Drive the render to halt or abort.
    ctx->StartWorkerRender();

    // Report ready only once the render thread is live.
    SendEvt(sock, Evt::Ready);

    // Commands arrive on a control thread that ONLY sets atomics.
    std::atomic<bool> quitRequested{ false };
    std::atomic<bool> abortRequested{ false };
    std::atomic<bool> haltRequested{ false };
    std::atomic<bool> snapRequested{ false };
    std::atomic<bool> userPaused{ false };

    std::thread control(
        [&]
            {
                uint8_t b = 0;
                while (RecvAll(sock, &b, 1))
                    {
                        switch (static_cast<Cmd>(b))
                            {
                            case Cmd::Snapshot:
                                snapRequested.store(true);
                                break;
                            case Cmd::Pause:
                                userPaused.store(true);
                                break;
                            case Cmd::Resume:
                                userPaused.store(false);
                                break;
                            case Cmd::Halt:
                                // Global halt reached, stop cleanly, keep the
                                // result.
                                haltRequested.store(true);
                                quitRequested.store(true);
                                return;
                            default:
                                // Quit is a clean shutdown. Abort is a failure.
                                abortRequested.store(static_cast<Cmd>(b)
                                                     == Cmd::Abort);
                                quitRequested.store(true);
                                return;
                            }
                    }
                // The coordinator died! Stop rendering!
                abortRequested.store(true);
                quitRequested.store(true);
            });

    // Main loop is the only place the renderer's run state is changed.
    bool renderPaused = false;
    while (!quitRequested.load() && ctx->IsRendering())
        {
            if (snapRequested.exchange(false))
                {
                    if (!renderPaused)
                        {
                            luxPause();
                            renderPaused = true;
                        }
                    if (fif && snap)
                        fif->ExportSnapshot(snap);
                    SendEvt(sock, Evt::SnapshotDone);
                    if (!userPaused.load() && renderPaused)
                        {
                            luxStart();
                            renderPaused = false;
                        }
                }
            else if (userPaused.load() && !renderPaused)
                {
                    luxPause();
                    renderPaused = true;
                }
            else if (!userPaused.load() && renderPaused)
                {
                    luxStart();
                    renderPaused = false;
                }
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    // Single owner stops the renderer.
    if (quitRequested.load() && !haltRequested.load())
        luxAbort();

    // Final snapshot into the shared buffer, then report done.
    if (fif && snap)
        {
            fif->ExportSnapshot(snap);
            SendEvt(sock, Evt::RenderDone);
        }

    if (control.joinable())
        control.join();

    if (snap)
        ShmUnmap(snap, snapBytes);
    if (ctl)
        {
            ShmUnmap(ctl, sizeof(SharedControl));
            g_shared = nullptr;
        }
    luxExit();
    luxCleanup();
    return abortRequested.load() ? EXIT_FAILURE : EXIT_SUCCESS;
}
