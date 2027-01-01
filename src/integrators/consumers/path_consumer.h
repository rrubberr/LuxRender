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

// Path as a consumer of the shared walker.

#ifndef LUX2_INTEGRATORS_CONSUMERS_PATH_CONSUMER_H
#define LUX2_INTEGRATORS_CONSUMERS_PATH_CONSUMER_H

#include "integrators/core/vertex.h"
#include "integrators/wavefront/lane/advance.h"
#include "integrators/wavefront/lane/direct.h"
#include "integrators/wavefront/lane/equiangular.h"
#include "integrators/wavefront/lane/geom.h"
#include "integrators/wavefront/lane/jobs.h"
#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/lane_core.h"
#include "integrators/wavefront/lane/math.h"
#include "integrators/wavefront/lane/sampler_source.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include "core/light.h"
#include "core/math/math.h"
#include "core/phase.h"
#include "core/sampler.h"

#include <enoki/array.h>
#ifdef LUX2_COLLAPSE_DEBUG
#include <iostream>
#endif

namespace lux2
{
// Estimator switches.
struct PathConfig
{
    bool FULL_MIS = false, NEE = false, includeEnv = false;
    bool rrEfficiency = false;
    // Equiangular sampling of medium scatter distance.
    bool equiangular = false;
    int maxDepth = 8;
    FloatP rrProb = FloatP(0.95f);
};

// Persistent path state per SIMD lane.
struct PathLanes
{
    LaneCore core;
    SWCSpectrumP L;
    FloatP alpha, prevPdf;
    Point3fP prevP;
    Normal3fP prevN;
    Int32P depth;               // semantic bounce count
    Int32P bounce;              // RNG stream counter
    MaskP specularBounce;
    MaskP prevRecvHasN;
    MaskP areaCovered;          // last vertex was handled by equiangular
    FloatP x, y, camWeight;     // film position and weight for retire
    FloatP zDepth;              // camera-to-first-hit distance, INF_F if none

    static PathLanes
    Fresh(const PixelPlan &plan)
    {
        const RayP &cam = plan.primary;
        PathLanes s;
        s.core.o = cam.o;
        s.core.d = cam.d;
        s.core.mint = cam.mint;
        s.core.maxt = cam.maxt;
        s.core.time = cam.time;
        s.core.medium = UInt32P(LUX2_MEDIUM_CLEAR);
        s.core.sw = plan.sw;
        s.core.beta = SWCSpectrumP(1.f);
        s.core.seed = plan.seed;
        s.core.sampleIdx = plan.sampleIdx;
        s.core.alive = plan.fill;
        s.core.cone = RayCone{ plan.coneWidth, plan.coneSpread };

        s.L = SWCSpectrumP(0.f);
        s.alpha = FloatP(0.f);
        s.prevPdf = FloatP(0.f);
        // A primary ray has the camera as its previous vertex.
        s.prevP = cam.o;
        s.prevN = Normal3fP(0.f, 0.f, 0.f);
        s.depth = Int32P(0);
        s.bounce = Int32P(0);
        // First bounce is treated as specular for MIS weighting.
        s.specularBounce = MaskP(true);
        s.prevRecvHasN = MaskP(true);
        s.areaCovered = MaskP(false);
        s.x = plan.x;
        s.y = plan.y;
        s.camWeight = plan.camWeight;
        s.zDepth = FloatP(INF_F);
        return s;
    }
};

LUX2_BLEND(PathLanes, core, L, alpha, prevPdf, prevP, prevN, depth, bounce,
           specularBounce, prevRecvHasN, areaCovered, x, y, camWeight, zDepth)

class PathConsumer
{
  public:
    using Lanes = PathLanes;

    PathConsumer(const TileCtx &c, const PathConfig &cfg) : ctx_(c), cfg_(cfg)
    {
    }

    // Advance's accessors.
    Int32P
    Bounce(const LaneCore &core) const
    {
        return mL.bounce;
    }
    Int32P
    DepthBase(const LaneCore &core) const
    {
        return mL.depth;
    }

    // Equiangular medium NEE is active when enabled and media are present.
    bool
    UseEquiangular() const
    {
        return cfg_.equiangular && cfg_.NEE && ctx_.hasMedia;
    }

    // Equiangular direct light at a medium segment.
    void
    OnMediumSegment(const LaneCore &core, const Point3fP &o, const Vector3fP &d,
                    const FloatP &tMin, const FloatP &tEnd,
                    const UInt32P &medID, const MediumPtr &med,
                    const Int32P &bounce, const Int32P &depth,
                    const MaskP &inMed)
    {
        if (!UseEquiangular())
            return;
        // A probe segment collects only direct emission.
        const MaskP gate
            = inMed && !probe_ && (mL.depth < Int32P(cfg_.maxDepth));
        if (!any(gate))
            return;
        mL.L = mL.L
               + EquiangularDirect(ctx_, core, o, d, tMin, tEnd, medID, med,
                                   bounce, depth, gate);
    }

