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

#ifndef LUX2_CPUUTIL_H
#define LUX2_CPUUTIL_H

#include <sched.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace lux2
{
    namespace cpuutil
    {

        // Logical CPUs the calling process/thread is allowed to run on.
        inline std::vector<uint32_t> GetAllowedCpus()
        {
            cpu_set_t set;
            CPU_ZERO(&set);
            if (sched_getaffinity(0, sizeof(set), &set) != 0)
                return {};
            std::vector<uint32_t> cpus;
            for (int c = 0; c < CPU_SETSIZE; ++c)
                if (CPU_ISSET(c, &set))
                    cpus.push_back(static_cast<uint32_t>(c));
            return cpus;
        }

        // Parse a sysfs list such as "0,8" or "0-3,8" into ids.
        inline std::vector<uint32_t> ParseCpuList(const std::string &s)
        {
            std::vector<uint32_t> out;
            std::stringstream ss(s);
            std::string tok;
            while (std::getline(ss, tok, ','))
            {
                const size_t dash = tok.find('-');
                if (dash == std::string::npos)
                {
                    if (!tok.empty())
                        out.push_back(static_cast<uint32_t>(std::stoul(tok)));
                }
                else
                {
                    const uint32_t lo =
                        static_cast<uint32_t>(std::stoul(tok.substr(0, dash)));
                    const uint32_t hi =
                        static_cast<uint32_t>(std::stoul(tok.substr(dash + 1)));
                    for (uint32_t c = lo; c <= hi; ++c)
                        out.push_back(c);
                }
            }
            return out;
        }

        // Physical core key for a logical CPU is the smallest SMT sibling id.
        inline uint32_t CoreKeyOf(uint32_t cpu)
        {
            const std::string path =
                "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                "/topology/thread_siblings_list";
            std::ifstream f(path);
            if (!f)
                return cpu;
            std::string line;
            std::getline(f, line);
            const std::vector<uint32_t> sibs = ParseCpuList(line);
            if (sibs.empty())
                return cpu;
            return *std::min_element(sibs.begin(), sibs.end());
        }

    } // namespace cpuutil
} // namespace lux2

#endif // LUX2_CPUUTIL_H
