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

// Bidirectional's consumers of the shared walker.

#ifndef LUX2_INTEGRATORS_CONSUMERS_BIDIRECTIONAL_CONSUMER_H
#define LUX2_INTEGRATORS_CONSUMERS_BIDIRECTIONAL_CONSUMER_H

#include "integrators/core/vertex.h"
#include "integrators/wavefront/lane/advance.h"
#include "integrators/wavefront/lane/direct.h"
#include "integrators/wavefront/lane/geom.h"
#include "integrators/wavefront/lane/jobs.h"
#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/lane_core.h"
#include "integrators/wavefront/lane/math.h"
#include "integrators/wavefront/lane/occlusion.h"
#include "integrators/wavefront/lane/sampler_source.h"
#include "integrators/wavefront/lanes.h"
#include "integrators/wavefront/mis.h"
#include "integrators/wavefront/sample_table.h"
#include "integrators/wavefront/storage.h"
#include "integrators/wavefront/types.h"

#include "core/camera.h"
#include "core/film.h"
#include "core/light.h"
#include "core/light_call.h"
#include "core/math/math.h"
#include "core/sampler.h"

#include <enoki/array.h>

namespace lux2
{
    namespace wf
    {
        // Build a geom record from an Advance event.
        inline VertexGeomP BuildGeom(const Event &ev, const MaskP &validVtx,
                                     const SWCSpectrumP &flux)
        {
            const HitP &h = ev.hit;
            VertexGeomP g;
            g.p = select(validVtx, h.p, Point3fP(0.f));
            // ev.dg is only resolved for surface events.
            const MaskP surf = validVtx && ev.surface;
            g.n = select(surf, ev.dg.n, Normal3fP(0.f));
            g.ng = select(surf, ev.dg.ng, Normal3fP(0.f));
            g.wb = Vector3fP(0.f); // filled by caller (wo)
            g.dp_du = h.dp_du;
            g.dp_dv = h.dp_dv;
            g.dp_ds = h.dp_ds;
            g.dp_dt = h.dp_dt;
            g.uv = h.uv;
            g.flux = flux;
            g.k = ev.k;
            // Footprint comes from the resolved dg (0 until cone plumbing).
            g.footprint = select(surf, ev.dg.footprint, FloatP(0.f));
            // GeomXformTable slot.
            g.xformSlot = select(surf, h.geomID + UInt32P(1u), UInt32P(0u));
            g.matID = select(ev.surface, h.matID, UInt32P(0u));
            // Scatter lanes sit in the ray medium; surface lanes store both
            // sides from the hit.
            g.medID = UInt32P(LUX2_MEDIUM_CLEAR);
            g.medFront = UInt32P(LUX2_MEDIUM_CLEAR);
            g.medBack = UInt32P(LUX2_MEDIUM_CLEAR);
            return g;
        }

        // Eye store walker.
        class BidirEyeConsumer
        {
        public:
            using Lanes = EyeLanes;

            BidirEyeConsumer(const WalkCtx &c, PathStore *ps, SampleTable *tbl)
                : m_c(c), m_ps(ps), m_tbl(tbl)
            {
                // Start every lane dead.
                mL = EyeLanes::Fresh(PixelPlan{});
                mL.core.alive = MaskP(false);
            }

            // RNG stream accessors. The bounce stream is the vertex count.
            Int32P Bounce(const LaneCore &) const { return mL.v; }
            Int32P DepthBase(const LaneCore &) const { return Int32P(0); }

            // An emissive Null hit at the current throughput. dg is not
            // resolved by Advance for Null events, so build it.
            void OnPassThrough(LaneCore &core, const HitP &h, const MaskP &m)
            {
                const MaskP emit0 = m && neq(h.lightID, UInt32P(LUX_NO_LIGHT));
                if (!any(emit0))
                    return;
                const DifferentialGeometryP dg = MakeDG(h, core.d, emit0);
                AddEmission(core, h, dg, emit0);
            }

