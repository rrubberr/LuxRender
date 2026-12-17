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

#include "core/numa/proto.h"

#include <sys/socket.h>
#include <unistd.h>

namespace lux2
{

    bool SendAll(int fd, const void *data, std::size_t n)
    {
        const char *p = static_cast<const char *>(data);
        while (n > 0)
        {
            // MSG_NOSIGNAL a dead peer must not raise SIGPIPE and kill the
            // host process (which may be Qt or Blender).
            const ssize_t w = ::send(fd, p, n, MSG_NOSIGNAL);
            if (w <= 0)
                return false;
            p += w;
            n -= std::size_t(w);
        }
        return true;
    }

    bool RecvAll(int fd, void *data, std::size_t n)
    {
        char *p = static_cast<char *>(data);
        while (n > 0)
        {
            const ssize_t r = ::recv(fd, p, n, 0);
            if (r <= 0)
                return false;
            p += r;
            n -= std::size_t(r);
        }
        return true;
    }

    bool RecvFrame(int fd, void *buf, std::size_t cap, std::size_t *outLen)
    {
        uint32_t len = 0;
        if (!RecvAll(fd, &len, sizeof(len)))
            return false;
        if (std::size_t(len) > cap)
            return false;
        if (len > 0 && !RecvAll(fd, buf, len))
            return false;
        if (outLen)
            *outLen = len;
        return true;
    }

} // namespace lux2
