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

#include "core/displaytimer.h"

#include "core/film.h"
#include "core/renderstats.h"

#include <chrono>

namespace lux2
{

namespace
{
// Granularity of the timer loop.
constexpr auto kTick = std::chrono::seconds(1);
} // namespace

DisplayTimer::DisplayTimer(Film &film, RenderStatistics *stats)
    : film_(film), stats_(stats)
{
}

DisplayTimer::~DisplayTimer() { Stop(); }

void
DisplayTimer::Start()
{
    if (thread_.joinable())
        return;
    stop_.store(false);
    joined_ = false;
    thread_ = std::thread([this] { Run(); });
}

void
DisplayTimer::Stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_.store(true);
    }
    cv_.notify_all();
    if (thread_.joinable() && !joined_)
        {
            thread_.join();
            joined_ = true;
        }
}

void
DisplayTimer::Run()
{
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();

    // Seconds since the last refresh / write.
    double lastDisplay = 0.0;
    double lastWrite = 0.0;
    double lastFlmWrite = 0.0;

    while (true)
        {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait_for(lock, kTick, [this] { return stop_.load(); });
                if (stop_.load())
                    return;
            }

            const double now
                = std::chrono::duration<double>(Clock::now() - start).count();

            const int displayInterval = film_.DisplayInterval();
            if (displayInterval > 0 && now - lastDisplay >= displayInterval)
                {
                    film_.UpdateFrameBuffer();
                    if (stats_)
                        stats_->UpdateWindow();
                    lastDisplay = now;
                }

            const int writeInterval = film_.WriteInterval();
            if (writeInterval > 0 && now - lastWrite >= writeInterval)
                {
                    film_.WriteImage(IMAGE_FILEOUTPUT);
                    lastWrite = now;
                }

            const int flmInterval = film_.FlmWriteInterval();
            if (flmInterval > 0 && now - lastFlmWrite >= flmInterval)
                {
                    film_.WriteImage(IMAGE_FLMOUTPUT);
                    lastFlmWrite = now;
                }
        }
}

} // namespace lux2
