/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
 *                                                                         *
 *   This file is free software; you can redistribute it and/or modify     *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   any later version.                                                    *
 *                                                                         *
 *   This project is based on PBRT; see <http://www.pbrt.org>              *
 ***************************************************************************/

// Wavefront store walker drivers.

#ifndef LUX2_INTEGRATORS_WF_WALKERS_H
#define LUX2_INTEGRATORS_WF_WALKERS_H

#include "integrators/wavefront/lane/advance.h"
#include "integrators/wavefront/lane/jobs.h"
#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/light_pick.h"
#include "integrators/wavefront/scheduler.h"
#include "integrators/consumers/bidirectional_consumer.h"

#include "core/camera.h"
#include "core/renderinghints.h"
#include "core/sampler.h"

#include <algorithm>
#include <enoki/array.h>

namespace lux2
{
    namespace wf
    {
        // Allocate a pool path slot per filling lane.
        inline UInt32P AllocPaths(PathStore &ps, const MaskP &fill)
        {
            alignas(64) uint32_t pathA[PACKET_WIDTH];
            alignas(64) float fillA[PACKET_WIDTH];
            enoki::store_unaligned(fillA, select(fill, FloatP(1.f), FloatP(0.f)));
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                if (fillA[i] > 0.f && !ps.freePaths.empty())
                {
                    const uint32_t p = ps.freePaths.back();
                    ps.freePaths.pop_back();
                    // Reset the vertex count so stale n[p] is not read.
                    ps.n[p] = 0u;
                    pathA[i] = p;
                }
                else
                {
                    pathA[i] = 0u;
                }
            }
            return enoki::load_unaligned<UInt32P>(pathA);
        }

        // The dim bases live in lane/keys.h.
        inline uint32_t LensDimBase(const WalkCtx &c)
        {
#ifdef LUX2_INTEGRATOR_DEBUG
            static const bool s_checked = []
            {
                for (int ed = 1; ed <= MAX_DEPTH; ++ed)
                {
                    for (int ld = 1; ld <= MAX_DEPTH; ++ld)
                    {
                        const int lo = 2 + std::max(0, ed - 1) * 4;
                        const int nee = lo + 6 + std::max(0, ld - 1) * 4;
                        const int camNee = nee + 4 * std::max(0, ed - 1);
                        const int oldLens = camNee + 4;
                        if (oldLens != LensDimBaseI(ed, ld) ||
                            lo != LightOriginBaseI(ed) ||
                            nee != NeeBaseI(lo, ld) ||
                            camNee != CamNeeBaseI(nee, ed))
                            fprintf(stderr,
                                    "[WF] dim base mismatch ed=%d ld=%d\n", ed,
                                    ld);
                    }
                }
                return true;
            }();
            (void)s_checked;
#endif
            return uint32_t(LensDimBaseI(c.eyeDepth, c.lightDepth));
        }

