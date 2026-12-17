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

#ifndef LUX2_NUMA_SPAWN_H
#define LUX2_NUMA_SPAWN_H

#include <string>
#include <vector>

#include <sys/types.h>

namespace lux2
{

    // Fixed descriptor numbers the worker inherits.
    enum WorkerFds : int
    {
        kWorkerSockFd = 3, // command/event socket
        kWorkerCtlFd = 4,  // shared pass counter page
        kWorkerFilmFd = 5, // shared film snapshot buffer
    };

    // Locate the lux2worker executable.
    std::string FindWorkerBinary();

    // Spawn one worker process. sockFd/ctlFd/filmFd are remapped onto
    // kWorkerSockFd/kWorkerCtlFd/kWorkerFilmFd in the child.
    pid_t SpawnWorker(const std::string &exe,
                      const std::vector<std::string> &args, int sockFd,
                      int ctlFd, int filmFd);

} // namespace lux2

#endif // LUX2_NUMA_SPAWN_H