    // An emissive Null crossing.
    void
    OnPassThrough(LaneCore &core, const HitP &h, const MaskP &m)
    {
        if (!any(m))
            return;
#ifdef LUX2_COLLAPSE_DEBUG
        {
            uint32_t lid[PACKET_WIDTH];
            uint32_t mm[PACKET_WIDTH];
            enoki::store_unaligned(lid, h.lightID);
            // A raw KMask store writes only 2 bytes on AVX-512.
            enoki::store_unaligned(mm,
                                   enoki::select(m, UInt32P(1u), UInt32P(0u)));
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                if (mm[i])
                    std::cerr << "[passthru] lightID=" << lid[i]
                              << " nLights=" << ctx_.nLights << "\n";
        }
#endif
        const SpectrumWavelengthsP sw = core.sw;
        const Vector3fP wo = -core.d;
        const DifferentialGeometryP dg = MakeDG(h, core.d, m);
        MaskP emCount = m && neq(h.lightID, UInt32P(LUX_NO_LIGHT));
        // A phase sampled continuation whose previous medium vertex was
        // already integrated by equiangular must not recount that emitter!
        emCount = emCount && !mL.areaCovered;
        emCount = InActiveAreaGroup(ctx_, h.lightID, emCount);
        if (!any(emCount))
            return;
        const LightPtr al
            = enoki::gather<LightPtr>(ctx_.areaPtrs.data(), h.lightID, emCount);
        const SWCSpectrumP LeRaw = al->Le(dg, sw, wo, emCount);
        mL.L = select(emCount, mL.L + core.beta * LeRaw, mL.L);
    }

    // Emission at a real vertex and the environment escape.
    void
    OnEvent(LaneCore &core, const Event &ev)
    {
        mediumEvent_ = ev.scatter;
        SWCSpectrumP &L = mL.L;
        SWCSpectrumP &throughput = core.beta;
        FloatP &alpha = mL.alpha;
        const Int32P &depth = mL.depth;
        MaskP &alive = core.alive;
        const SpectrumWavelengthsP &sw = core.sw;
        const Vector3fP rayD = core.d;

        // Medium flight radiance.
        L = L + select(probe_, SWCSpectrumP(0.f), ev.flightEmission);

        const MaskP hitMask = ev.surface;
        const HitP &hit = ev.hit;
        const DifferentialGeometryP &dg = ev.dg;
        const Vector3fP wo = -rayD;

        // Environment / infinite light on escape.
        const MaskP miss = alive && ev.escape;
        if (any(miss))
            {
                const MaskP envOn = MaskP(cfg_.includeEnv);
                const MaskP deepper = depth > Int32P(0);
                MaskP envCount;
                if (cfg_.FULL_MIS)
                    envCount = miss && (envOn || deepper);
                else
                    envCount
                        = miss
                          && (MaskP(!cfg_.NEE)
                              || ((envOn || deepper) && mL.specularBounce));
                if (ctx_.nLights > 0 && any(envCount))
                    {
                        RayP ray = MakeRay(core);
                        for (int k = 0; k < ctx_.nLights; ++k)
                            {
                                const Light *light = ctx_.lightPtrs[k];
                                if (!light->IsInfinite())
                                    continue;
                                const MaskP la = envCount;
                                if (none(la))
                                    continue;
                                FloatP envW(1.f);
                                if (cfg_.FULL_MIS && cfg_.NEE)
                                    {
                                        // Direction-aware density: Pdf_L cannot
                                        // see the escape direction (no light
                                        // position), so env lights expose it
                                        // via Pdf_Escape.
                                        const FloatP pdfLdir
                                            = light->Pdf_Escape(
                                                  mL.prevP, mL.prevN, core.d,
                                                  mL.prevRecvHasN, la)
                                              * FloatP(ctx_.lsD->pSel[k]);
                                        envW = select(
                                            mL.specularBounce
                                                || eq(depth, Int32P(0)),
                                            FloatP(1.f),
                                            misWeight(mL.prevPdf, pdfLdir));
                                    }
                                L = select(
                                    la,
                                    L + envW * throughput * light->Le(ray, la),
                                    L);
                            }
                    }
                alpha
                    = select(miss && eq(depth, Int32P(0)), FloatP(0.f), alpha);
                alive &= !miss;
            }

        // Emission on a real surface hit.
        if (any(hitMask))
            {
                // First surface hit sets coverage. Transparency is geometric.
                const MaskP first = hitMask && eq(depth, Int32P(0));
                alpha = select(first, FloatP(1.f), alpha);
                mL.zDepth = select(first, hit.t, mL.zDepth);
                MaskP emCount
                    = hitMask && neq(hit.lightID, UInt32P(LUX_NO_LIGHT));
                if (!cfg_.FULL_MIS && cfg_.NEE)
                    emCount = emCount && mL.specularBounce;
                // Skip an emitter already integrated at the previous medium
                // vertex by equiangular sampling.
                emCount = emCount && !mL.areaCovered;
                emCount = InActiveAreaGroup(ctx_, hit.lightID, emCount);
                if (any(emCount))
                    {
                        const MaskP la = emCount;
                        const LightPtr al = enoki::gather<LightPtr>(
                            ctx_.areaPtrs.data(), hit.lightID, la);
                        FloatP emW(1.f);
                        if (cfg_.FULL_MIS && cfg_.NEE)
                            {
                                const FloatP pSel = enoki::gather<FloatP>(
                                    ctx_.lsD->areaPSel.data(), hit.lightID, la);
                                const FloatP pdfLEmitter
                                    = al->Pdf_L(mL.prevP, mL.prevN, dg.p, dg.n,
                                                mL.prevRecvHasN, la)
                                      * pSel;
                                emW = select(
                                    mL.specularBounce, FloatP(1.f),
                                    misWeight(mL.prevPdf, pdfLEmitter));
                            }
                        const SWCSpectrumP LeRaw = al->Le(dg, sw, wo, la);
                        L = select(la, L + emW * throughput * LeRaw, L);
                    }
            }

        // A lane that neither hit a surface nor scattered in the medium
        // produced no vertex.
        alive &= ev.surface || ev.scatter;
    }

