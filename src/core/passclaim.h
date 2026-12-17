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

#ifndef LUX2_PASSCLAIM_H
#define LUX2_PASSCLAIM_H

#include <atomic>
#include <cstdint>

namespace lux2
{

    // One counter per light group so passes are claimed independently.
    constexpr int kMaxGroups = 256;

    // Shared pass ticket counter.
    struct alignas(128) PassCounter
    {
        std::atomic<uint64_t> next{0};
    };

    struct SharedControl
    {
        PassCounter pass[kMaxGroups];
    };

    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "PassCounter must be lock-free for cross-process sharing");

    // Null in a normal single-process render.
    inline SharedControl *g_shared = nullptr;

    // Global sample identity for a pass within a light group.
    inline uint64_t ClaimPass(int group, uint64_t localPass)
    {
        return g_shared
                   ? g_shared->pass[group].next.fetch_add(
                         1, std::memory_order_relaxed)
                   : localPass;
    }

} // namespace lux2

#endif // LUX2_PASSCLAIM_H
