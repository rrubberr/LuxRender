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

#ifndef LUX2_INTEGRATORS_CONSUMERS_SPPM_CONSUMER_H
#define LUX2_INTEGRATORS_CONSUMERS_SPPM_CONSUMER_H

#include "integrators/consumers/path_consumer.h"
#include "integrators/sppm/sppm_types.h"
#include "integrators/wavefront/lane/light_pick.h"

#include "core/bsdfptr_table.h"
#include "core/color/color.h"

#include <cstring>

namespace lux2
{
    namespace sppm
    {
        // Lane wise merge of two samples produced under different type masks.
        inline BSDFSampleP MergeSample(const MaskP &useA, const BSDFSampleP &a,
                                       const BSDFSampleP &b)
        {
            BSDFSampleP r;
            r.wi = select(useA, a.wi, b.wi);
            r.f = select(useA, a.f, b.f);
            r.pdf = select(useA, a.pdf, b.pdf);
            r.eta = select(useA, a.eta, b.eta);
            r.sampledType = select(useA, a.sampledType, b.sampledType);
            r.specular = select(useA, a.specular, b.specular);
            return r;
        }

        // ------------------------------------------------------------------
        // Eye walker
        // ------------------------------------------------------------------
        struct EyeHooks
        {
            const Params *prm = nullptr;
            // Crop window: film coords -> crop pixel index.
            int32_t xStart = 0, yStart = 0;
            uint32_t xCount = 0, hCount = 0;
            uint32_t *aux = nullptr;      // Arena::aux
            uint32_t *gridByPx = nullptr; // Arena::gridByPx
        };

        class SppmEyeConsumer : public PathConsumer
        {
        public:
            SppmEyeConsumer(const TileCtx &c, const PathConfig &cfg,
                            const EyeHooks &h)
                : PathConsumer(c, cfg), m_h(h)
            {
            }

