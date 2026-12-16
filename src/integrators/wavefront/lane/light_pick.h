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

// Light selection for a light subpath origin.

#ifndef LUX2_INTEGRATORS_LANE_LIGHT_PICK_H
#define LUX2_INTEGRATORS_LANE_LIGHT_PICK_H

#include "integrators/wavefront/lane/math.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include "core/bsdf.h"
#include "core/bsdf_call.h"
#include "core/light_call.h"
#include "core/renderinghints.h"

#include <enoki/array.h>

namespace lux2
{
    template <typename Value>
    struct LightOriginPickT
    {
        using LightPtr = PtrArrayT<Value, Light>;
        using UInt32P  = enoki::uint32_array_t<Value>;
        using FloatP   = Value;

        LightPtr light;
        UInt32P idx; // index into TileCtx::lightPtrs
        FloatP pSel; // selection density of that light

        ENOKI_STRUCT(LightOriginPickT, light, idx, pSel)
    };

    using LightOriginPick = LightOriginPickT<FloatP>;

    // slot indexes the task table under StrategyKind::All or is ignored.
    inline LightOriginPick PickLight(const TileCtx &c,
                                     const LightsSamplingStrategy &ls,
                                     uint32_t slot, const FloatP &u,
                                     const MaskP &gate)
    {
        LightOriginPick r;
        if (ls.kind == LightsSamplingStrategy::StrategyKind::All)
        {
            const uint32_t k = ls.task[slot];
            r.light = c.lightPtrs[k];
            r.idx = UInt32P(k);
            r.pSel = FloatP(ls.pSel[k]);
        }
        else
        {
            const LightPick pick = SampleLight(ls, u, gate);
            r.light =
                enoki::gather<LightPtr>(c.lightPtrs.data(), pick.idx, gate);
            r.idx = pick.idx;
            r.pSel = pick.pSel;
        }
        return r;
    }

    // Variant for StrategyKind::All.
    inline LightOriginPick PickLightPerSlot(const TileCtx &c,
                                            const LightsSamplingStrategy &ls,
                                            const UInt32P &slot,
                                            const MaskP &gate)
    {
        LightOriginPick r;
        const UInt32P k = enoki::gather<UInt32P>(ls.task.data(), slot, gate);
        r.light = enoki::gather<LightPtr>(c.lightPtrs.data(), k, gate);
        r.idx = k;
        r.pSel = enoki::gather<FloatP>(ls.pSel.data(), k, gate);
        return r;
    }

    // Single lightpath origin drawn as a probability, for consumers that
    // trace one subpath per sample (e.g. SPPM photons).
    inline LightOriginPick PickLightPathOrigin(const TileCtx &c,
                                               const LightsSamplingStrategy &ls,
                                               const FloatP &u,
                                               const MaskP &gate)
    {
        LightOriginPick r;
        if (ls.kind == LightsSamplingStrategy::StrategyKind::All)
        {
            const uint32_t nT = uint32_t(ls.task.size());
            const UInt32P slot = enoki::min(
                UInt32P(nT - 1u),
                enoki::floor2int<UInt32P>(u * FloatP(float(nT))));
            const UInt32P k =
                enoki::gather<UInt32P>(ls.task.data(), slot, gate);
            r.light = enoki::gather<LightPtr>(c.lightPtrs.data(), k, gate);
            r.idx = k;
            // pSel holds the multiplicity n_k; convert to a probability.
            const FloatP mult = enoki::gather<FloatP>(ls.pSel.data(), k, gate);
            r.pSel = mult / FloatP(float(nT));
        }
        else
        {
            const LightPick pick = SampleLight(ls, u, gate);
            r.light =
                enoki::gather<LightPtr>(c.lightPtrs.data(), pick.idx, gate);
            r.idx = pick.idx;
            r.pSel = pick.pSel;
        }
        return r;
    }

    // Sampled light subpath origin.
    struct LightOriginSample
    {
        DifferentialGeometryP dg;
        Vector3fP nVec;     // dg.n as a vector, for SampleF
        Vector3fP wi;       // sampled emission direction
        FloatP pdfArea;     // positional density (Dirac 1 for delta lights)
        FloatP pdfDir;      // directional density
        SWCSpectrumP Le;    // emitted radiance
        SWCSpectrumP f;     // emission BSDF's sampled spectrum (delta profile)
        MaskP delta;        // point/spot (positional delta)
        MaskP ok;           // origin valid and direction sampled
    };

    inline LightOriginSample SampleLightOrigin(const TileCtx &c,
                                               const LightPtr &light,
                                               const UInt32P &lightIdx,
                                               const SpectrumWavelengthsP &sw,
                                               const Point2fP &uPos,
                                               const FloatP &uComp,
                                               const Point2fP &uDir,
                                               const MaskP &gate)
    {
        LightOriginSample r;
        BSDFPtr ebsdf(nullptr);
        FloatP pdfArea(0.f);
        SWCSpectrumP Le(0.f);
        const MaskP okO =
            light->Sample_Le(sw, uPos.x(), uPos.y(), uComp, &ebsdf, &r.dg,
                             &pdfArea, &Le, gate);

        r.nVec = Vector3fP(r.dg.n.x(), r.dg.n.y(), r.dg.n.z());
        BSDFSampleP s0;
        s0.wi = Vector3fP(0.f);
        s0.pdf = FloatP(0.f); // never read uninitialised
        ebsdf->SampleF(sw, r.nVec, r.dg, uDir.x(), uDir.y(), FloatP(0.f), &s0,
                       TransportMode::Importance, uint32_t(BSDFType::All),
                       okO && (pdfArea > FloatP(0.f)));

       r.wi = s0.wi;
        r.pdfArea = pdfArea;
        r.pdfDir = s0.pdf;
        r.Le = Le;
        r.f = s0.f;
        r.delta = IsDeltaLight(c, lightIdx, gate);
        r.ok = okO && (r.pdfDir > FloatP(0.f)) && (pdfArea > FloatP(0.f));
        return r;
    }

} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::LightOriginPickT, light, idx, pSel)

#endif // LUX2_INTEGRATORS_LANE_LIGHT_PICK_H
