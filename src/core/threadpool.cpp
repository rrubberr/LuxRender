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

#include "core/threadpool.h"
#include "core/error.h"

#include <sched.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace lux2
{

    namespace
    {
        // Logical CPUs the process is currently allowed to run on.
        std::vector<uint32_t> AllowedCpus()
        {
            cpu_set_t set;
            CPU_ZERO(&set);
            if (sched_getaffinity(0, sizeof(set), &set) != 0)
            {
                // Fall back to a single CPU on failure.
                return {0};
            }
            std::vector<uint32_t> cpus;
            for (int c = 0; c < CPU_SETSIZE; ++c)
                if (CPU_ISSET(c, &set))
                    cpus.push_back(static_cast<uint32_t>(c));
            if (cpus.empty())
                cpus.push_back(0);
            return cpus;
        }

        // Parse a sysfs list such as "0,8" or "0-3,8" into ids.
        std::vector<uint32_t> ParseCpuList(const std::string &s)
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

        // Physical core key for a logical CPU.
        uint32_t CoreKey(uint32_t cpu)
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

        // Build the arena-index -> logical-CPU plan and the worker cap.
        // Returns the capped worker count.
        unsigned int BuildPlan(ThreadPinMode mode, unsigned int requested,
                               std::vector<uint32_t> &plan)
        {
            plan.clear();
            const std::vector<uint32_t> allowed = AllowedCpus();

            if (mode == ThreadPinMode::Off)
                return requested;

            // Group allowed logical CPUs by physical core, preserving order.
            std::vector<uint32_t> coreOrder; // core keys, first seen order
            std::unordered_map<uint32_t, std::vector<uint32_t>> coreSibs;
            for (const uint32_t cpu : allowed)
            {
                const uint32_t key = CoreKey(cpu);
                if (!coreSibs.count(key))
                    coreOrder.push_back(key);
                coreSibs[key].push_back(cpu);
            }

            if (mode == ThreadPinMode::Threads)
            {
                // 1:1 onto logical CPUs; cap at the number available.
                const unsigned int avail =
                    static_cast<unsigned int>(allowed.size());
                const unsigned int cap = std::min(requested, avail);
                plan.assign(allowed.begin(), allowed.begin() + cap);
                return cap;
            }

            // ThreadPinMode::Cores -- one worker per physical core.
            const unsigned int nCores =
                static_cast<unsigned int>(coreOrder.size());
            unsigned int cap = requested;
            if (cap > nCores)
            {
                LOG(LUX_INFO, LUX_NOERROR)
                    << "lux2: --pin cores requested " << requested
                    << " worker(s) but only " << nCores
                    << " physical core(s) are available; capping to " << nCores
                    << ". Use --pin threads to also use SMT siblings.";
                cap = nCores;
            }
            for (unsigned int i = 0; i < cap; ++i)
                plan.push_back(coreSibs[coreOrder[i]].front());
            return cap;
        }

        // Pins each arena worker to its planned CPU on entry.
        class PinningObserver : public tbb::task_scheduler_observer
        {
        public:
            PinningObserver(tbb::task_arena &arena,
                            const std::vector<uint32_t> *plan)
                : tbb::task_scheduler_observer(arena), m_plan(plan)
            {
                observe(true);
            }

            void on_scheduler_entry(bool /*is_worker*/) override
            {
                const int idx = tbb::this_task_arena::current_thread_index();
                if (idx < 0 || idx >= static_cast<int>(m_plan->size()))
                    return;
                cpu_set_t set;
                CPU_ZERO(&set);
                CPU_SET((*m_plan)[idx], &set);
                if (sched_setaffinity(0, sizeof(set), &set) != 0)
                {
                    LOG(LUX_WARNING, LUX_NOERROR)
                        << "lux2: failed to pin worker " << idx << " to cpu "
                        << (*m_plan)[idx];
                }
            }

        private:
            const std::vector<uint32_t> *m_plan;
        };
    } // namespace

    RenderThreadPool &RenderThreadPool::Get()
    {
        // Intentionally leaked.
        static RenderThreadPool *instance = new RenderThreadPool();
        return *instance;
    }

    std::unique_ptr<tbb::task_scheduler_observer>
    RenderThreadPool::MakePinningObserver(tbb::task_arena &arena) const
    {
        return std::make_unique<PinningObserver>(arena, &m_pinPlan);
    }

    void RenderThreadPool::Init(unsigned int nThreads)
    {
        // Resolve the requested worker count, with pin-aware defaults.
        if (nThreads == 0)
        {
            if (m_pinMode == ThreadPinMode::Cores)
                nThreads = static_cast<unsigned int>(
                    std::thread::hardware_concurrency()); // refined below
            else
                nThreads = std::thread::hardware_concurrency();
            if (nThreads == 0)
                nThreads = 1;
        }

        // Build the pin plan; this may lower the worker count (cores mode).
        unsigned int cap = nThreads;
        if (m_pinMode != ThreadPinMode::Off)
            cap = BuildPlan(m_pinMode, nThreads, m_pinPlan);
        else
            m_pinPlan.clear();
        if (cap == 0)
            cap = 1;

        if (!m_control)
        {
            // First Init sets the process-wide parallelism cap.
            m_control = std::make_unique<tbb::global_control>(
                tbb::global_control::max_allowed_parallelism,
                static_cast<size_t>(cap));
            m_count = cap;
            LOG(LUX_INFO, LUX_NOERROR)
                << "lux2: TBB scheduler capped at " << cap
                << " worker(s) (shared with Embree).";
        }
        else
        {
            // The parallelism cap is fixed for the process.
            m_count = cap;
        }

        if (m_pinMode != ThreadPinMode::Off && !m_pinPlan.empty())
        {
            std::ostringstream oss;
            for (size_t i = 0; i < m_pinPlan.size(); ++i)
                oss << (i ? "," : "") << m_pinPlan[i];
            LOG(LUX_INFO, LUX_NOERROR)
                << "lux2: pinning " << (m_pinMode == ThreadPinMode::Cores
                                            ? "cores"
                                            : "threads")
                << "; worker->cpu = [" << oss.str() << "]";
        }
    }

} // namespace lux2