            // TODO: surface vertices only (no media support)!
            // TODO: lanes with a stored lobe record a hitpoint and continue
            //       through specular lobes only!
            // TODO: glossy-only lanes continue with all lobes unless storeGlossy!
            void OnVertex(const SamplerSource &src, LaneCore &core,
                          const Event &ev)
            {
                SWCSpectrumP &L = mL.L;
                SWCSpectrumP &throughput = core.beta;
                MaskP &alive = core.alive;
                const Int32P &depth = mL.depth;
                const Int32P &bounce = mL.bounce;
                const SpectrumWavelengthsP &sw = core.sw;

                const MaskP hitMask = ev.surface;
                if (!any(hitMask))
                    return;
                const HitP &hit = ev.hit;
                const Vector3fP wo = -core.d;

                VertexP vtx;
                vtx.valid = hitMask;
                vtx.isMedium = MaskP(false);
                vtx.p = hit.p;
                vtx.dg = ev.dg;
                vtx.wo = wo;
                vtx.k = ev.k;
                vtx.bsdf = ev.bsdf;
                vtx.med = ev.med;

                alive &= !(hitMask && depth >= Int32P(m_cfg.maxDepth));
                const MaskP vtxAlive = hitMask && alive;
                if (!any(vtxAlive))
                    return;

                // Classify lobes.
                const UInt32P bflags = ev.bsdf->flags();
                const MaskP hasDiffuse =
                    vtxAlive &&
                    has_flag(bflags, BSDFType::Diffuse);
                const MaskP hasGlossy =
                    vtxAlive && has_flag(bflags, BSDFType::Glossy);
                const MaskP store =
                    hasDiffuse || (hasGlossy && MaskP(m_h.prm->storeGlossy));

                // NEE.
                if (m_cfg.NEE && m_c.nLights > 0)
                {
                    const uint32_t nT = m_c.lsD->TaskCount();
                    const DimsT dims = Dims();
                    ForEachNeeLight(
                        m_c, src, vtxAlive,
                        [&](uint32_t s)
                        {
                            return NEE_ALL_DIM +
                                   (UInt32P(bounce) * UInt32P(nT) +
                                    UInt32P(s)) *
                                       UInt32P(2u);
                        },
                        NeeOneDims{dims.sel, dims.pos, dims.comp},
                        [&](const auto &light, const UInt32P &,
                            const UInt32P &shadowKey, const FloatP &infF,
                            const FloatP &pSel, const Point2fP &u2,
                            const FloatP &uc, const MaskP &la)
                        {
                            const LiSample li = SampleLi(
                                sw, light, infF, vtx.p, vtx.dg.n,
                                RecvHasNormal(hitMask, ev.bsdf), pSel, u2, uc,
                                la);
                            const ShadowRng rng{core.seed, core.sampleIdx,
                                                bounce, depth, shadowKey,
                                                SHADOW_SALT};
                            const DirectEval de = ShadeDirect(
                                m_c.shadow, vtx, sw, li, rng,
                                [&](const Vector3fP &wiL)
                                { return SwapMedium(hit, wiL); });
                            if (!any(de.ok))
                                return;
                            L = L + select(de.ok,
                                           throughput * li.Le * de.ev.f *
                                               de.Tr /
                                               max(li.pdfL,
                                                   FloatP(EPS_DENOM)),
                                           SWCSpectrumP(0.f));
                        });
                }

                // Record hitpoints.
                const MaskP rec = store && alive;
                if (any(rec))
                    WriteHitpoint(core, ev, rec);

                // Continuation.
                const DimsT dims = Dims();
                const Point2fP u2 = src.Get2D(dims.base);
                const FloatP ucomp = src.Get1D(dims.base + UInt32P(1u));
                m_urr = src.Get1D(dims.base + UInt32P(2u));

                BSDFSampleP sSpec, sAll;
                const MaskP mSpec = vtxAlive && store;
                const MaskP mAll = vtxAlive && !store;
                // Each call gets its own sample and the results are merged.
                sSpec.wi = sAll.wi = Vector3fP(0.f);
                sSpec.f = sAll.f = SWCSpectrumP(0.f);
                sSpec.pdf = sAll.pdf = FloatP(0.f);
                sSpec.eta = sAll.eta = FloatP(1.f);
                sSpec.sampledType = sAll.sampledType = UInt32P(0u);
                sSpec.specular = sAll.specular = MaskP(false);
                if (any(mSpec))
                    SampleVertex(vtx, sw, u2.x(), u2.y(), ucomp, &sSpec, mSpec,
                                 TransportMode::Radiance,
                                 uint32_t(BSDFType::Specular));
                if (any(mAll))
                    SampleVertex(vtx, sw, u2.x(), u2.y(), ucomp, &sAll, mAll);
                m_sample = MergeSample(mSpec, sSpec, sAll);
                alive &= !(vtxAlive && (m_sample.pdf <= FloatP(0.f)));
            }