    // NEE at a real vertex then sample the continuation direction.
    void
    OnVertex(const SamplerSource &src, LaneCore &core, const Event &ev)
    {
        SWCSpectrumP &L = mL.L;
        SWCSpectrumP &throughput = core.beta;
        MaskP &alive = core.alive;
        Int32P &depth = mL.depth;
        const Int32P &bounce = mL.bounce;
        const SpectrumWavelengthsP &sw = core.sw;

        const MaskP mediumEvent = mediumEvent_;
        const MaskP hitMask = ev.surface;
        const HitP &hit = ev.hit;
        const Vector3fP wo = -core.d;

        const MaskP valid = hitMask | mediumEvent;
        if (!any(valid))
            return;

        const VertexP vtx = MakeVertex(ev, valid, wo);

        // Depth limit.
        alive &= !(valid && depth >= Int32P(cfg_.maxDepth));
        const MaskP vtxAlive = valid && alive;

        // NEE.
        if (cfg_.NEE && ctx_.nLights > 0 && any(vtxAlive))
            {
                const uint32_t nT = ctx_.lsD->TaskCount();
                const DimsT dims = Dims();
                ForEachNeeLight(
                    ctx_, src, vtxAlive,
                    [&](uint32_t s) { return NeeAllDim(bounce, nT, s); },
                    NeeOneDims{ dims.sel, dims.pos, dims.comp },
                    [&](const auto &light, const UInt32P &lightIdx,
                        const UInt32P &shadowKey, const FloatP &infF,
                        const FloatP &pSel, const Point2fP &u2,
                        const FloatP &uc, const MaskP &la)
                        {
                            // Equiangular already covers finite area lights
                            // at a medium vertex; skip their surface NEE.
                            const MaskP lb
                                = la && !(MaskP(UseEquiangular())
                                          && mediumEvent
                                          && EquiHandles(ctx_, lightIdx, infF,
                                                         la));
                            const LiSample li
                                = SampleLi(sw, light, infF, vtx.p, vtx.dg.n,
                                           RecvHasNormal(hitMask, ev.bsdf),
                                           pSel, u2, uc, lb);
                            const ShadowRng rng{ core.seed, core.sampleIdx,
                                                 bounce,    depth,
                                                 shadowKey, SHADOW_SALT };
                            const DirectEval de = ShadeDirect(
                                ctx_.shadow, vtx, sw, li, rng,
                                [&](const Vector3fP &wiL)
                                    {
                                        return select(mediumEvent, core.medium,
                                                      SwapMedium(hit, wiL));
                                    });
                            if (!any(de.ok))
                                return;
                            // Handle positional delta point/spot.
                            const MaskP delta
                                = IsDeltaLight(ctx_, lightIdx, la);
                            FloatP neeW(1.f);
                            if (cfg_.FULL_MIS)
                                neeW = select(delta, FloatP(1.f),
                                              misWeight(li.pdfL, de.ev.pdf));
                            L = L
                                + select(de.ok,
                                         neeW * throughput * li.Le * de.ev.f
                                             * de.Tr * invp(li.pdfL),
                                         SWCSpectrumP(0.f));
                        });
            }

        // Continuation direction sample. Surface lanes draw from base,
        // medium lanes from base+1; fetch each stream once and select.
        const DimsT dims = Dims();
        const Point2fP u2s = src.Get2D(dims.base);
        Point2fP u2 = u2s;
        if (ctx_.hasMedia && any(mediumEvent))
            {
                const Point2fP u2m = src.Get2D(dims.base + UInt32P(1u));
                u2 = Point2fP(select(mediumEvent, u2m.x(), u2s.x()),
                              select(mediumEvent, u2m.y(), u2s.y()));
            }
        const FloatP ucomp = src.Get1D(dims.base + UInt32P(1u));
        urr_ = src.Get1D(dims.base + UInt32P(2u));

        SampleVertex(vtx, sw, u2.x(), u2.y(), ucomp, &sample_, vtxAlive);
        // Zero pdf continuation kills the path.
        alive &= !(vtxAlive && (sample_.pdf <= FloatP(0.f)));
    }

