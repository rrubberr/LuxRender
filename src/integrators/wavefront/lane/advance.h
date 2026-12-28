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

// Advance one bounce with intersect, medium flight, Null collapse.

#ifndef LUX2_INTEGRATORS_LANE_ADVANCE_H
#define LUX2_INTEGRATORS_LANE_ADVANCE_H

#include "integrators/core/vertex.h"
#include "integrators/wavefront/lane/geom.h"
#include "integrators/wavefront/lane/lane_core.h"
#include "integrators/wavefront/lane/math.h"
#include "integrators/wavefront/lane/resolve.h"
#include "integrators/wavefront/lane/tile_ctx.h"

#include "core/bsdf.h"
#include "core/medium.h"
#include "core/rng.h"

#include <enoki/array.h>

#include <type_traits>

namespace lux2
{
    // Does the consumer define OnMediumSegment()?
    template <class T, class = void>
    struct HasOnMediumSegment : std::false_type
    {
    };
    template <class T>
    struct HasOnMediumSegment<T,
                              std::void_t<decltype(&T::OnMediumSegment)>
                                  > : std::true_type
    {
    };

    // Walk direction.
    enum class Dir
    {
        Eye,
        Light
    };

    // The outcome of one advance:
    //   surface where a non-Null surface was hit and shaded.
    //   scatter where the medium scattered before any surface.
    //   escape where the ray left the world.
    //   absorbed where the medium retired the lane.
    struct Event
    {
        MaskP surface, scatter, escape, absorbed;
        HitP hit;
        DifferentialGeometryP dg;
        BSDFPtr bsdf;
        MediumPtr med;
        FloatP tHit;
        FloatP k; // Schlick value at a medium scatter.
        SWCSpectrumP flightEmission;
    };

    // Select for a HitP.
    inline HitP SelectHit(const MaskP &m, const HitP &a, const HitP &b)
    {
        HitP r;
        r.geomID = enoki::select(m, a.geomID, b.geomID);
        r.primID = enoki::select(m, a.primID, b.primID);
        r.t = enoki::select(m, a.t, b.t);
        r.b1 = enoki::select(m, a.b1, b.b1);
        r.b2 = enoki::select(m, a.b2, b.b2);
        r.hit = enoki::select(m, a.hit, b.hit);
        r.p = enoki::select(m, a.p, b.p);
        r.ngeo = enoki::select(m, a.ngeo, b.ngeo);
        r.sh_n = enoki::select(m, a.sh_n, b.sh_n);
        r.uv = enoki::select(m, a.uv, b.uv);
        r.matID = enoki::select(m, a.matID, b.matID);
        r.lightID = enoki::select(m, a.lightID, b.lightID);
        r.mediumFrontID = enoki::select(m, a.mediumFrontID, b.mediumFrontID);
        r.mediumBackID = enoki::select(m, a.mediumBackID, b.mediumBackID);
        r.dp_du = enoki::select(m, a.dp_du, b.dp_du);
        r.dp_dv = enoki::select(m, a.dp_dv, b.dp_dv);
        r.dp_ds = enoki::select(m, a.dp_ds, b.dp_ds);
        r.dp_dt = enoki::select(m, a.dp_dt, b.dp_dt);
        return r;
    }

    // Build a path vertex from an Advance event.
    inline VertexP MakeVertex(const Event &ev, const MaskP &valid,
                              const Vector3fP &wo)
    {
        VertexP v;
        v.valid = valid;
        v.isMedium = ev.scatter;
        v.p = ev.hit.p;
        v.dg = ev.dg;      // zeroed on medium lanes
        v.wo = wo;
        v.k = ev.k;
        v.bsdf = ev.bsdf;  // null on medium lanes
        v.med = ev.med;
        return v;
    }

    // Project the world beam diameter at a hit into UV space for mip selection.
    inline FloatP ComputeFootprint(const DifferentialGeometryP &dg,
                                   const RayCone &cone, const FloatP &tHit,
                                   MaskP active)
    {
        const Vector3fP cr = enoki::cross(dg.dp_du, dg.dp_dv);
        const FloatP area = enoki::sqrt(dot(cr, cr));
        const FloatP worldPerUV = enoki::sqrt(area);
        const FloatP wWorld = cone.width + cone.spread * tHit;
        return select(active && (area > FloatP(EPS_DENOM)),
                      divp(wWorld, max(worldPerUV, FloatP(EPS_DENOM))),
                      FloatP(0.f)); // degenerate UVs -> finest mip.
    }