        private:
            void WriteHitpoint(const LaneCore &core, const Event &ev,
                               const MaskP &active)
            {
                using namespace wf;
                const Int32P ix = enoki::floor2int<Int32P>(mL.x);
                const Int32P iy = enoki::floor2int<Int32P>(mL.y);
                // Film coords -> crop pixel index; outside lanes drop.
                const MaskP inCrop =
                    active && (ix >= Int32P(m_h.xStart)) &&
                    (iy >= Int32P(m_h.yStart)) &&
                    (ix < Int32P(int32_t(m_h.xStart + m_h.xCount))) &&
                    (iy < Int32P(int32_t(m_h.yStart + m_h.hCount)));
                const MaskP pre = active && inCrop;
                if (!any(pre))
                    return;
                const UInt32P pix =
                    UInt32P(iy - Int32P(m_h.yStart)) * UInt32P(m_h.xCount) +
                    UInt32P(ix - Int32P(m_h.xStart));
                // Store once!
                const UInt32P curId =
                    LoadWord(m_h.gridByPx, RecWord<8>(pix, GW_ID), pre);
                const MaskP m = pre && eq(curId, UInt32P(INVALID_HP));
                if (!any(m))
                    return;

                const Vector3fP wo = -core.d;

                // aux record
                const HitP &h = ev.hit;
                const DifferentialGeometryP &dg = ev.dg;
                auto putV3 = [&](auto tag, const auto &v)
                {
                    StoreField<decltype(tag)>(
                        m_h.aux, Point3fP(v.x(), v.y(), v.z()), pix, m);
                };
                StoreField<HpTag::p>(m_h.aux, h.p, pix, m);
                putV3(HpTag::n{}, dg.n);
                putV3(HpTag::ng{}, dg.ng);
                putV3(HpTag::wo{}, wo);
                putV3(HpTag::dp_du{}, dg.dp_du);
                putV3(HpTag::dp_dv{}, dg.dp_dv);
                putV3(HpTag::dp_ds{}, dg.dp_ds);
                putV3(HpTag::dp_dt{}, dg.dp_dt);
                StoreField<HpTag::uv>(m_h.aux, Point2fP(dg.uv_u, dg.uv_v), pix,
                                      m);
                StoreField<HpTag::beta>(m_h.aux, FloatP(core.beta), pix, m);
                StoreField<HpTag::spare>(m_h.aux, FloatP(0.f), pix, m);
                // Pair field containing matID in the low half, entering in the high half.
                const UInt32P mp =
                    (h.matID & UInt32P(0xFFFFu)) |
                    (select(dg.entering, UInt32P(1u), UInt32P(0u)) << 16u);
                StoreField<HpTag::matID>(m_h.aux, mp, pix, m);

                // grid record containing p, id, ng. The radius word GW_R is patched
                // by CompactAndInitRadius from the tracked R^2.
                auto putW = [&](uint32_t w, const FloatP &v)
                {
                    StoreWord(m_h.gridByPx,
                              enoki::reinterpret_array<UInt32P>(v),
                              RecWord<8>(pix, w), m);
                };
                putW(0, h.p.x());
                putW(1, h.p.y());
                putW(2, h.p.z());
                putW(5, dg.ng.x());
                putW(6, dg.ng.y());
                putW(7, dg.ng.z());
                StoreWord(m_h.gridByPx, pix, RecWord<8>(pix, GW_ID),
                          m); // id last marks the record valid
            }

            EyeHooks m_h;
        };

        // ------------------------------------------------------------------
        // Photon walker
        // ------------------------------------------------------------------
        struct PhotonLanes
        {
            LaneCore core;
            UInt32P photon; // global photon index
            Int32P depth;   // surface scatterings so far
            Int32P bounce;  // RNG counter
        };
        LUX2_BLEND(PhotonLanes, core, photon, depth, bounce)

        struct PhotonHooks
        {
            const Params *prm = nullptr;
            const Grid *grid = nullptr;
            const uint32_t *aux = nullptr;
            // Hitpoint accumulators: one packed record per pixel.
            DepRec *dep = nullptr;
            uint32_t passSeed = 0;
            const BsdfPtrTable *table = nullptr;
        };

        // Batch (hitpoint id, photon direction, flux) so the aux load and
        // BSDF eval run on a full packet).
        struct HitQueue
        {
            static constexpr size_t W = PACKET_WIDTH;
            static constexpr size_t CAP = 3 * PACKET_WIDTH;

            void Push(const UInt32P &id, const Vector3fP &wi,
                      const SWCSpectrumP &phi, const MaskP &m)
            {
                uint32_t *pi = id_ + n;
                float *pwx = wx_ + n, *pwy = wy_ + n, *pwz = wz_ + n,
                      *pp = phi_ + n;
                const size_t c = enoki::compress(pi, id, m);
                enoki::compress(pwx, wi.x(), m);
                enoki::compress(pwy, wi.y(), m);
                enoki::compress(pwz, wi.z(), m);
                enoki::compress(pp, phi, m);
                n += c;
            }

            // All hits in a block belong to one photon, so wi/phi are
            // broadcast scalars.
            void PushRun(const MaskP &m, const UInt32P &ids, float wx,
                         float wy, float wz, float phi)
            {
                uint32_t *pi = id_ + n;
                const size_t c = enoki::compress(pi, ids, m);
                for (size_t k = 0; k < c; ++k)
                {
                    wx_[n + k] = wx;
                    wy_[n + k] = wy;
                    wz_[n + k] = wz;
                    phi_[n + k] = phi;
                }
                n += c;
            }

            bool Full() const { return n >= W; }
            size_t Size() const { return n; }

