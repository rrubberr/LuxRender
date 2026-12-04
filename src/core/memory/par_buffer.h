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

// Large buffer storage.
//   ParBuffer<T>        grow only array, contents not preserved on growth.
//   VirtualReserve      one large mmap(MAP_NORESERVE).

#ifndef LUX2_CORE_MEMORY_PAR_BUFFER_H
#define LUX2_CORE_MEMORY_PAR_BUFFER_H

#include "core/memory/huge_alloc.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

#ifdef __linux__
#include <sys/mman.h>
#endif

namespace lux2
{
    // Address space reservation, committed on first touch.
    // TODO: not necessary once NUMA aware?
    class VirtualReserve
    {
    public:
        VirtualReserve() = default;
        VirtualReserve(const VirtualReserve &) = delete;
        VirtualReserve &operator=(const VirtualReserve &) = delete;
        ~VirtualReserve() { Release(); }

        // Reserve `bytes` (rounded up to 2 MiB). Previous contents are lost.
        void Reserve(std::size_t bytes)
        {
            if (bytes <= m_bytes)
                return;
            Release();
            constexpr std::size_t kHuge = 2u * 1024u * 1024u;
            bytes = (bytes + kHuge - 1) & ~(kHuge - 1);
#ifdef __linux__
            void *p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (p != MAP_FAILED)
            {
                madvise(p, bytes, MADV_HUGEPAGE); // best effort
                m_p = p;
                m_bytes = bytes;
                m_mapped = true;
                return;
            }
#endif
            m_p = HugeAlloc(bytes);
            m_bytes = bytes;
            m_mapped = false;
        }

        void *data() const { return m_p; }
        std::size_t bytes() const { return m_bytes; }

    private:
        void Release()
        {
            if (!m_p)
                return;
#ifdef __linux__
            if (m_mapped)
                munmap(m_p, m_bytes);
            else
#endif
                HugeFree(m_p, m_bytes);
            m_p = nullptr;
            m_bytes = 0;
        }

        void *m_p = nullptr;
        std::size_t m_bytes = 0;
        bool m_mapped = false;
    };

    // Grow only typed array over HugeAlloc. Trivial T only.
    template <class T>
    class ParBuffer
    {
        static_assert(std::is_trivially_copyable_v<T>,
                      "ParBuffer holds raw trivially copyable data");

    public:
        ParBuffer() = default;
        ParBuffer(const ParBuffer &) = delete;
        ParBuffer &operator=(const ParBuffer &) = delete;
        ParBuffer(ParBuffer &&o) noexcept { Swap(o); }
        ParBuffer &operator=(ParBuffer &&o) noexcept
        {
            Swap(o);
            return *this;
        }
        ~ParBuffer() { Free(); }

        // Capacity >= n. Contents are not preserved and not initialised.
        void Reserve(std::size_t n)
        {
            if (n <= m_cap)
                return;
            // 1.5x so a count that varies pass to pass does not reallocate.
            std::size_t cap = m_cap ? m_cap : 1024;
            while (cap < n)
                cap += cap / 2u + 1u;
            Free();
            m_p = static_cast<T *>(HugeAlloc(cap * sizeof(T)));
            m_cap = cap;
        }

        // Exact size, for buffers allocated once.
        void ReserveExact(std::size_t n)
        {
            if (n <= m_cap)
                return;
            Free();
            m_p = static_cast<T *>(HugeAlloc(n * sizeof(T)));
            m_cap = n;
        }

        T *data() { return m_p; }
        const T *data() const { return m_p; }
        std::size_t capacity() const { return m_cap; }
        T &operator[](std::size_t i) { return m_p[i]; }
        const T &operator[](std::size_t i) const { return m_p[i]; }

    private:
        void Free()
        {
            if (m_p)
                HugeFree(m_p, m_cap * sizeof(T));
            m_p = nullptr;
            m_cap = 0;
        }
        void Swap(ParBuffer &o)
        {
            std::swap(m_p, o.m_p);
            std::swap(m_cap, o.m_cap);
        }

        T *m_p = nullptr;
        std::size_t m_cap = 0;
    };

} // namespace lux2

#endif // LUX2_CORE_MEMORY_PAR_BUFFER_H