        // Set the sample table row for a fresh eye path.
        inline void WriteCameraVertex(PathStore &ps, const WalkCtx &c,
                                      SampleTable &tbl, const EyeLanes &lane,
                                      const MaskP &fill)
        {
            (void)ps;
            (void)c;

            // Sample table row per lane (slot == lane index).
            alignas(64) float fillA[PACKET_WIDTH];
            alignas(64) uint32_t slotA[PACKET_WIDTH], seedA[PACKET_WIDTH],
                sidxA[PACKET_WIDTH];
            enoki::store_unaligned(fillA, select(fill, FloatP(1.f), FloatP(0.f)));
            enoki::store_unaligned(slotA, lane.slot);
            enoki::store_unaligned(seedA, lane.core.seed);
            enoki::store_unaligned(sidxA, lane.core.sampleIdx);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                if (fillA[i] <= 0.f)
                    continue;
                const uint32_t s = slotA[i];
                tbl.L[s] = 0.f;
                tbl.alpha[s] = 0.f;
                tbl.seed[s] = seedA[i];
                tbl.sidx[s] = sidxA[i];
            }
        }

        // Direct light sampling from the camera vertex (s = 1, t = 1).
        template <class SamplerT>
        inline void CameraNeeInline(const WalkCtx &c, SampleTable &tbl, Film *film,
                                    const EyeLanes &lane, const MaskP &fill,
                                    const SamplerT &sampler)
        {
            const MaskP base = fill && (c.nLights > 0);
            if (!any(base))
                return;
            const SamplerSource src{sampler, lane.core.seed, lane.core.sampleIdx};
            const SpectrumWavelengthsP &sw = lane.core.sw;
            const Point3fP E0p = lane.prevP; // sampled lens point

            const int camNeeBase = CamNeeBaseI(
                NeeBaseI(LightOriginBaseI(c.eyeDepth), c.lightDepth), c.eyeDepth);
            const UInt32P nd = UInt32P(uint32_t(camNeeBase));
            ForEachNeeLight(
                c, src, base,
                [&](uint32_t s) { return NEE_ALL_DIM + UInt32P(s) * UInt32P(2u); },
                NeeOneDims{nd, nd + UInt32P(1u), nd + UInt32P(3u)},
                [&](const auto &light, const UInt32P &lightIdx,
                    const UInt32P &shadowKey, const FloatP &infF,
                    const FloatP &pSel, const Point2fP &uPos, const FloatP &uComp,
                    const MaskP &)
                {
                    // A camera vertex has no shading normal to test.
                    const LiSample li =
                        SampleLi(sw, light, infF, E0p, Normal3fP(0.f), MaskP(false),
                                 pSel, uPos, uComp, base);
                    const FloatP d2 = li.dist * li.dist;
                    const Vector3fP &ewi = li.wi;

                    FloatP px(0.f), py(0.f), We(0.f), cosCam(0.f);
                    const MaskP inView = c.camera->Project(ewi, &px, &py, &We,
                                                           &cosCam, li.ok, E0p);
                    const MaskP tryVis =
                        inView && (li.pdfL > FloatP(0.f)) && (We > FloatP(0.f));
                    if (none(tryVis))
                        return;

                    const ShadowRng rng{lane.core.seed, lane.core.sampleIdx,
                                        Int32P(1), Int32P(0), shadowKey,
                                        SHADOW_SALT};
                    const Occlusion oc = Occlude(c.shadow, E0p, ewi,
                                                 c.cameraMediumID, li.tmax, sw, rng,
                                                 tryVis);
                    const MaskP cont = oc.ok;
                    if (!any(cont))
                        return;
                    const SWCSpectrumP Lc =
                        We * li.Le * oc.Tr * divp(FloatP(1.f), li.pdfL);

                    const FloatP invD2 = divp(FloatP(1.f), d2);
                    const FloatP cosLraw = dot(-li.wi, li.n);
                    const FloatP cosL =
                        select(cosLraw > FloatP(0.f), cosLraw, FloatP(0.f));
                    const FloatP pE0 = We * cosL * invD2;
                    const FloatP pD0 = ConvertDensity(E0p, li.pdfL, li.p, li.n);
                    const FloatP w = WeightCamNee(c, pE0, pD0);
                    film->SplatLight(px, py, Lc * w, sw, cont);
                });
        }

        // Acquire a free sample slot per filling lane.
        template <class SamplerT, class JobsT>
        inline bool RefillEyeSched(const WalkCtx &c, PathStore &ps, SampleTable &tbl,
                                   BidirEyeConsumer &cons, const Camera &camera,
                                   Film *film, const SamplerT &sampler, JobsT &jobs,
                                   uint64_t sampleBasis, uint32_t nT)
        {
            EyeLanes &lane = cons.Tail();
            if (!tbl.HasFreeSlot())
                return false;
            PixelPlan plan;
            // Admit even a single free lane.
            const uint32_t freeN = uint32_t(tbl.freeList.size());
            if (!PlanPixels(&camera, sampler, jobs, sampleBasis, lane.core.alive, 1,
                            plan, freeN, LensDimBase(c)))
                return false;
            const MaskP fill = plan.fill;
            alignas(64) float fillA[PACKET_WIDTH];
            enoki::store_unaligned(fillA, select(fill, FloatP(1.f), FloatP(0.f)));

            // Acquire one slot per filling lane.
            alignas(64) uint32_t slotA[PACKET_WIDTH];
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                slotA[i] = fillA[i] > 0.f ? tbl.AcquireSlot() : 0u;
            const UInt32P slots = enoki::load_unaligned<UInt32P>(slotA);

            const UInt32P paths = AllocPaths(ps, fill);

            // Solid-angle density of the primary ray. Seeds prevPdfR so the
            // first surface vertex stores dARW[1] = camPdf * cos(v1) / d2.
            const FloatP camPdf = camera.Pdf(plan.primary, fill);

            EyeLanes fresh = EyeLanes::Fresh(plan);
            fresh.path = paths;
            fresh.slot = slots;
            fresh.v = Int32P(1);
            fresh.core.medium = c.cameraMediumID;
            fresh.prevPdfR = camPdf;
            lane = Blend(fill, fresh, lane);

            WriteCameraVertex(ps, c, tbl, lane, fill);

            alignas(64) float xA[PACKET_WIDTH], yA[PACKET_WIDTH], wA[PACKET_WIDTH],
                cwA[PACKET_WIDTH], pdfA[PACKET_WIDTH];
            alignas(64) float oxA[PACKET_WIDTH], oyA[PACKET_WIDTH],
                ozA[PACKET_WIDTH];
            enoki::store_unaligned(xA, plan.x);
            enoki::store_unaligned(yA, plan.y);
            enoki::store_unaligned(wA, plan.sw.w);
            enoki::store_unaligned(cwA, plan.camWeight);
            enoki::store_unaligned(pdfA, camPdf);
            // The sampled lens point (eye vertex 0) for the inline light->camera
            // and camera NEE connections.
            enoki::store_unaligned(oxA, lane.prevP.x());
            enoki::store_unaligned(oyA, lane.prevP.y());
            enoki::store_unaligned(ozA, lane.prevP.z());
            // One token per light task keeps the sample alive until
            // its eye path is done.
            const uint32_t pend = nT;
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                if (fillA[i] <= 0.f)
                    continue;
                const uint32_t s = slotA[i];
                tbl.x[s] = xA[i];
                tbl.y[s] = yA[i];
                tbl.w[s] = wA[i];
                tbl.camWeight[s] = cwA[i];
                tbl.camPdfR0[s] = pdfA[i];
                tbl.camOx[s] = oxA[i];
                tbl.camOy[s] = oyA[i];
                tbl.camOz[s] = ozA[i];
                tbl.pending[s] = pend;
            }

            // Direct light sampling from the camera vertex (s = 1, t = 1).
            CameraNeeInline(c, tbl, film, lane, fill, sampler);
            return true;
        }

        // Route the work the dead eye path unblocks through the scheduler.
        inline void EyeDone(Scheduler &sched, PathStore &ps, const EyeLanes &lane,
                            const MaskP &dying)
        {
            alignas(64) uint32_t pathA[PACKET_WIDTH], slotA[PACKET_WIDTH];
            alignas(64) float dieA[PACKET_WIDTH], alphaA[PACKET_WIDTH];
            alignas(64) int32_t vi[PACKET_WIDTH];
            enoki::store_unaligned(dieA, select(dying, FloatP(1.f), FloatP(0.f)));
            enoki::store_unaligned(pathA, lane.path);
            enoki::store_unaligned(slotA, lane.slot);
            enoki::store_unaligned(alphaA, lane.alpha);
            enoki::store_unaligned(vi, lane.v);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                if (dieA[i] <= 0.f)
                    continue;
                const uint32_t p = pathA[i];
                ps.n[p] = uint32_t(vi[i] < 0 ? 0 : vi[i]);
                // Record the final alpha.
                sched.tbl.alpha[slotA[i]] = alphaA[i];
                // The path stays allocated until the sample retires.
                sched.OnEyeDone(slotA[i], p);
            }
        }

        // Refill dead lanes, advance live lanes, and route dying paths.
        template <class SamplerT, class JobsT>
        inline bool StepEyeOnce(const WalkCtx &c, PathStore &ps, SampleTable &tbl,
                                BidirEyeConsumer &cons, const Camera &camera,
                                Film *film, const SamplerT &sampler, JobsT &jobs,
                                uint64_t sampleBasis, Scheduler &sched,
                                uint32_t nT)
        {
            EyeLanes &lane = cons.Tail();
            // Only fill when a free slot exists.
            if (tbl.HasFreeSlot())
            {
                WfTimer t(WF_PH_EYE_REFILL);
                RefillEyeSched(c, ps, tbl, cons, camera, film, sampler, jobs,
                               sampleBasis, nT);
            }
            const MaskP before = lane.core.alive;
            if (!any(before))
                return false;
            WfStatWalker(WF_WALK_EYE, int(enoki::count(before)),
                         int(tbl.freeList.size()));
            Event ev;
            {
                WfTimer t(WF_PH_EYE_ADV);
                ev = Advance<Dir::Eye>(c, lane.core, cons, lane.core.alive);
                cons.OnEvent(lane.core, ev);
                cons.OnVertex(
                    SamplerSource{sampler, lane.core.seed, lane.core.sampleIdx},
                    lane.core, ev);
                cons.Survival(lane.core);
                cons.PostVertex(lane.core, ev);
            }
            const MaskP dying = before && !lane.core.alive;
            if (any(dying))
            {
                WfTimer t(WF_PH_DONE);
                EyeDone(sched, ps, lane, dying);
            }
            return true;
        }

        // RNG origin base for a light subpath.
        inline uint32_t LightOriginBase(const WalkCtx &c)
        {
            return uint32_t(LightOriginBaseI(c.eyeDepth));
        }
        inline uint32_t AllLightBase(const WalkCtx &c, uint32_t slot)
        {
            return uint32_t(LIGHT_ALL_DIM +
                            slot * uint32_t(6 + 4 * std::max(0, c.lightDepth - 1)));
        }

        // Pick the oldest admissible sample with nextLight<nT,
        // reserve its light list slot, and allocate a path.
        template <class SamplerT>
        inline bool RefillLightSched(const WalkCtx &c, PathStore &ps,
                                     SampleTable &tbl, BidirLightConsumer &cons,
                                     const SamplerT &sampler, uint32_t slot,
                                     Scheduler &sched)
        {
            LightLanes &lane = cons.Tail();
            const MaskP dead = !lane.core.alive;
            if (none(dead))
                return false;
#ifdef LUX2_INTEGRATOR_DEBUG
            const MaskP aliveBefore = lane.core.alive;
#endif

            // Choose one admissible sample per dead lane (nextLight < nT).
            alignas(64) float deadA[PACKET_WIDTH];
            enoki::store_unaligned(deadA, select(dead, FloatP(1.f), FloatP(0.f)));
            uint32_t nDead = 0;
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                nDead += deadA[i] > 0.f;

            // Pop admissible samples from the ready ring.
            uint32_t chosenS[PACKET_WIDTH];
            uint32_t nChosen = 0;
            while (nChosen < nDead && !sched.lightReady.empty())
                chosenS[nChosen++] = sched.lightReady.pop();
            WfStatLightRefill(int(nChosen));
            if (nChosen == 0)
                return false;

            // Map the k-th chosen sample onto the k-th dead lane.
            const bool allKind =
                c.lsP->kind == LightsSamplingStrategy::StrategyKind::All;
            alignas(64) uint32_t sSelA[PACKET_WIDTH];
            alignas(64) float swA[PACKET_WIDTH];
            alignas(64) uint32_t seedA[PACKET_WIDTH], sidxA[PACKET_WIDTH];
            alignas(64) uint32_t slotA[PACKET_WIDTH], loBaseA[PACKET_WIDTH];
            alignas(64) float fillF[PACKET_WIDTH] = {};
            const uint32_t oneLoBase = LightOriginBase(c);
            {
                uint32_t k = 0;
                for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (deadA[i] <= 0.f || k >= nChosen)
                        continue;
                    const uint32_t s = chosenS[k++];
                    const uint32_t j = tbl.nextLight[s]; // slot this lane will fill
                    fillF[i] = 1.f;
                    sSelA[i] = s;
                    swA[i] = tbl.w[s];
                    seedA[i] = tbl.seed[s];
                    sidxA[i] = tbl.sidx[s];
                    slotA[i] = allKind ? j : 0u;
                    loBaseA[i] = allKind ? AllLightBase(c, j) : oneLoBase;
                }
            }
            const MaskP fill =
                enoki::load_unaligned<FloatP>(fillF) > FloatP(0.5f);
            const UInt32P loBaseV = enoki::load_unaligned<UInt32P>(loBaseA);
            const UInt32P slotV = enoki::load_unaligned<UInt32P>(slotA);

            FloatP uSel(0.f);
            if (!allKind)
                uSel = sampler.Get1D(enoki::load_unaligned<UInt32P>(seedA),
                                     enoki::load_unaligned<UInt32P>(sidxA),
                                     loBaseV);
            const LightOriginPick lp =
                allKind ? PickLightPerSlot(c, *c.lsP, slotV, fill)
                        : PickLight(c, *c.lsP, 0u, uSel, fill);

            const UInt32P paths = AllocPaths(ps, fill);

            LightLanes fresh = LightLanes::Fresh();
            fresh.core.alive = fill;
            fresh.core.sw.FromWavelength(enoki::load_unaligned<FloatP>(swA));
            fresh.core.seed = enoki::load_unaligned<UInt32P>(seedA);
            fresh.core.sampleIdx = enoki::load_unaligned<UInt32P>(sidxA);
            fresh.path = paths;
            fresh.sample = enoki::load_unaligned<UInt32P>(sSelA);
            fresh.lpSlot = slotV;
            fresh.loBase = loBaseV;
            lane = Blend(fill, fresh, lane);

            const MaskP ok = cons.BuildOrigin(
                fill, SamplerSource{sampler, lane.core.seed, lane.core.sampleIdx},
                slot, lp.light, lp.idx, lp.pSel);