            struct Batch
            {
                UInt32P id;
                Vector3fP wi;
                SWCSpectrumP phi;
                MaskP ok;
            };

            // Load the first `take` entries into packet registers and compact
            // the remainder to the front.
            Batch Take(size_t take)
            {
                const MaskP real =
                    enoki::arange<UInt32P>() < UInt32P(uint32_t(take));
                Batch b;
                b.id = enoki::load_unaligned<UInt32P>(id_);
                b.wi = Vector3fP(enoki::load_unaligned<FloatP>(wx_),
                                 enoki::load_unaligned<FloatP>(wy_),
                                 enoki::load_unaligned<FloatP>(wz_));
                b.phi = SWCSpectrumP(enoki::load_unaligned<FloatP>(phi_));
                b.ok = real;
                const size_t rem = n - take;
                std::memmove(id_, id_ + take, rem * sizeof(uint32_t));
                std::memmove(wx_, wx_ + take, rem * sizeof(float));
                std::memmove(wy_, wy_ + take, rem * sizeof(float));
                std::memmove(wz_, wz_ + take, rem * sizeof(float));
                std::memmove(phi_, phi_ + take, rem * sizeof(float));
                n = rem;
                return b;
            }

        private:
            alignas(64) uint32_t id_[CAP];
            alignas(64) float wx_[CAP], wy_[CAP], wz_[CAP], phi_[CAP];
            size_t n = 0;
        };

        class PhotonConsumer
        {
        public:
            using Lanes = PhotonLanes;

            PhotonConsumer(const TileCtx &c, const PhotonHooks &h,
                           const SpectrumWavelengthsP &passSw)
                : m_c(c), m_h(h)
            {
                mL.core.alive = MaskP(false);
                mL.core.sw = passSw;
                m_sw = passSw; // constant along the photon path
                // sw is fixed for the consumer's lifetime.
                const XYZColorP cie = SWCToXYZ(SWCSpectrumP(1.f), passSw);
                m_cieX = cie[0];
                m_cieY = cie[1];
                m_cieZ = cie[2];
                mL.core.beta = SWCSpectrumP(0.f);
                mL.core.medium = UInt32P(LUX2_MEDIUM_CLEAR);
                mL.core.o = Point3fP(0.f);
                mL.core.d = Vector3fP(0.f, 0.f, 1.f);
                mL.core.mint = FloatP(EPS_RAY);
                mL.core.maxt = FloatP(INF_F);
                mL.core.time = FloatP(0.f);
                mL.core.seed = UInt32P(h.passSeed);
                mL.core.sampleIdx = UInt32P(0u);
                mL.photon = UInt32P(0u);
                mL.depth = Int32P(0);
                mL.bounce = Int32P(0);
            }

            PhotonLanes &Tail() { return mL; }

            // Shade the last partial packet of a photon chunk.
            void FlushDeposits()
            {
                if (m_q.Size())
                    Shade(m_q.Take(m_q.Size()));
            }

            Int32P Bounce(const LaneCore &) const { return mL.bounce; }
            Int32P DepthBase(const LaneCore &) const { return mL.depth; }
            void OnPassThrough(LaneCore &, const HitP &, const MaskP &) {}
            void OnEvent(LaneCore &core, const Event &ev)
            {
                core.alive &= !(core.alive && (ev.escape || ev.absorbed));
            }