    // Russian roulette per vertex.
    void
    Survival(LaneCore &core)
    {
        const MaskP rrActive = core.alive && (mL.depth > Int32P(RR_START));
        if (!any(rrActive))
            return;
        const SWCSpectrumP tputF = select(mediumEvent_, core.beta, sample_.f);
        FloatP q;
        if (cfg_.rrEfficiency)
            q = min(FloatP(1.f), max(tputF, FloatP(0.f)));
        else
            q = cfg_.rrProb;
        RussianRoulette(core.beta, core.alive, rrActive, q, urr_);
    }

    // Throughput, spawn ray, medium swap, counters and MIS state.
    void
    PostVertex(LaneCore &core, const Event &ev)
    {
        SWCSpectrumP &throughput = core.beta;
        MaskP &alive = core.alive;
        Int32P &depth = mL.depth;
        Int32P &bounce = mL.bounce;

        const MaskP mediumEvent = mediumEvent_;
        const MaskP hitMask = ev.surface;
        const MaskP valid = hitMask | mediumEvent;

        // throughput *= f on surviving lanes.
        throughput = select(alive, throughput * sample_.f, throughput);

        // A medium vertex is not specular when NEE is on; a surface vertex
        // takes the sampled lobe's flag.
        const MaskP neeOn = MaskP(cfg_.NEE);
        mL.specularBounce
            = select(valid,
                     select(mediumEvent, mL.specularBounce && !neeOn,
                            has_flag(sample_.sampledType, BSDFType::Specular)),
                     mL.specularBounce);

        // Branch the cone on the sampled lobe.
        const MaskP coneSpecular
            = !mediumEvent && has_flag(sample_.sampledType, BSDFType::Specular);
        core.cone = Select(valid, NextCone(core.cone, coneSpecular), core.cone);

        // Spawn the continuation ray.
        SpawnContinuation(core, ev, sample_.wi, /*swapMedium=*/true);

        // Counters.
        bounce = select(valid, bounce + Int32P(1), bounce);
        depth = select(valid, depth + Int32P(1), depth);

        mL.prevP = select(valid, ev.hit.p, mL.prevP);
        mL.prevN = select(valid, ev.dg.n, mL.prevN);
        mL.prevPdf = select(valid, sample_.pdf, mL.prevPdf);
        mL.prevRecvHasN
            = select(valid, RecvHasNormal(hitMask, ev.bsdf), mL.prevRecvHasN);

        // Record whether this medium vertex was integrated by equiangular.
        mL.areaCovered
            = select(valid, mediumEvent && MaskP(UseEquiangular()),
                     mL.areaCovered);
    }

    // A stride 6 (geometry) or stride 7 (media) block keyed by the bounce
    // counter.
    struct DimsT
    {
        UInt32P base;
        UInt32P sel, pos, comp;
    };
    DimsT
    Dims() const
    {
        const UInt32P stride = ctx_.hasMedia ? UInt32P(7u) : UInt32P(6u);
        const UInt32P base = UInt32P(2u) + UInt32P(mL.bounce) * stride;
        return DimsT{ base, base + UInt32P(3u), base + UInt32P(4u),
                      base + UInt32P(5u) };
    }

    // The persistent lane tail.
    PathLanes &
    Tail()
    {
        return mL;
    }
    void
    SetTail(const PathLanes &t)
    {
        mL = t;
    }

  protected:
    // Derived consumers (SPPM eye pass) reuse the transport state.
    const TileCtx &ctx_;
    const PathConfig &cfg_;
    PathLanes mL;
    // Transport state.
    MaskP mediumEvent_ = MaskP(false);
    BSDFSampleP sample_;
    FloatP urr_ = FloatP(0.f);
    // MIS probe.
    MaskP probe_ = MaskP(false);
};

} // namespace lux2

#endif // LUX2_INTEGRATORS_CONSUMERS_PATH_CONSUMER_H
