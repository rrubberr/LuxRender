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

#include "core/numa/shm.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>

namespace lux2
{

    int ShmCreate(std::size_t bytes)
    {
        const int fd =
            ::memfd_create("lux2shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0)
            return -1;
        if (::ftruncate(fd, bytes) != 0)
        {
            const int e = errno;
            ::close(fd);
            errno = e;
            return -1;
        }
        return fd;
    }

    void *ShmMap(int fd, std::size_t bytes)
    {
        void *p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED,
                         fd, 0);
        if (p == MAP_FAILED)
            return nullptr;
        return p;
    }

    void *ShmMapAt(int fd, std::size_t bytes, std::size_t offset)
    {
        void *p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED,
                         fd, static_cast<off_t>(offset));
        if (p == MAP_FAILED)
            return nullptr;
        return p;
    }

    void ShmUnmap(void *ptr, std::size_t bytes)
    {
        if (ptr)
            ::munmap(ptr, bytes);
    }

} // namespace lux2
