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

#include "core/numa/bind.h"
#include "core/error.h"

#ifdef LUX2_HAVE_NUMA

#include <numa.h>
#include <sched.h>

namespace lux2
{

    bool NumaAvailable()
    {
        return numa_available() >= 0;
    }

    int NumaNodeCount()
    {
        if (numa_available() < 0)
            return 0;
        return numa_max_node() + 1;
    }

    void BindToNode(int node)
    {
        if (numa_available() < 0)
            throw std::runtime_error("NUMA is not available");

        cpu_set_t allowed, target;
        CPU_ZERO(&allowed);
        CPU_ZERO(&target);
        if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0)
            throw std::runtime_error("sched_getaffinity failed");

        // Intersect the node's CPUs with the inherited mask so that an
        // external taskset/cgroup restriction is respected.
        bitmask *cpus = numa_allocate_cpumask();
        if (numa_node_to_cpus(node, cpus) != 0)
        {
            numa_free_cpumask(cpus);
            throw std::runtime_error("numa_node_to_cpus failed for node " +
                                     std::to_string(node));
        }
        for (int c = 0; c < CPU_SETSIZE; ++c)
            if (CPU_ISSET(c, &allowed) && numa_bitmask_isbitset(cpus, c))
                CPU_SET(c, &target);
        numa_free_cpumask(cpus);

        if (CPU_COUNT(&target) == 0)
            throw std::runtime_error("no allowed CPUs on node " +
                                     std::to_string(node));
        if (sched_setaffinity(0, sizeof(target), &target) != 0)
            throw std::runtime_error("sched_setaffinity failed");

        // Allocations that cannot be satisfied locally fail.
        bitmask *mem = numa_allocate_nodemask();
        numa_bitmask_setbit(mem, node);
        numa_set_bind_policy(1);
        numa_set_membind(mem);
        numa_free_nodemask(mem);

        LOG(LUX_INFO, LUX_NOERROR)
            << "lux2: bound to NUMA node " << node << " ("
            << CPU_COUNT(&target) << " cpus)";
    }

} // namespace lux2

#else // !LUX2_HAVE_NUMA

namespace lux2
{

    bool NumaAvailable() { return false; }
    int NumaNodeCount() { return 0; }

    void BindToNode(int node)
    {
        throw std::runtime_error(
            "lux2 built without NUMA support; cannot bind to node " +
            std::to_string(node));
    }

} // namespace lux2

#endif // LUX2_HAVE_NUMA