            // Emit a photon into each dead lane in `fill`.
            void Spawn(const MaskP &fill, const UInt32P &photonIdx,
                       const Sampler &sampler)
            {
                if (!any(fill))
                    return;
                mL.core.sampleIdx =
                    select(fill, photonIdx, mL.core.sampleIdx);
                mL.photon = select(fill, photonIdx, mL.photon);
                const SamplerSource src{sampler, mL.core.seed,
                                        mL.core.sampleIdx};

                const MaskP la = fill && MaskP(m_c.nLights > 0);
                const LightOriginPick pick =
                    PickLight(m_c, *m_c.lsP, 0u, src.Get1D(UInt32P(0u)), la);
                const Point2fP uPos = src.Get2D(UInt32P(1u));
                const FloatP uComp = src.Get1D(UInt32P(3u));
                const Point2fP uDir = src.Get2D(UInt32P(4u));

                BSDFPtr ebsdf(nullptr);
                DifferentialGeometryP edg;
                FloatP pdfArea(0.f);
                SWCSpectrumP Le(0.f);
                const MaskP okO = pick.light->Sample_Le(
                    mL.core.sw, uPos.x(), uPos.y(), uComp, &ebsdf, &edg,
                    &pdfArea, &Le, la);

                // pdfArea > 0 distinguishes an area emitter.
                const MaskP isArea = okO && (pdfArea > FloatP(0.f));

                // Area direction sampled from the emission BSDF.
                const Vector3fP nVec(edg.n.x(), edg.n.y(), edg.n.z());
                BSDFSampleP s0;
                ebsdf->SampleF(mL.core.sw, nVec, edg, uDir.x(), uDir.y(),
                               FloatP(0.f), &s0, TransportMode::Importance,
                               uint32_t(BSDFType::All), isArea);

                // Point isotropic over the sphere, pdf = 1 / (4*PI).
                const FloatP cosT = FloatP(2.f) * uDir.y() - FloatP(1.f);
                const FloatP sinT =
                    sqrt(max(FloatP(0.f), FloatP(1.f) - cosT * cosT));
                const FloatP phi = FloatP(2.f * PI) * uDir.x();
                const Vector3fP isoDir(sinT * cos(phi), sinT * sin(phi), cosT);
                const FloatP pdfDirIso = FloatP(1.f / (4.f * PI));

                const Vector3fP wi = select(isArea, s0.wi, isoDir);
                const FloatP pdfDir = select(isArea, s0.pdf, pdfDirIso);

                // Flux per photon ==
                //   for area: Le * cos0 / (pSel * pdfArea * pdfDir).
                //   for point: Le / (pSel * pdfDir), Le being radiant intensity.
                // Both integrate to Power()/pSel over the emission measure.
                const FloatP cos0 = abs(dot(s0.wi, edg.n));
                const SWCSpectrumP fluxArea =
                    Le * cos0 *
                    divp(FloatP(1.f), pick.pSel * pdfArea * pdfDir);
                const SWCSpectrumP fluxPoint =
                    Le * divp(FloatP(1.f), pick.pSel * pdfDir);
                const SWCSpectrumP beta = select(isArea, fluxArea, fluxPoint);

                const MaskP ok = ((isArea && (s0.pdf > FloatP(0.f))) ||
                                  (!isArea && okO)) &&
                                 (pick.pSel > FloatP(0.f));

                mL.core.o = select(fill, edg.p, mL.core.o);
                mL.core.d = select(fill, wi, mL.core.d);
                // Photon paths filter at finest mip.
                mL.core.cone.width =
                    select(fill, FloatP(0.f), mL.core.cone.width);
                mL.core.cone.spread =
                    select(fill, FloatP(0.f), mL.core.cone.spread);
                mL.core.mint =
                    select(fill, FloatP(EPS_RAY), mL.core.mint);
                mL.core.maxt =
                    select(fill, FloatP(INF_F), mL.core.maxt);
                mL.core.beta = select(ok, beta, mL.core.beta);
                mL.core.alive = select(fill, ok, mL.core.alive);
                mL.depth = select(fill, Int32P(0), mL.depth);
                mL.bounce = select(fill, Int32P(0), mL.bounce);
                // TODO: (SupportsMedia() == false).
            }

