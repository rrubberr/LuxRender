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
void
WriteRecord(std::uint32_t *dst, const Transform &L2W)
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
    // Forward translation L2W(0..2,3), so the record can lift a prototype
    // point to world (words 21..23). Words 24..31 stay zero.
    const Vector3f t = L2W.translation();
    w[21] = t.x();
    w[22] = t.y();
    w[23] = t.z();
    std::memset(w + 24, 0, (GeomXformTable::STRIDE - 24) * sizeof(float));
}

inline const float *
RecordFloats(const std::uint32_t *words, std::size_t record)
{
    return reinterpret_cast<const float *>(words
                                           + record * GeomXformTable::STRIDE);
}
} // namespace

void
GeomXformTable::Resize(std::size_t meshCount)
{
    records_ = meshCount + 1;
    words_.assign(records_ * STRIDE, 0u);
    // LoadRecords dereferences the base as aligned vectors.
    if (reinterpret_cast<std::uintptr_t>(words_.data()) % 64 != 0)
        LOG(LUX_ERROR, LUX_ILLSTATE)
            << "GeomXformTable: base pointer is not 64-byte aligned";

    // A mesh that never got Set() degrades to local == global.
    const Transform id;
    for (std::size_t r = 0; r < records_; ++r)
        WriteRecord(words_.data() + r * STRIDE, id);
}

void
GeomXformTable::Set(std::size_t meshIndex, const Transform &L2W)
{
    // A shapes/meshes count mismatch would be an out-of-bounds write.
    if (meshIndex + 1 >= records_)
        {
            LOG(LUX_ERROR, LUX_ILLSTATE)
                << "GeomXformTable::Set: meshIndex " << meshIndex
                << " out of range for " << records_ << " records";
            return;
        }
    WriteRecord(words_.data() + (meshIndex + 1) * STRIDE, L2W);
}

Point3fP
GeomXformTable::ToObject(const UInt32P &slot, const Point3fP &p,
                         const MaskP &active) const
{
    // Clamp so even a maskless call cannot read past the last record.
    const UInt32P s
        = select(slot < UInt32P((std::uint32_t)records_), slot, UInt32P(0u));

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

namespace
{
// Per-lane record indices for a lift, clamped.
inline void
ClampSlots(std::uint32_t *ids, const UInt32P &slot, std::size_t records)
{
    alignas(64) std::uint32_t raw[SimdLanes];
    enoki::store(raw, slot);
    for (int i = 0; i < SimdLanes; ++i)
        ids[i] = (raw[i] < records) ? raw[i] : 0u;
}
} // namespace

Point3fP
GeomXformTable::LiftPoint(const UInt32P &slot, const Point3fP &p,
                          const MaskP &active) const
{
    if (none(active))
        return p;
    alignas(64) std::uint32_t ids[SimdLanes];
    ClampSlots(ids, slot, records_);
    const unsigned bits = LaneBits(active);
    SimdVec f[STRIDE];
    LoadRecords<STRIDE>(f, Words(), ids, bits);
    const FloatP x = p.x(), y = p.y(), z = p.z();
    // Forward matrix column-major: col0=w12..14, col1=w15..17,
    // col2=w18..20, translation=w21..23.
    const FloatP ox = fmadd(FloatP(f[12]), x,
                            fmadd(FloatP(f[15]), y,
                                  fmadd(FloatP(f[18]), z, FloatP(f[21]))));
    const FloatP oy = fmadd(FloatP(f[13]), x,
                            fmadd(FloatP(f[16]), y,
                                  fmadd(FloatP(f[19]), z, FloatP(f[22]))));
    const FloatP oz = fmadd(FloatP(f[14]), x,
                            fmadd(FloatP(f[17]), y,
                                  fmadd(FloatP(f[20]), z, FloatP(f[23]))));
    return Point3fP(select(active, ox, x), select(active, oy, y),
                    select(active, oz, z));
}

Normal3fP
GeomXformTable::LiftNormal(const UInt32P &slot, const Normal3fP &n,
                           const MaskP &active) const
{
    if (none(active))
        return n;
    alignas(64) std::uint32_t ids[SimdLanes];
    ClampSlots(ids, slot, records_);
    const unsigned bits = LaneBits(active);
    SimdVec f[STRIDE];
    LoadRecords<STRIDE>(f, Words(), ids, bits);
    const FloatP x = n.x(), y = n.y(), z = n.z();
    // Inverse transpose 3x3 stored row major at w0..w10.
    const FloatP ox = fmadd(FloatP(f[0]), x,
                            fmadd(FloatP(f[1]), y, FloatP(f[2]) * z));
    const FloatP oy = fmadd(FloatP(f[4]), x,
                            fmadd(FloatP(f[5]), y, FloatP(f[6]) * z));
    const FloatP oz = fmadd(FloatP(f[8]), x,
                            fmadd(FloatP(f[9]), y, FloatP(f[10]) * z));
    return Normal3fP(select(active, ox, x), select(active, oy, y),
                     select(active, oz, z));
}

Vector3fP
GeomXformTable::LiftVector(const UInt32P &slot, const Vector3fP &v,
                           const MaskP &active) const
{
    if (none(active))
        return v;
    alignas(64) std::uint32_t ids[SimdLanes];
    ClampSlots(ids, slot, records_);
    const unsigned bits = LaneBits(active);
    SimdVec f[STRIDE];
    LoadRecords<STRIDE>(f, Words(), ids, bits);
    const FloatP x = v.x(), y = v.y(), z = v.z();
    // Forward matrix column major, no translation.
    const FloatP ox = fmadd(FloatP(f[12]), x,
                            fmadd(FloatP(f[15]), y, FloatP(f[18]) * z));
    const FloatP oy = fmadd(FloatP(f[13]), x,
                            fmadd(FloatP(f[16]), y, FloatP(f[19]) * z));
    const FloatP oz = fmadd(FloatP(f[14]), x,
                            fmadd(FloatP(f[17]), y, FloatP(f[20]) * z));
    return Vector3fP(select(active, ox, x), select(active, oy, y),
                     select(active, oz, z));
}

} // namespace lux2
