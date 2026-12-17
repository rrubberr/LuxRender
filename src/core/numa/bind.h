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

#ifndef LUX2_NUMA_BIND_H
#define LUX2_NUMA_BIND_H

#include <stdexcept>
#include <string>

namespace lux2
{

    // True when the process was built with NUMA support.
    bool NumaAvailable();

    // Number of NUMA nodes visible to this process, else 0 when unsupported.
    int NumaNodeCount();

    // Pin the calling process to a single NUMA node, restrict CPU affinity to
    // the node's CPUs, and bind future allocations to that node's memory.
    void BindToNode(int node);

} // namespace lux2

#endif // LUX2_NUMA_BIND_H