            // Shared emission for Null and real surface hits.
            void AddEmission(LaneCore &core, const HitP &h,
                             const DifferentialGeometryP &dg, const MaskP &m)
            {
                MaskP emit = m && neq(h.lightID, UInt32P(LUX_NO_LIGHT));
                emit = InActiveAreaGroup(m_c, h.lightID, emit);
                if (!any(emit))
                    return;

                const Vector3fP wo = -core.d;
                const LightPtr al = enoki::gather<LightPtr>(m_c.areaPtrs.data(),
                                                            h.lightID, emit);
                const SWCSpectrumP Le = al->Le(dg, core.sw, wo, emit);
                const SWCSpectrumP Lc = core.beta * Le;
                const MaskP cont = emit && (Lc > SWCSpectrumP(0.f));
                if (!any(cont))
                    return;

                // Connection vertex is index v; eye has vertices 0..v-1.
                const Int32P nE = mL.v + Int32P(1);
                const Vector3fP dv = h.p - mL.prevP;
                const FloatP d2 = dot(dv, dv);
                const FloatP invD2 = invp(d2);
                const Vector3fP wDir = dv * enoki::sqrt(invD2);
                const FloatP cB = abs(dot(wDir, h.ngeo)); // v.coso

                const FloatP area =
                    enoki::gather<FloatP>(m_c.areaByLightId.data(), h.lightID, cont);
                const FloatP emitPdf = abs(dot(wo, dg.n)) * INVPI; // v.pdf

                // O(1) MIS, s = 0.
                HitLightPdf hp;
                hp.pE0 = mL.prevPdf * cB * invD2;
                // pdfLightDirect uses lsD (the direct strategy's selection);
                // the light-path term uses lsP.
                const FloatP pLP = enoki::gather<FloatP>(m_c.lsP->areaPSel.data(),
                                                         h.lightID, cont);
                hp.pL0 = pLP * invp(area);
                hp.pL1 = emitPdf * mL.prevCosi * invD2;
                const FloatP pD = enoki::gather<FloatP>(m_c.lsD->areaPSel.data(),
                                                        h.lightID, cont);
                const FloatP pdfSolid =
                    al->Pdf_L(mL.prevP, mL.prevN, h.p, dg.n, mL.prevRecvHasN,
                              cont) *
                    pD;
                hp.pD0 = ConvertDensity(mL.prevP, pdfSolid, h.p, h.ngeo);

                const FloatP w =
                    WeightHitLight(m_c, mL.misAns, mL.misB, mL.misRevPrev,
                                   mL.specPrev, hp);
#ifdef LUX2_INTEGRATOR_DEBUG
                {
                    BidirRecordFirefly(
                        m_c.diag, m_c.cfg.threshold,
                        enoki::gather<FloatP>(m_tbl->x.data(), mL.slot, cont),
                        enoki::gather<FloatP>(m_tbl->y.data(), mL.slot, cont),
                        cont, Lc, w, d2, Int32P(0), nE);
                }
#endif
                AddToSample(m_tbl->L.data(), mL.slot, Lc * w, cont);
            }

            // Environment escape.
            void OnEvent(LaneCore &core, const Event &ev)
            {
                m_mediumEvent = ev.scatter;

                // Medium flight emission.
                const MaskP fe =
                    core.alive && (ev.flightEmission > SWCSpectrumP(0.f));
                if (any(fe))
                    AddToSample(m_tbl->L.data(), mL.slot, ev.flightEmission, fe);

                const MaskP miss = core.alive && ev.escape;
                mL.alpha = select(miss && eq(mL.v, Int32P(1)), FloatP(0.f), mL.alpha);
                core.alive &= !miss;
                // No vertex (escape already killed; this catches absorption).
                core.alive &= ev.surface || ev.scatter;
            }

