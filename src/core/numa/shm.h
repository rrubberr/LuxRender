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

#ifndef LUX2_NUMA_SHM_H
#define LUX2_NUMA_SHM_H

#include <cstddef>
#include <cstdint>

namespace lux2
{

    // Create an anonymous shared memory object of the given size.
    int ShmCreate(std::size_t bytes);

    // Map a shared fd read/write; nullptr on failure.
    void *ShmMap(int fd, std::size_t bytes);

    // Map a slice of a shared fd at a page aligned byte offset.
    // The offset must be a multiple of the system page size.
    void *ShmMapAt(int fd, std::size_t bytes, std::size_t offset);

    void ShmUnmap(void *ptr, std::size_t bytes);

} // namespace lux2

#endif // LUX2_NUMA_SHM_H
