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

#include "core/numa/spawn.h"
#include "core/error.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

extern char **environ;

namespace lux2
{

    std::string FindWorkerBinary()
    {
        // Explicit override wins (for tests, nonstandard installs).
        if (const char *env = std::getenv("LUX2_WORKER_BINARY"))
            if (*env && access(env, X_OK) == 0)
                return env;

        // Resolve the directory of liblux2.so.
        Dl_info info;
        if (dladdr(reinterpret_cast<void *>(&FindWorkerBinary), &info) &&
            info.dli_fname)
        {
            std::string lib(info.dli_fname);
            const std::size_t slash = lib.find_last_of('/');
            if (slash != std::string::npos)
            {
                std::string cand =
                    lib.substr(0, slash + 1) + "lux2worker";
                if (access(cand.c_str(), X_OK) == 0)
                    return cand;
            }
        }

        // No fallback; who knows what this could run!
        return {};
    }

    pid_t SpawnWorker(const std::string &exe,
                      const std::vector<std::string> &args, int sockFd,
                      int ctlFd, int filmFd)
    {
        // Move the source descriptors above the 3..5 range first so the dup2s
        // below cannot clobber each other.
        const int src[3] = {
            fcntl(sockFd, F_DUPFD_CLOEXEC, 10),
            fcntl(ctlFd, F_DUPFD_CLOEXEC, 10),
            fcntl(filmFd, F_DUPFD_CLOEXEC, 10),
        };
        for (int i = 0; i < 3; ++i)
        {
            if (src[i] < 0)
            {
                const int e = errno;
                for (int j = 0; j < i; ++j)
                    close(src[j]);
                throw std::runtime_error(std::string("fcntl F_DUPFD: ") +
                                         std::strerror(e));
            }
        }

        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        for (int i = 0; i < 3; ++i)
            posix_spawn_file_actions_adddup2(&fa, src[i], kWorkerSockFd + i);

        // Signals reach the coordinator only.
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&at, 0);

        std::vector<std::string> argvStr;
        argvStr.reserve(args.size() + 1);
        argvStr.push_back(exe);
        for (const auto &a : args)
            argvStr.push_back(a);
        std::vector<char *> argv;
        argv.reserve(argvStr.size() + 1);
        for (auto &s : argvStr)
            argv.push_back(s.data());
        argv.push_back(nullptr);

        pid_t pid = -1;
        const int rc = posix_spawn(&pid, exe.c_str(), &fa, &at, argv.data(),
                                   environ);

        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&at);
        for (int fd : src)
            close(fd);

        if (rc != 0)
            throw std::runtime_error(std::string("posix_spawn: ") +
                                     std::strerror(rc));
        return pid;
    }

} // namespace lux2
