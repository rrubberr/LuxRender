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

#include "core/geom_xform.h"

#include "core/error.h"
#include "core/math/simd_transpose.h"

#include <cassert>
#include <cstring>

namespace lux2
{
    namespace
    {
        // 3x4 of inv(L2W) followed by transpose(L2W 3x3) into a 32 word record.
        void WriteRecord(std::uint32_t *dst, const Transform &L2W)
        {
            static_assert(GeomXformTable::STRIDE == 32, "record is 32 words");
            const Transform inv = L2W.inverse();
            const auto &m = inv.matrix; // inv(L2W)
            const auto &f = L2W.matrix; // L2W

            float *w = reinterpret_cast<float *>(dst);
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    w[r * 4 + c] = m(r, c);
            // transpose(L2W 3x3).
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    w[12 + r * 3 + c] = f(c, r);
            std::memset(w + 21, 0, (GeomXformTable::STRIDE - 21) * sizeof(float));
        }

        inline const float *RecordFloats(const std::uint32_t *words,
                                         std::size_t record)
        {
            return reinterpret_cast<const float *>(words +
                                                   record * GeomXformTable::STRIDE);
        }
    } // namespace

    void GeomXformTable::Resize(std::size_t meshCount)
    {
        m_records = meshCount + 1;
        m_words.assign(m_records * STRIDE, 0u);
        // LoadRecords dereferences the base as aligned vectors.
        if (reinterpret_cast<std::uintptr_t>(m_words.data()) % 64 != 0)
            LOG(LUX_ERROR, LUX_ILLSTATE)
                << "GeomXformTable: base pointer is not 64-byte aligned";

        // A mesh that never got Set() degrades to local == global.
        const Transform id;
        for (std::size_t r = 0; r < m_records; ++r)
            WriteRecord(m_words.data() + r * STRIDE, id);
    }

    void GeomXformTable::Set(std::size_t meshIndex, const Transform &L2W)
    {
        // A shapes/meshes count mismatch would be an out-of-bounds write.
        if (meshIndex + 1 >= m_records)
        {
            LOG(LUX_ERROR, LUX_ILLSTATE)
                << "GeomXformTable::Set: meshIndex " << meshIndex
                << " out of range for " << m_records << " records";
            return;
        }
        WriteRecord(m_words.data() + (meshIndex + 1) * STRIDE, L2W);
    }

    Point3fP GeomXformTable::ToObject(const UInt32P &slot, const Point3fP &p,
                                      const MaskP &active) const
    {
        // Clamp so even a maskless call cannot read past the last record.
        const UInt32P s = select(slot < UInt32P((std::uint32_t)m_records), slot,
                                 UInt32P(0u));

        alignas(64) std::uint32_t ids[SimdLanes];
        enoki::store(ids, s);
        const unsigned bits = LaneBits(active);
        if (bits == 0)
            return p; // guards ctz(0)

        const std::uint32_t g0 = ids[__builtin_ctz(bits)];

        // Uniform fast path where every active lane shares one record.
        bool uniform = true;
        for (int i = 0; i < SimdLanes; ++i)
        {
            if (((bits >> i) & 1u) != 0u && ids[i] != g0)
            {
                uniform = false;
                break;
            }
        }

        Point3fP out;
        if (uniform)
        {
            const float *w = RecordFloats(Words(), g0);
            out.x() = w[0] * p.x() + w[1] * p.y() + w[2] * p.z() + w[3];
            out.y() = w[4] * p.x() + w[5] * p.y() + w[6] * p.z() + w[7];
            out.z() = w[8] * p.x() + w[9] * p.y() + w[10] * p.z() + w[11];
        }
        else
        {
            SimdVec f[16];
            LoadRecords<16, STRIDE>(f, Words(), ids, bits);
            const FloatP w0(f[0]), w1(f[1]), w2(f[2]), w3(f[3]);
            const FloatP w4(f[4]), w5(f[5]), w6(f[6]), w7(f[7]);
            const FloatP w8(f[8]), w9(f[9]), w10(f[10]), w11(f[11]);
            out.x() = w0 * p.x() + w1 * p.y() + w2 * p.z() + w3;
            out.y() = w4 * p.x() + w5 * p.y() + w6 * p.z() + w7;
            out.z() = w8 * p.x() + w9 * p.y() + w10 * p.z() + w11;
        }
        return select(active, out, p);
    }

} // namespace lux2