            void OnVertex(const SamplerSource &src, LaneCore &core,
                          const Event &ev)
            {
                const MaskP hitMask = ev.surface;
                if (!any(hitMask))
                    return;
                MaskP &alive = core.alive;
                alive &=
                    !(hitMask && mL.depth >= Int32P(m_h.prm->maxPhotonDepth));
                const MaskP vtxAlive = hitMask && alive;
                if (!any(vtxAlive))
                    return;

                const SpectrumWavelengthsP &sw = core.sw;
                const Vector3fP wo = -core.d; // toward previous vertex

                // Deposit energy.
                const UInt32P bflags = ev.bsdf->flags();
                const MaskP stores =
                    vtxAlive && (has_flag(bflags, BSDFType::Diffuse) ||
                                 has_flag(bflags,
                                          BSDFType::Glossy));
                const MaskP allowDirect =
                    MaskP(!m_h.prm->directLightSampling);
                const MaskP dep =
                    stores && ((mL.depth > Int32P(0)) || allowDirect);
                if (any(dep))
                {
                    SppmPhotonTimer tt(&PhotonStats::deposit);
                    Deposit(core, ev, dep);
                }

                // Importance transport.
                VertexP vtx;
                vtx.valid = hitMask;
                vtx.isMedium = MaskP(false);
                vtx.p = ev.hit.p;
                vtx.dg = ev.dg;
                vtx.wo = wo;
                vtx.k = FloatP(0.f);
                vtx.bsdf = ev.bsdf;
                vtx.med = ev.med;

                const UInt32P base =
                    UInt32P(8u) + UInt32P(mL.bounce) * UInt32P(4u);
                const Point2fP u2 = src.Get2D(base);
                const FloatP uc = src.Get1D(base + UInt32P(1u));
                m_urr = src.Get1D(base + UInt32P(2u));
                SampleVertex(vtx, sw, u2.x(), u2.y(), uc, &m_sample, vtxAlive,
                             TransportMode::Importance);
                alive &= !(vtxAlive && (m_sample.pdf <= FloatP(0.f)));
            }

            // Efficiency RR on the sampled spectrum ratio.
            void Survival(LaneCore &core)
            {
                const MaskP rr = core.alive && (mL.depth >= Int32P(3));
                if (!any(rr))
                    return;
                const FloatP q =
                    min(FloatP(1.f), max(m_sample.f, FloatP(0.f)));
                const MaskP kill = rr && (q < m_urr);
                core.beta = select(rr && !kill,
                                   core.beta / max(q, FloatP(EPS_DENOM)),
                                   core.beta);
                core.alive &= !kill;
            }

            void PostVertex(LaneCore &core, const Event &ev)
            {
                const MaskP hitMask = ev.surface;
                core.beta = select(core.alive, core.beta * m_sample.f,
                                   core.beta);
                const Point3fP spawn = OffsetRay(
                    ev.hit.p, ev.hit.ngeo, m_sample.wi, FloatP(EPS_RAY));
                core.o = select(hitMask, spawn, core.o);
                core.d = select(hitMask, m_sample.wi, core.d);
                core.mint =
                    select(hitMask, FloatP(EPS_RAY), core.mint);
                core.maxt =
                    select(hitMask, FloatP(INF_F), core.maxt);
                mL.depth =
                    select(hitMask, mL.depth + Int32P(1), mL.depth);
                mL.bounce =
                    select(hitMask, mL.bounce + Int32P(1), mL.bounce);
            }

        private:
            // Grid query for this vertex then filter candidates and enqueue them
            // as (id, wiPhoton, phi) tuples.
            void Deposit(const LaneCore &core, const Event &ev,
                         const MaskP &dep)
            {
                const Point3fP pp = ev.hit.p;
                const Vector3fP wiPhoton = -core.d; // toward origin
                const SWCSpectrumP phiP = core.beta;
                const float planeTol = m_h.prm->planeTol;

                // Photon direction/flux.
                alignas(64) float wx[SimdLanes], wy[SimdLanes],
                    wz[SimdLanes], ph[SimdLanes];
                enoki::store_unaligned(wx, wiPhoton.x());
                enoki::store_unaligned(wy, wiPhoton.y());
                enoki::store_unaligned(wz, wiPhoton.z());
                enoki::store_unaligned(ph, phiP);

                auto emit = [&](unsigned l, const MaskP &hit,
                                const UInt32P &ids)
                {
                    m_q.PushRun(hit, ids, wx[l], wy[l], wz[l], ph[l]);
                    if (m_q.Full())
                        Shade(m_q.Take(HitQueue::W));
                };
                if (planeTol > 0.f)
                    m_h.grid->template QueryAt<true>(pp, dep, planeTol, emit);
                else
                    m_h.grid->template QueryAt<false>(pp, dep, 0.f, emit);
            }