            // Write vertex v, sample the continuation, patch the previous vertex's
            // area weight.
            void OnVertex(const SamplerSource &src, LaneCore &core, const Event &ev)
            {
                MaskP &alive = core.alive;
                const MaskP mediumEvent = m_mediumEvent;
                const MaskP hitMask = ev.surface;
                const Vector3fP wo = -core.d;
                const MaskP validVtx = (hitMask | mediumEvent) && alive;
                if (!any(validVtx))
                    return;

                // A real emissive surface hit contributes Le directly.
                if (any(validVtx && hitMask))
                    AddEmission(core, ev.hit, ev.dg, validVtx && hitMask);

                // Depth limit!
                alive &= !(validVtx && mL.v >= Int32P(m_c.eyeDepth));
                const MaskP writeV = validVtx && alive;
                if (!any(writeV))
                    return;

                // The first surface hit sets coverage. Transparency is
                // geometric.
                const MaskP first = hitMask && eq(mL.v, Int32P(1));
                mL.alpha = select(first, FloatP(1.f), mL.alpha);
                mL.firstT = select(first, ev.hit.t, mL.firstT);

                const Point3fP pNew = ev.hit.p;
                const Vector3fP dv = pNew - mL.prevP;
                const FloatP d2 = dot(dv, dv);
                const FloatP cB = select(mediumEvent, FloatP(1.f),
                                         abs(dot(wo, ev.dg.ng)));

                // Write vertex into the pool.
                VertexGeomP g = BuildGeom(ev, writeV, core.beta);
                g.wb = wo;
                g.medID = select(mediumEvent, core.medium, UInt32P(LUX2_MEDIUM_CLEAR));
                g.medFront =
                    select(mediumEvent, core.medium, ev.hit.mediumFrontID);
                g.medBack = select(mediumEvent, core.medium, ev.hit.mediumBackID);
                const UInt32P rec = RecIdx(*m_ps, mL.path, mL.v, writeV);
                StoreGeom(m_ps->arena->geomWords.data(), g, rec, writeV);

                const FloatP invD2 = invp(d2);
                // gPrev[v] = cos_out(v-1) / dist(v-1, v). prevCosi carries
                // cos_out(v-1); GenConnector reads this back as the endpoint's
                // previous-vertex density.
                const FloatP gPrev = mL.prevCosi * invD2;

                // Lanes that continue, only when v+1 < depth.
                const MaskP sampleV = writeV && ((mL.v + Int32P(1)) < Int32P(m_c.eyeDepth));

                const VertexP vtx = MakeVertex(ev, sampleV, wo);

                // Eye bounce dim base 2, stride 4 per vertex.
                const UInt32P dim = NeeDim(2, mL.v);
                const Point2fP u2bsdf = src.Get2D(dim);
                const FloatP ucomp = src.Get1D(dim + UInt32P(2u));
                m_urr = src.Get1D(dim + UInt32P(3u));

                SampleVertex(vtx, core.sw, u2bsdf.x(), u2bsdf.y(), ucomp, &m_sample,
                             sampleV);
                const MaskP specular =
                    hitMask && has_flag(m_sample.sampledType, BSDFType::Specular);
                const MaskP sampOk = sampleV && (m_sample.pdf > FloatP(0.f));

                BSDFEvalP ev2 = ZeroEval();
                EvalVertex(vtx, core.sw, m_sample.wi, &ev2,
                           sampleV && !specular);

                const FloatP pdfR = m_sample.pdf;
                const FloatP pdf = select(specular, m_sample.pdf, ev2.pdfRev);
                const FloatP cN = select(mediumEvent, FloatP(1.f),
                                         abs(dot(m_sample.wi, ev.dg.ng)));

                const FloatP f = m_sample.f;
                const MaskP specNow = sampleV && specular;

                // O(1) MIS recursion step for vertex v. pFwd is the forward
                // arrival density; revPrev is the reverse density of v-1.
                const FloatP pFwd = mL.prevPdf * cB * invD2;
                const FloatP revPrev =
                    select(sampOk, pdf * mL.prevCosi * invD2, FloatP(0.f));
                FloatP Ans, B;
                MisStep<EyeLanes>::Run(m_c, mL, writeV, pFwd, specNow, revPrev,
                                       FloatP(1.f), &Ans, &B);

                // Inline NEE at this vertex (s = 1, t = v+1).
                NeeInline(src, core, ev, sampleV, hitMask, mediumEvent, pNew, wo,
                          Ans, B, gPrev);

                // Store the vertex MIS record {A, B, gPrev, bits}.
                VertexMisP mv;
                mv.A = Ans;
                mv.B = B;
                mv.gPrev = gPrev;
                mv.bits = select(specNow, UInt32P(1u), UInt32P(0u));
                StoreMis(m_ps->arena->misWords.data(), mv, rec, writeV);

                const FloatP rrR = min(FloatP(1.f), max(m_c.eyeRR, f));

                // Russian roulette.
                const MaskP rrActive = sampleV && ((mL.v + Int32P(1)) > Int32P(RR_START));
                alive &= !(sampleV && !(m_sample.pdf > FloatP(0.f)));
                SWCSpectrumP newBeta = core.beta * f;
                RussianRoulette(newBeta, alive, rrActive, rrR, m_urr);
                core.beta = newBeta;
                // A vertex written at the depth limit has no continuation
                // sample; don't trace a stale ray past max depth!
                alive &= !(writeV && !sampleV);

                // Spawn the next ray.
                SpawnContinuation(core, ev, m_sample.wi, m_c.hasMedia);

                // Cone handling.
                const MaskP coneSpecular =
                    !mediumEvent &&
                    has_flag(m_sample.sampledType, BSDFType::Specular);
                core.cone = Select(alive, NextCone(core.cone, coneSpecular),
                                   core.cone);

                // Advance registers to vertex.
                mL.prevPdf = select(writeV, pdfR, mL.prevPdf);
                mL.prevCosi = select(writeV, cN, mL.prevCosi);
                mL.prevP = select(writeV, pNew, mL.prevP);
                mL.prevN = select(writeV, ev.dg.n, mL.prevN);
                mL.prevRecvHasN =
                    select(writeV, RecvHasNormal(hitMask, ev.bsdf), mL.prevRecvHasN);
                m_wrote = writeV;
            }