#ifdef LUX2_INTEGRATOR_DEBUG
            // A refill must never kill a lane that was midflight.
            WfStatLightKill(int(enoki::count(aliveBefore && !lane.core.alive)));
#endif

            // Path owner sample, list index j; and bump sample's nextLight.
            {
                alignas(64) float okA[PACKET_WIDTH];
                alignas(64) uint32_t pathA[PACKET_WIDTH], sA[PACKET_WIDTH];
                enoki::store_unaligned(okA, select(ok, FloatP(1.f), FloatP(0.f)));
                enoki::store_unaligned(pathA, lane.path);
                enoki::store_unaligned(sA, lane.sample);
                alignas(64) float fillA[PACKET_WIDTH];
                enoki::store_unaligned(fillA, select(fill, FloatP(1.f), FloatP(0.f)));
                for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (fillA[i] <= 0.f)
                        continue;
                    const uint32_t s = sA[i];
                    if (okA[i] > 0.f)
                    {
                        const uint32_t p = pathA[i];
                        ps.owner[p] = s;
                        const uint32_t j = tbl.nextLight[s];
                        ps.lightSlot[p] = j;
                        tbl.SetLightPath(s, j, p);
                        tbl.nextLight[s] = j + 1u;
                    }
                    else
                    {
                        // If a path wasn't in the light list,
                        // free it now or it will never retire.
                        ps.freePaths.push_back(pathA[i]);
                        // This list entry can never spawn,
                        // advance past it.
                        sched.CancelLight(s, tbl.nextLight[s]);
                        tbl.nextLight[s] = tbl.nextLight[s] + 1u;
                    }
                }
            }
            // A filled lane whose origin failed holds no valid path.
            lane.core.alive = lane.core.alive && (!fill || ok);

            // Re-enqueue each chosen sample that still owes light paths.
            for (uint32_t k = 0; k < nChosen; ++k)
                if (tbl.nextLight[chosenS[k]] < tbl.nT)
                    sched.lightReady.push(chosenS[k]);
            return any(ok);
        }

        // Record n[path], route work the drained light path unblocks, free slot.
        inline void LightDone(Scheduler &sched, PathStore &ps,
                              const LightLanes &lane, const MaskP &dying)
        {
            alignas(64) uint32_t pathA[PACKET_WIDTH], sA[PACKET_WIDTH];
            alignas(64) float dieA[PACKET_WIDTH];
            alignas(64) int32_t vi[PACKET_WIDTH];
            enoki::store_unaligned(dieA, select(dying, FloatP(1.f), FloatP(0.f)));
            enoki::store_unaligned(pathA, lane.path);
            enoki::store_unaligned(sA, lane.sample);
            enoki::store_unaligned(vi, lane.v);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                if (dieA[i] <= 0.f)
                    continue;
                const uint32_t p = pathA[i];
                ps.n[p] = uint32_t(vi[i] < 0 ? 0 : vi[i]);
                // The light path stays allocated until its sample retires.
                sched.OnLightDone(sA[i], p, ps.lightSlot[p]);
            }
        }

        // One light bounce step for the independent scheduler.
        template <class SamplerT>
        inline bool StepLightOnce(const WalkCtx &c, PathStore &ps, SampleTable &tbl,
                                  BidirLightConsumer &cons,
                                  const SamplerT &sampler, uint32_t slot,
                                  Scheduler &sched)
        {
            LightLanes &lane = cons.Tail();
            {
                WfTimer t(WF_PH_LIGHT_REFILL);
                RefillLightSched(c, ps, tbl, cons, sampler, slot, sched);
            }
            const MaskP before = lane.core.alive;
            if (!any(before))
                return false;
            WfStatWalker(WF_WALK_LIGHT, int(enoki::count(before)),
                         int(tbl.freeList.size()));
            Event ev;
            {
                WfTimer t(WF_PH_LIGHT_ADV);
                ev = Advance<Dir::Light>(c, lane.core, cons, lane.core.alive);
                cons.OnEvent(lane.core, ev);
                cons.OnVertex(
                    SamplerSource{sampler, lane.core.seed, lane.core.sampleIdx},
                    lane.core, ev);
                cons.Survival(lane.core);
                cons.PostVertex(lane.core, ev);
            }
            const MaskP dying = before && !lane.core.alive;
            if (any(dying))
            {
                WfTimer t(WF_PH_DONE);
                LightDone(sched, ps, lane, dying);
            }
            return true;
        }

    } // namespace wf
} // namespace lux2

#endif // LUX2_INTEGRATORS_WF_WALKERS_H