            // Full packet shading of a batch.
            void Shade(const HitQueue::Batch &b)
            {
                using namespace wf;
                const UInt32P id = b.id;
                const Vector3fP wiPhoton = b.wi;
                const SWCSpectrumP phiP = b.phi;
                const MaskP ok = b.ok;

                // visit covers aux load + BSDF eval + atomics.
                SppmPhotonVisit(__builtin_popcount(LaneBits(ok)));
                SppmPhotonTimer vt(&PhotonStats::visit);

                // One transposed load of the aux.
                alignas(64) wf::recx::VecT hf[wf::HP_WORDS];
                wf::recx::LoadFields<wf::HP_WORDS>(hf, m_h.aux, id, ok);
                VertexP hv;
                hv.valid = ok;
                hv.isMedium = MaskP(false);
                hv.p = wf::recx::V3(hf, HpTag::p::Word);
                const Vector3fP n = wf::recx::V3(hf, HpTag::n::Word);
                const Vector3fP ng = wf::recx::V3(hf, HpTag::ng::Word);
                hv.wo = wf::recx::V3(hf, HpTag::wo::Word);
                hv.dg.p = hv.p;
                hv.dg.n = Normal3fP(n.x(), n.y(), n.z());
                hv.dg.ng = Normal3fP(ng.x(), ng.y(), ng.z());
                // Pair word.
                const UInt32P mw = wf::recx::U(hf, HpTag::matID::Word);
                hv.dg.entering = neq(mw & UInt32P(0x10000u), UInt32P(0u));
                const Point2fP uv = wf::recx::V2(hf, HpTag::uv::Word);
                hv.dg.uv_u = uv.x();
                hv.dg.uv_v = uv.y();
                hv.dg.dp_du = wf::recx::V3(hf, HpTag::dp_du::Word);
                hv.dg.dp_dv = wf::recx::V3(hf, HpTag::dp_dv::Word);
                hv.dg.dp_ds = wf::recx::V3(hf, HpTag::dp_ds::Word);
                hv.dg.dp_dt = wf::recx::V3(hf, HpTag::dp_dt::Word);
                hv.k = FloatP(0.f);
                hv.bsdf = m_h.table->Gather(mw & UInt32P(0xFFFFu), ok);
                hv.med = MediumPtr(nullptr);

                const FloatP betaH = wf::recx::F(hf, HpTag::beta::Word);

                BSDFEvalP ev2;
                FloatP cosT;
                // Eval.f includes |cos(theta_i)| for the photon direction.
                EvalVertex(hv, m_sw, wiPhoton, &ev2, &cosT, ok,
                           TransportMode::Radiance);
                const MaskP cosOk = ok && (cosT > FloatP(1e-6f));
                // Scalar spectrum factor.
                const SWCSpectrumP s =
                    select(cosOk, phiP * (ev2.f / cosT) * betaH,
                           SWCSpectrumP(0.f));

                // Accumulate into one packed record/pixel.
                DepRec *dep = m_h.dep;
                alignas(64) float xa[SimdLanes], ya[SimdLanes],
                    za[SimdLanes];
                alignas(64) uint32_t idA[SimdLanes], mA[SimdLanes];
                enoki::store_unaligned(xa, m_cieX * s);
                enoki::store_unaligned(ya, m_cieY * s);
                enoki::store_unaligned(za, m_cieZ * s);
                enoki::store_unaligned(idA, id);
                enoki::store_unaligned(
                    mA, select(cosOk, UInt32P(1u), UInt32P(0u)));
                SppmPhotonTimer at(&PhotonStats::atomics);
                for (size_t i = 0; i < SimdLanes; ++i)
                {
                    if (!mA[i])
                        continue;
                    DepRec &d = dep[idA[i]];
                    AddDeposit(d, xa[i], ya[i], za[i]);
                }
            }

            const TileCtx &m_c;
            PhotonHooks m_h;
            PhotonLanes mL;
            BSDFSampleP m_sample;
            FloatP m_urr = FloatP(0.f);
            // CIE weight.
            FloatP m_cieX, m_cieY, m_cieZ;
            // Pass wavelength (constant) + pending deposit batch.
            SpectrumWavelengthsP m_sw;
            HitQueue m_q;
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_CONSUMERS_SPPM_CONSUMER_H