            // RR is folded into OnVertex.
            void Survival(LaneCore &) {}

            // Bump count on lanes that wrote a vertex this step.
            void PostVertex(LaneCore &, const Event &)
            {
                mL.v = select(m_wrote, mL.v + Int32P(1), mL.v);
                m_wrote = MaskP(false);
            }

            EyeLanes &Tail() { return mL; }
            void SetTail(const EyeLanes &t) { mL = t; }

        private:
            // Inline NEE at the vertex being written (s = 1, t = v+1).
            void NeeInline(const SamplerSource &src, LaneCore &core,
                           const Event &ev, const MaskP &neeMask,
                           const MaskP &hitMask, const MaskP &mediumEvent,
                           const Point3fP &pNew, const Vector3fP &wo,
                           const FloatP &Ans, const FloatP &B,
                           const FloatP &gPrev)
            {
                if (!any(neeMask) || m_c.nLights == 0)
                    return;
                const MaskP base = neeMask;

                const VertexP evx = MakeVertex(ev, base, wo);
                const MaskP recvHasN = RecvHasNormal(hitMask, ev.bsdf);
                const UInt32P seed = src.seed, sidx = src.sidx;
                const int neeBase =
                    NeeBaseI(LightOriginBaseI(m_c.eyeDepth), m_c.lightDepth);
                const Int32P ei = mL.v; // eye vertex index; t = v + 1
                const UInt32P nd = NeeDim(neeBase, ei);

                ForEachNeeLight(
                    m_c, src, base,
                    [&](uint32_t s) {
                        return NeeAllDim(ei, m_c.lsD->TaskCount(), s);
                    },
                    NeeOneDims{nd, nd + UInt32P(1u), nd + UInt32P(3u)},
                    [&](const auto &light, const UInt32P &lightIdx,
                        const UInt32P &shadowKey, const FloatP &infF,
                        const FloatP &pSel, const Point2fP &uPos,
                        const FloatP &uComp, const MaskP &)
                    {
                        const LiSample li =
                            SampleLi(core.sw, light, infF, pNew, ev.dg.n,
                                     recvHasN, pSel, uPos, uComp, base);
                        const FloatP invD2l =
                            invp(li.dist * li.dist);
                        const ShadowRng rng{seed, sidx, ei + Int32P(1),
                                            Int32P(0), shadowKey, SHADOW_SALT};
                        const DirectEval de = ShadeDirect(
                            m_c.shadow, evx, core.sw, li, rng,
                            [&](const Vector3fP &wiL)
                            {
                                return select(
                                    mediumEvent, core.medium,
                                    select(hitMask,
                                           SwapMedium(ev.hit, wiL), core.medium));
                            });
                        const MaskP cont = de.ok;
                        if (!any(cont))
                            return;
                        const BSDFEvalP &ef = de.ev;
                        const FloatP ecosi =
                            select(mediumEvent, FloatP(1.f),
                                   abs(dot(li.wi, ev.dg.ng)));
                        const SWCSpectrumP Lc = core.beta * ef.f * li.Le *
                                                de.Tr * invp(li.pdfL);

                        const FloatP cosLraw = dot(-li.wi, li.n);
                        const FloatP cosL = select(cosLraw > FloatP(0.f), cosLraw,
                                                   FloatP(0.f));
                        const FloatP area = enoki::gather<FloatP>(
                            m_c.areaByLightIdx.data(), lightIdx, cont);
                        const FloatP pLP = enoki::gather<FloatP>(
                            m_c.lsP->pSel.data(), lightIdx, cont);
                        const MaskP delta = IsDeltaLight(m_c, lightIdx, cont);
                        // Directional emission density toward the receiver.
                        const FloatP dirPdf =
                            light->Pdf_LeDir(-li.wi, cont && delta);
                        NeeArea n;
                        // Delta light so pE0=0 (no area to sample from the eye side),
                        // pD0=li.pdfL (Dirac coefficient), pL0=pLP (no /area).
                        n.pE0 = select(delta, FloatP(0.f),
                                       ef.pdf * cosL * invD2l);
                        n.pD0 = select(delta, li.pdfL,
                                       ConvertDensity(pNew, li.pdfL, li.p, li.n));
                        n.pL0 = select(delta, pLP, pLP * invp(area));
                        n.pL1 = select(delta, dirPdf * ecosi * invD2l,
                                       (cosL * INVPI) * ecosi * invD2l);
                        n.pL2 = ef.pdfRev * gPrev;
                        const FloatP w = WeightNee(m_c, Ans, B, n);
                        AddToSample(m_tbl->L.data(), mL.slot, Lc * w, cont);
                    });
            }

