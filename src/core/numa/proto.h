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

#ifndef LUX2_NUMA_PROTO_H
#define LUX2_NUMA_PROTO_H

#include <cstddef>
#include <cstdint>

namespace lux2
{

    // Coordinator -> worker commands and worker -> coordinator events. Sent
    // over the worker's socket (kWorkerSockFd).
    enum class Cmd : uint8_t
    {
        Snapshot = 1, // quiesce, write snapshot into the film fd, reply done
        Pause = 2,
        Resume = 3,
        Abort = 4,
        Quit = 5,
        Halt = 6, // halt reached; stop and export the final snapshot
    };

    enum class Evt : uint8_t
    {
        Ready = 1,        // scene parsed, BVH built, render started
        SnapshotDone = 2, // snapshot buffer written
        RenderDone = 3,   // reached halt; final snapshot written
        Failed = 4,       // unrecoverable error
    };

    // Byte transfer over a connected socket. Return false on EOF/error.
    bool SendAll(int fd, const void *data, std::size_t n);
    bool RecvAll(int fd, void *data, std::size_t n);
    // Receive a frame into a buffer of at most cap bytes; sets *outLen.
    // Returns false on EOF/error/oversize.
    bool RecvFrame(int fd, void *buf, std::size_t cap, std::size_t *outLen);

} // namespace lux2

#endif // LUX2_NUMA_PROTO_H
