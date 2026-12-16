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

#ifndef LUX2_THREADPOOL_H
#define LUX2_THREADPOOL_H

#include <tbb/global_control.h>
#include <tbb/task_arena.h>
#include <tbb/task_scheduler_observer.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace lux2
{

    // How to affinitize render arena threads to hardware.
    enum class ThreadPinMode
    {
        Off,    // No pinning (OS scheduler decides).
        Cores,  // One worker per physical core.
        Threads // One worker per logical CPU.
    };

    // TBB scheduler configuration.
    class RenderThreadPool
    {
    public:
        static RenderThreadPool &Get();

        // Process wide global_control.
        void Init(unsigned int nThreads);

        // Effective worker count.
        unsigned int Count() const { return m_count; }

        // Pinning mode.
        void SetPinMode(ThreadPinMode mode) { m_pinMode = mode; }
        ThreadPinMode GetPinMode() const { return m_pinMode; }

        // Run fn inside a task_arena bounded to Count(). When pinning is
        // enabled, an arena-bound observer affinitizes each worker.
        template <class F>
        void RunInArena(F &&fn)
        {
            tbb::task_arena arena(static_cast<int>(m_count));
            std::unique_ptr<tbb::task_scheduler_observer> observer;
            if (m_pinMode != ThreadPinMode::Off && !m_pinPlan.empty())
                observer = MakePinningObserver(arena);
            arena.execute(std::forward<F>(fn));
        }

    private:
        RenderThreadPool() = default;
        ~RenderThreadPool() = default;
        RenderThreadPool(const RenderThreadPool &) = delete;
        RenderThreadPool &operator=(const RenderThreadPool &) = delete;

        // Build an observer bound to arena that pins each entering worker to
        // m_pinPlan[current_thread_index()]. Defined out-of-line.
        std::unique_ptr<tbb::task_scheduler_observer>
        MakePinningObserver(tbb::task_arena &arena) const;

        std::unique_ptr<tbb::global_control> m_control;
        unsigned int m_count = 0;
        ThreadPinMode m_pinMode = ThreadPinMode::Off;
        // Logical CPU id per arena thread index.
        std::vector<uint32_t> m_pinPlan;
    };

} // namespace lux2

#endif // LUX2_THREADPOOL_H