            const WalkCtx &m_c;
            PathStore *m_ps;
            SampleTable *m_tbl;
            EyeLanes mL;
            MaskP m_mediumEvent = MaskP(false);
            MaskP m_wrote = MaskP(false);
            BSDFSampleP m_sample;
            FloatP m_urr = FloatP(0.f);
        };

        // Light store walker.
        class BidirLightConsumer
        {
        public:
            using Lanes = LightLanes;

            BidirLightConsumer(const WalkCtx &c, PathStore *ps, SampleTable *tbl,
                               Film *film)
                : m_c(c), m_ps(ps), m_tbl(tbl), m_film(film)
            {
                mL = LightLanes::Fresh();
                mL.core.alive = MaskP(false);
            }

            Int32P Bounce(const LaneCore &) const { return mL.v; }
            // depthBase = K * (1 + lpSlot), K = MAX_DEPTH + 1.
            Int32P DepthBase(const LaneCore &) const
            {
                const Int32P K(int(MAX_DEPTH) + 1);
                return K * (Int32P(1) + Int32P(mL.lpSlot));
            }

            // Light subpaths accumulate no s = 0 emission.
            void OnPassThrough(LaneCore &, const HitP &, const MaskP &) {}

            void OnEvent(LaneCore &core, const Event &ev)
            {
                m_mediumEvent = ev.scatter;
                core.alive &= !(core.alive && ev.escape);
                // No vertex.
                core.alive &= ev.surface || ev.scatter;
            }

            // Build the emitter origin and set up first ray.
            MaskP BuildOrigin(const MaskP &fill, const SamplerSource &src,
                              uint32_t slot,
                              const LightPtr &selLight, const UInt32P &selIdx,
                              const FloatP &selPdf)
            {
                const MaskP la = fill && (m_c.nLights > 0) &&
                                 (m_c.lightDepth > 0);
                if (!any(la))
                    return MaskP(false);

                const UInt32P lo = mL.loBase;
                const Point2fP uPos = src.Get2D(lo + UInt32P(1u));
                const FloatP uComp0 = src.Get1D(lo + UInt32P(3u));
                const Point2fP uDir = src.Get2D(lo + UInt32P(4u));

                const LightOriginSample os =
                    SampleLightOrigin(m_c, selLight, selIdx, mL.core.sw, uPos,
                                      uComp0, uDir, la);
                const DifferentialGeometryP &edg = os.dg;
                const Vector3fP &nVec = os.nVec;
                const Vector3fP wi0 = os.wi;
                const FloatP pdfArea = os.pdfArea;
                const FloatP pdfDir = os.pdfDir;
                const SWCSpectrumP Le = os.Le;
                const MaskP delta = os.delta;
                const MaskP ok = os.ok;

                // BDPT origin flux: pdfArea is the Dirac coefficient 1.
                const FloatP aF0 = selPdf * pdfArea;
                const FloatP invPdf = invp(pdfDir);
                const FloatP cos0 = abs(dot(wi0, edg.n));
                // Intensity profile (falloff in s0.f), no cosine.
                const SWCSpectrumP f0 =
                    select(delta, os.f * invPdf, SWCSpectrumP(cos0 * invPdf));
                const FloatP cosi0 = abs(dot(nVec, edg.ng));
                // zero => gPrev[1] = 0 and pRev[0] = 0 (s=0 excluded).
                const FloatP coso0 =
                    select(delta, FloatP(0.f), abs(dot(wi0, edg.ng)));

                // Write origin vertex 0.
                VertexGeomP g;
                g.p = edg.p;
                g.n = edg.n;
                g.ng = edg.ng;
                g.wb = nVec;
                g.dp_du = edg.dp_du;
                g.dp_dv = edg.dp_dv;
                g.dp_ds = edg.dp_ds;
                g.dp_dt = edg.dp_dt;
                g.uv = Point2fP(edg.uv_u, edg.uv_v);
                g.flux = select(ok, Le * invp(aF0), SWCSpectrumP(0.f));
                g.k = FloatP(0.f);
                g.footprint = FloatP(0.f);
                g.xformSlot = UInt32P(0u); // emitter origin identity slot
                g.matID = UInt32P(0u); // origin BSDF is the emitter
                // Origin medium.
                const UInt32P med = enoki::gather<UInt32P>(
                    m_c.lightMedium.data(), selIdx, fill);
                g.medID = UInt32P(LUX2_MEDIUM_CLEAR);
                g.medFront = med;
                g.medBack = med;
                const UInt32P rec0 = RecIdx(*m_ps, mL.path, Int32P(0), ok);
                StoreGeom(m_ps->arena->geomWords.data(), g, rec0, ok);

                // Origin record {A, B, gPrev, bits}.
                const float k = m_c.cfg.misPower;
                VertexMisP mv;
                mv.A = select(ok, invp(pw(aF0, k)), FloatP(0.f));
                mv.B = FloatP(0.f);
                mv.gPrev = FloatP(0.f);
                mv.bits = UInt32P(0u);
                StoreMis(m_ps->arena->misWords.data(), mv, rec0, ok);

                // Seed the recursion.
                mL.misAns = select(ok, mv.A, mL.misAns);

                // Record the selected light index.
                {
                    uint32_t okA[PACKET_WIDTH], idxA[PACKET_WIDTH], pathA[PACKET_WIDTH];
                    enoki::store_unaligned(okA, select(ok, FloatP(1.f), FloatP(0.f)));
                    enoki::store_unaligned(idxA, selIdx);
                    enoki::store_unaligned(pathA, mL.path);
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        if (okA[i])
                            m_ps->lightIdx[pathA[i]] = idxA[i];
                }

                // First ray out of the emitter.
                mL.core.o = select(fill, edg.p, mL.core.o);
                mL.core.d = select(fill, wi0, mL.core.d);
                mL.core.mint = FloatP(EPS_RAY);
                mL.core.maxt = FloatP(INF_F);
                mL.core.time = FloatP(0.f);
                mL.core.medium = select(fill, med, mL.core.medium);
                mL.core.beta = select(ok, g.flux * f0, mL.core.beta);
                mL.core.alive = select(fill, ok, mL.core.alive);

                mL.v = select(fill, select(ok, Int32P(1), Int32P(0)), mL.v);
                mL.prevPdf = select(ok, pdfDir, mL.prevPdf);
                mL.prevCosi = select(ok, coso0, mL.prevCosi);
                mL.prevP = select(ok, edg.p, mL.prevP);
                mL.prevN = select(ok, edg.n, mL.prevN);
                return ok;
            }