    // Spawn the continuation ray from a vertex event.
    inline void SpawnContinuation(LaneCore &core, const Event &ev,
                                  const Vector3fP &wi, bool swapMedium)
    {
        const MaskP go = core.alive;
        const Point3fP surf =
            OffsetRay(ev.hit.p, ev.hit.ngeo, wi, FloatP(EPS_RAY));
        const Point3fP med = ev.hit.p + wi * FloatP(EPS_RAY);
        core.o = select(go, select(ev.scatter, med, surf), core.o);
        core.d = select(go, wi, core.d);
        core.mint = select(go, FloatP(EPS_RAY), core.mint);
        core.maxt = select(go, FloatP(INF_F), core.maxt);
        if (swapMedium)
            core.medium =
                select(go && ev.surface, SwapMedium(ev.hit, wi), core.medium);
    }

    // Advance every `alive` lane by one transport step.
    template <Dir D, class Consumer>
    inline Event Advance(const TileCtx &c, LaneCore &lane, Consumer &cons,
                         const MaskP &alive)
    {
        Event ev;
        // Enoki arrays are uninitialized on default construction!
        ev.surface = ev.scatter = ev.escape = ev.absorbed = MaskP(false);
        ev.bsdf = BSDFPtr(nullptr);
        ev.med = MediumPtr(nullptr);
        ev.tHit = FloatP(0.f);
        ev.k = FloatP(0.f);
        ev.flightEmission = SWCSpectrumP(0.f);
        HitP h0;
        h0.hit = MaskP(false);
        h0.p = Point3fP(0.f);
        h0.ngeo = Normal3fP(0.f);
        h0.sh_n = Normal3fP(0.f);
        // Zero these so a packet step with no surface hit gets a clean dg.
        h0.uv = Point2fP(0.f);
        h0.dp_du = Vector3fP(0.f);
        h0.dp_dv = Vector3fP(0.f);
        h0.dp_ds = Vector3fP(0.f);
        h0.dp_dt = Vector3fP(0.f);
        ev.hit = h0;

        const Int32P bounce = cons.Bounce(lane);
        const Int32P depthBase = cons.DepthBase(lane);
        const SpectrumWavelengthsP &sw = lane.sw;

        // Rebuild the Embree ray from the lane core.
        RayP ray = MakeRay(lane);
        ray.alive = alive;

        MaskP tracing = alive;
        // Lanes that terminated on a non-Null surface.
        MaskP landed(false);
        for (int k = 0; k <= MAX_NULL_CROSSINGS && any(tracing); ++k)
        {
            ray.alive = tracing;
            HitP h;
            c.embree->Intersect(ray, h, Coherent::No);
            const MaskP didHit = tracing && h.hit;

            // Medium flight over [ray.mint, nearest surface] in ray.medium.
            MaskP stop(false);
            if (c.hasMedia)
            {
                const MaskP inMed =
                    tracing && c.mediumTable->GatherNonVacuum(ray.medium, tracing);
                if (any(inMed))
                {
                    const FloatP tEnd = select(didHit, h.t, FloatP(INF_F));
                    MediumSampleP ms;
                    ClearMediumSample(&ms, tEnd);
                    const MediumPtr med =
                        c.mediumTable->Gather(ray.medium, inMed);
                    // Optional per-segment hook (e.g. equiangular medium NEE).
                    if constexpr (HasOnMediumSegment<Consumer>::value)
                        cons.OnMediumSegment(lane, ray.o, ray.d, ray.mint, tEnd,
                                             ray.medium, med, bounce,
                                             depthBase + Int32P(k), inMed);

                    RNGP rng = KeyedRNG(lane.seed, lane.sampleIdx, bounce,
                                        depthBase + Int32P(k), UInt32P(0u),
                                        UInt64P(FLIGHT_SALT));
                    const FloatP uFlight = rng.NextFloat(inMed);
                    med->SampleInteraction(sw, ray, ray.mint, tEnd, uFlight,
                                           rng, &ms, inMed);

                    // Gather emission at preflight beta, then scale throughput.
                    ev.flightEmission =
                        ev.flightEmission +
                        select(inMed, lane.beta * ms.emission, SWCSpectrumP(0.f));
                    lane.beta =
                        select(inMed, lane.beta * ms.weight, lane.beta);

                    ev.absorbed = ev.absorbed || (inMed && ms.absorbed);
                    const MaskP scat = inMed && ms.scattered;
                    if (any(scat))
                    {
                        ev.scatter = ev.scatter || scat;
                        // Keep the medium pointer a lane already carried.
                        ev.med = select(scat, med, ev.med);
                        ev.hit.p = select(scat, ms.p, ev.hit.p);
                        ev.tHit = select(scat, ms.d, ev.tHit);
                        ev.k = select(scat, ms.k, ev.k);
                    }
                    stop = inMed && (ms.scattered || ms.absorbed);
                }
            }
            // A lane stopped inside the medium never reaches the surface.
            tracing = tracing && !stop;
            const MaskP seen = didHit && !stop;

            // An emissive Null is accumulated but is not a vertex. Resolves
            // conditionally null materials.
            MaskP isNull(false);
            if (k < MAX_NULL_CROSSINGS && any(seen))
            {
                BSDFPtr b = c.table->Gather(h.matID, seen);
                const MaskP needsResolve = seen && b->MayResolve(seen);
                if (any(needsResolve))
                {
                    // The alpha texture needs UVs, so build a DG here.
                    DifferentialGeometryP rdg = MakeDG(h, ray.d, needsResolve);
                    rdg.footprint = ComputeFootprint(rdg, lane.cone, h.t,
                                                     needsResolve);
                    const uint64_t salt = MIXPICK_SALT_BASE +
                                          (D == Dir::Light ? 1ull : 0ull);
                    RNGP rng = KeyedRNG(lane.seed, lane.sampleIdx, bounce,
                                        depthBase + Int32P(k), UInt32P(0u),
                                        UInt64P(salt));
                    h.matID = ResolveMatID(*c.table, h.matID, rdg, sw, rng,
                                           needsResolve);
                    b = c.table->Gather(h.matID, seen);
                }
                isNull = seen && has_flag(b->flags(seen), BSDFType::Null);
                if (any(isNull))
                    cons.OnPassThrough(lane, h, isNull);
            }

            // A lane that is not Null this iteration terminates.
            const MaskP done = tracing && !isNull;
            landed = landed || done;
            ev.hit = SelectHit(done, h, ev.hit);
            ev.tHit = select(done, h.t, ev.tHit);

            // Offset through a Null boundary and swap to its exit medium.
            ray.o = select(isNull,
                           OffsetRay(h.p, h.ngeo, ray.d, FloatP(EPS_RAY)),
                           ray.o);
            // Intersect narrows ray.maxt to the hit distance.
            ray.maxt = select(isNull, FloatP(INF_F), ray.maxt);
            if (c.hasMedia && any(isNull))
                ray.medium =
                    select(isNull, SwapMedium(h, ray.d), ray.medium);
            tracing = isNull;
        }

        // Persist medium swap back to the lane.
        if (c.hasMedia)
            lane.medium = ray.medium;

        // Classify the surviving lanes into four states.
        ev.absorbed = ev.absorbed && alive;
        ev.scatter = ev.scatter && alive && !ev.absorbed;
        // A non-Null hit that terminated the collapse loop and
        // was not resolved in the medium.
        ev.surface = landed && ev.hit.hit && alive && !ev.scatter && !ev.absorbed;
        // Escape: still tracing!
        ev.escape = alive && !ev.surface && !ev.scatter && !ev.absorbed;

        // Always build dg!
        ev.dg = MakeDG(ev.hit, ray.d, ev.surface);
        if (any(ev.surface))
        {
            ev.bsdf = c.table->Gather(ev.hit.matID, ev.surface);

            // Bump perturbs dg.n.
            ev.bsdf->ApplyBump(&ev.dg, ev.surface);

            // Project the world beam diameter at the hit into UV space.
            ev.dg.footprint =
                ComputeFootprint(ev.dg, lane.cone, ev.tHit, ev.surface);
        }

        // Advance the stored beam to the hit point for PostVertex.
        const MaskP moved = ev.surface || ev.scatter;
        lane.cone.width =
            select(moved, lane.cone.width + lane.cone.spread * ev.tHit,
                   lane.cone.width);
        return ev;
    }

} // namespace lux2

#endif // LUX2_INTEGRATORS_LANE_ADVANCE_H