            void OnVertex(const SamplerSource &src, LaneCore &core, const Event &ev)
            {
                MaskP &alive = core.alive;
                const MaskP mediumEvent = m_mediumEvent;
                const MaskP hitMask = ev.surface;
                const Vector3fP wi = -core.d; // back toward the light
                const MaskP validVtx = (hitMask | mediumEvent) && alive;
                if (!any(validVtx))
                    return;

                alive &= !(validVtx && mL.v >= Int32P(m_c.lightDepth));
                const MaskP writeV = validVtx && alive;
                if (!any(writeV))
                    return;

                const Point3fP pNew = ev.hit.p;
                const Vector3fP dv = pNew - mL.prevP;
                const FloatP d2 = dot(dv, dv);
                const FloatP invD2 = invp(d2);
                const FloatP cB = select(mediumEvent, FloatP(1.f),
                                         abs(dot(wi, ev.dg.ng))); // v.cosi
                // gPrev[v] = cos_out(v-1) / dist(v-1, v).
                const FloatP gPrev = mL.prevCosi * invD2;

                // Write vertex.
                VertexGeomP g = BuildGeom(ev, writeV, core.beta);
                g.wb = wi;
                g.medID = select(mediumEvent, core.medium, UInt32P(LUX2_MEDIUM_CLEAR));
                g.medFront = select(mediumEvent, core.medium, ev.hit.mediumFrontID);
                g.medBack = select(mediumEvent, core.medium, ev.hit.mediumBackID);
                const UInt32P rec = RecIdx(*m_ps, mL.path, mL.v, writeV);
                StoreGeom(m_ps->arena->geomWords.data(), g, rec, writeV);

                // directPdf1 at vertex 1: direct sampling of light[0] from vertex 1.
                const MaskP v1 = writeV && eq(mL.v, Int32P(1));
                FloatP directPdf1(0.f);
                if (any(v1))
                    directPdf1 = PatchDirectPdf1(src, ev, v1);

                const MaskP sampleV =
                    writeV && ((mL.v + Int32P(1)) < Int32P(m_c.lightDepth));

                const VertexP vtx = MakeVertex(ev, sampleV, wi);

                // LightBounce(loBase, s) with s == mL.v: loBase + 6 + (v-1)*4.
                const UInt32P dim =
                    mL.loBase + UInt32P(6u) +
                    (UInt32P(mL.v) - UInt32P(1u)) * UInt32P(4u);
                const Point2fP u2bsdf = src.Get2D(dim);
                const FloatP ucomp = src.Get1D(dim + UInt32P(2u));
                m_urr = src.Get1D(dim + UInt32P(3u));

                SampleVertex(vtx, core.sw, u2bsdf.x(), u2bsdf.y(), ucomp, &m_sample,
                             sampleV, TransportMode::Importance);
                const MaskP specular =
                    hitMask && has_flag(m_sample.sampledType, BSDFType::Specular);
                const MaskP sampOk = sampleV && (m_sample.pdf > FloatP(0.f));

                BSDFEvalP ev2 = ZeroEval();
                EvalVertex(vtx, core.sw, m_sample.wi, &ev2,
                           sampleV && !specular, TransportMode::Importance);

                const FloatP pdf = m_sample.pdf;
                const FloatP pdfR = select(specular, m_sample.pdf, ev2.pdfRev);
                const FloatP cN = select(mediumEvent, FloatP(1.f),
                                         abs(dot(m_sample.wi, ev.dg.ng))); // v.coso

                const FloatP f = m_sample.f;
                const MaskP specNow = sampleV && specular;

                // O(1) MIS recursion step.
                const float k = m_c.cfg.misPower;
                const FloatP pFwd = mL.prevPdf * cB * invD2;
                const FloatP revPrev =
                    select(sampOk, pdfR * mL.prevCosi * invD2, FloatP(0.f));
                const FloatP f1 =
                    select(v1, pw(directPdf1, k) * mL.misAns, FloatP(1.f));
                FloatP Ans, B;
                MisStep<LightLanes>::Run(m_c, mL, writeV, pFwd, specNow, revPrev,
                                         f1, &Ans, &B);

                // Store the vertex MIS record {A, B, gPrev, bits}.
                VertexMisP mv;
                mv.A = Ans;
                mv.B = B;
                mv.gPrev = gPrev;
                mv.bits = select(specNow, UInt32P(1u), UInt32P(0u));
                StoreMis(m_ps->arena->misWords.data(), mv, rec, writeV);

                // Light vertex -> camera (t = 1, s = v+1). The origin vertex
                // (v == 0) is handled by camera NEE.
                LightVertexToCamera(src, core, ev, writeV && (mL.v >= Int32P(1)),
                                    vtx, core.beta, Ans, B, gPrev);

                const FloatP rr = min(FloatP(1.f), max(m_c.lightRR, f));

                // Russian roulette uses light.rr (forward).
                const MaskP rrActive = sampleV && ((mL.v + Int32P(1)) > Int32P(RR_START));
                alive &= !(sampleV && !(m_sample.pdf > FloatP(0.f)));
                SWCSpectrumP newBeta = core.beta * f;
                RussianRoulette(newBeta, alive, rrActive, rr, m_urr);
                core.beta = newBeta;
                // A vertex written at the depth limit has no continuation!
                alive &= !(writeV && !sampleV);

                SpawnContinuation(core, ev, m_sample.wi, m_c.hasMedia);

                mL.prevPdf = select(writeV, pdf, mL.prevPdf);
                mL.prevCosi = select(writeV, cN, mL.prevCosi);
                mL.prevP = select(writeV, pNew, mL.prevP);
                mL.prevN = select(writeV, ev.dg.n, mL.prevN);
                m_wrote = writeV;
            }

            void Survival(LaneCore &) {}

            void PostVertex(LaneCore &, const Event &)
            {
                mL.v = select(m_wrote, mL.v + Int32P(1), mL.v);
                m_wrote = MaskP(false);
            }

            LightLanes &Tail() { return mL; }
            void SetTail(const LightLanes &t) { mL = t; }

        private:
            // Light vertex -> camera (t = 1, s = v+1).
            void LightVertexToCamera(const SamplerSource &src, LaneCore &core,
                                     const Event &ev, const MaskP &gate,
                                     const VertexP &vtx,
                                     const SWCSpectrumP &flux, const FloatP &Ans,
                                     const FloatP &B, const FloatP &gPrev)
            {
                if (!any(gate))
                    return;
                const UInt32P sample = mL.sample;
                const Point3fP E0 = LoadCamOrigin(*m_tbl, sample, gate);
                const Vector3fP dRaw = vtx.p - E0;
                const FloatP d2 = dot(dRaw, dRaw);
                const Vector3fP ewi = dRaw * enoki::sqrt(invp(d2));
                const Vector3fP lwi = -ewi;

                FloatP px(0.f), py(0.f), We(0.f), cosCam(0.f);
                const MaskP inView = m_c.camera->Project(ewi, &px, &py, &We,
                                                         &cosCam, gate, E0);
                if (!any(inView))
                    return;

                BSDFEvalP lf = ZeroEval();
                FloatP lcosV(0.f);
                EvalVertex(vtx, core.sw, lwi, &lf, &lcosV, inView,
                           TransportMode::Importance);

                const SWCSpectrumP Lc0 = flux * lf.f * We;
                const MaskP pre = inView && (d2 > FloatP(EPS_DENOM)) &&
                                  (Lc0 > SWCSpectrumP(0.f));
                if (!any(pre))
                    return;
                const FloatP dist = enoki::sqrt(d2);
                const FloatP tmax = ShortenForEmitter(dist);
                const ShadowRng rng{src.seed, src.sidx, Int32P(0), Int32P(0),
                                    ConnKey(mL.lpSlot, Int32P(1),
                                            mL.v + Int32P(1)),
                                    BDPT_CONN_SALT};
                const Occlusion oc = Occlude(m_c.shadow, E0, ewi,
                                             m_c.cameraMediumID, tmax, core.sw,
                                             rng, pre);
                const MaskP cont = oc.ok && (tmax > FloatP(0.f));
                if (!any(cont))
                    return;
                const SWCSpectrumP Lc = Lc0 * invp(d2) * oc.Tr;

                const FloatP invD2c = invp(d2);
                const FloatP lcoso =
                    select(vtx.isMedium, FloatP(1.f), abs(dot(lwi, vtx.dg.ng)));
                const FloatP pE_m = We * lcoso * invD2c;
                const FloatP pE_mm1 = lf.pdf * gPrev;
                const FloatP w = WeightLightCam(m_c, Ans, B, pE_m, pE_mm1);
                m_film->SplatLight(px, py, Lc * w, core.sw, cont);
            }

            // directPdf1 = area-measure density of light[0] seen from vertex 1.
            FloatP PatchDirectPdf1(const SamplerSource &, const Event &ev,
                                   const MaskP &v1)
            {
                // Origin position/normal and the selected light index.
                const EmitVertexData o =
                    LoadEmitVertex(*m_ps, mL.path, Int32P(0), v1);
                const uint32_t *lid = m_ps->lightIdx.data();
                UInt32P selIdx(PACKET_WIDTH, 0u);
                {
                    uint32_t pathA[PACKET_WIDTH], idxA[PACKET_WIDTH];
                    enoki::store_unaligned(pathA, mL.path);
                    const unsigned v1Bits = LaneBits(v1);
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        idxA[i] = ((v1Bits >> i) & 1u) ? lid[pathA[i]] : 0u;
                    selIdx = enoki::load_unaligned<UInt32P>(idxA);
                }
                const LightPtr selLight =
                    enoki::gather<LightPtr>(m_c.lightPtrs.data(), selIdx, v1);
                const FloatP pD = enoki::gather<FloatP>(m_c.lsD->pSel.data(), selIdx,
                                                        v1);
                // Vertex 1 may be a scatter so its normal is ev.dg.n
                const MaskP recvHasN = RecvHasNormal(ev.surface, ev.bsdf);
                const FloatP pdfSolid =
                    selLight->Pdf_L(ev.hit.p, ev.dg.n, o.p, o.dg.n, recvHasN,
                                    v1) * pD;
                const FloatP areaD =
                    ConvertDensity(ev.hit.p, pdfSolid, o.p, o.dg.ng);
                // Delta f1 = pw(pD,k) * A[0] = (pD/pLP)^k.
                const MaskP delta = IsDeltaLight(m_c, selIdx, v1);
                return select(delta, pD, areaD);
            }

            const WalkCtx &m_c;
            PathStore *m_ps;
            SampleTable *m_tbl;
            Film *m_film;
            LightLanes mL;
            MaskP m_mediumEvent = MaskP(false);
            MaskP m_wrote = MaskP(false);
            BSDFSampleP m_sample;
            FloatP m_urr = FloatP(0.f);
        };

    } // namespace wf
} // namespace lux2

#endif // LUX2_INTEGRATORS_CONSUMERS_BIDIRECTIONAL_CONSUMER_H
