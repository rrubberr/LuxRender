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
#include "integrators/debug/integrator_debug.h"
#include "integrators/sppm/sppm_logs.h"
#include "integrators/sppm/sppm_types.h"
#include "integrators/wavefront/lane/light_pick.h"

#include "core/bsdfptr_table.h"
#include "core/color/color.h"

#include <algorithm>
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
            // This worker's append targets.
            RecordPool *poolS = nullptr, *poolV = nullptr;
            RecordLog *logS = nullptr, *logV = nullptr;
            VBox *boxS = nullptr, *boxV = nullptr;
#ifdef LUX2_SPPM_DEBUG
            SppmDiagLocal *diag = nullptr;
            float diagThreshold = 0.f;
            uint32_t pass = 0;
#endif
        };

        // A/B switch for equiangular (light importance) sampling of the
        // scatter distance in participating media.
        constexpr bool kEquiangular = true;

        // Lets ForEachNeeLight draw from a private RNG stream.
        struct RngSource
        {
            RNGP *rng;
            MaskP m;
            FloatP Get1D(const UInt32P &) const { return rng->NextFloat(m); }
            Point2fP Get2D(const UInt32P &) const
            {
                const FloatP a = rng->NextFloat(m);
                const FloatP b = rng->NextFloat(m);
                return Point2fP(a, b);
            }
        };

        class SppmEyeConsumer : public PathConsumer
        {
        public:
            SppmEyeConsumer(const TileCtx &c, const PathConfig &cfg,
                            const EyeHooks &h)
                : PathConsumer(c, cfg), m_h(h)
            {
            }

            // Equiangular direct light at a medium segment.
            void OnMediumSegment(const LaneCore &core, const Point3fP &o,
                                 const Vector3fP &d, const FloatP &tMin,
                                 const FloatP &tEnd, const UInt32P &medID,
                                 const MediumPtr &med, const Int32P &bounce,
                                 const Int32P &depth, const MaskP &inMed)
            {
                if (!kEquiangular || !m_cfg.NEE || !m_c.hasMedia)
                    return;
                const MaskP gate = inMed && (mL.depth < Int32P(m_cfg.maxDepth));
                if (!any(gate))
                    return;

                const SpectrumWavelengthsP &sw = core.sw;
                RNGP rng = KeyedRNG(core.seed, core.sampleIdx, bounce, depth,
                                    UInt32P(0u), UInt64P(0xE9A1u));
                const RngSource src{&rng, gate};
                const UInt32P z(0u);

                ForEachNeeLight(
                    m_c, src, gate, [&](uint32_t)
                    { return z; },
                    NeeOneDims{z, z, z},
                    [&](const auto &light, const UInt32P &, const UInt32P &key,
                        const FloatP &infF, const FloatP &pSel,
                        const Point2fP &u2, const FloatP &uc, const MaskP &la)
                    {
                        // Finite lights only! Point/line keep their existing
                        // Sample_Li volume NEE in OnVertex.
                        MaskP m = la && (infF < FloatP(0.5f));
                        if (!any(m))
                            return;

                        BSDFPtr unused(nullptr);
                        DifferentialGeometryP ldg;
                        ldg.p = Point3fP(0.f);
                        ldg.n = Normal3fP(0.f, 0.f, 1.f);
                        FloatP pdfArea(0.f);
                        SWCSpectrumP Le(0.f);
                        m = m && light->Sample_Le(sw, u2.x(), u2.y(), uc,
                                                  &unused, &ldg, &pdfArea, &Le,
                                                  m);
                        // pdfArea > 0 distinguishes an area emitter.
                        m = m && (pdfArea > FloatP(0.f));
                        if (!any(m))
                            return;

                        // Equiangular distance along the segment.
                        const Vector3fP toL(ldg.p - o);
                        const FloatP delta = dot(toL, d);
                        const Vector3fP perp = toL - d * delta;
                        const FloatP D =
                            max(sqrt(dot(perp, perp)), FloatP(1e-4f));
                        const FloatP thA = atan((tMin - delta) / D);
                        const FloatP thB = atan((tEnd - delta) / D);
                        const FloatP xi = rng.NextFloat(m);
                        const FloatP th = thA + (thB - thA) * xi;
                        const FloatP t =
                            min(max(delta + D * tan(th), tMin), tEnd);
                        const FloatP pdfT =
                            D / max((thB - thA) *
                                        (D * D + enoki::sqr(t - delta)),
                                    FloatP(1e-20f));
                        const Point3fP x = o + d * t;

                        const Vector3fP seg(ldg.p - x);
                        const FloatP r2 = dot(seg, seg);
                        const FloatP dist = sqrt(r2);
                        const Vector3fP wi = seg / max(dist, FloatP(1e-8f));
                        const FloatP cosL = -dot(ldg.n, wi);

                        LiSample li;
                        li.ok = m && (thB > thA) && (cosL > FloatP(0.f));
                        li.p = ldg.p;
                        li.wi = wi;
                        li.n = ldg.n;
                        li.dist = dist;
                        li.tmax = dist - max(FloatP(EPS_SHADOW_GAP),
                                             FloatP(EPS_SHADOW_GAP) * dist);
                        li.pdfPos = pdfArea;
                        li.pdfL = pdfArea * pSel;
                        li.Le = Le;
                        if (!any(li.ok))
                            return;

                        VertexP v;
                        v.valid = li.ok;
                        v.isMedium = li.ok;
                        v.p = x;
                        v.dg.p = x;
                        v.dg.n = Normal3fP(0.f);
                        v.dg.ng = Normal3fP(0.f);
                        v.wo = -d;
                        v.k = FloatP(0.f); // isotropic
                        v.bsdf = BSDFPtr(nullptr);
                        v.med = med;

                        const ShadowRng sr{core.seed, core.sampleIdx, bounce,
                                           depth, key | UInt32P(0x40000000u),
                                           SHADOW_SALT};
                        const DirectEval de = ShadeDirect(
                            m_c.shadow, v, sw, li, sr,
                            [&](const Vector3fP &)
                            { return medID; });
                        if (!any(de.ok))
                            return;

                        // Transmittance along the eye segment, o -> x.
                        const ShadowRng er{core.seed, core.sampleIdx, bounce,
                                           depth, key | UInt32P(0x20000000u),
                                           SHADOW_SALT};
                        const Occlusion eye = Occlude(
                            m_c.shadow, o, d, medID, t, sw, er, de.ok);

                        // Sample_Le gives area density only, so the geometric
                        // term (cosL / r^2) is applied explicitly.
                        const SWCSpectrumP ss = med->SigmaS(sw, x, eye.ok);
                        mL.L = mL.L +
                               select(eye.ok,
                                      core.beta * eye.Tr * ss * de.ev.f *
                                          li.Le * de.Tr * cosL /
                                          max(r2 * pdfT * li.pdfL,
                                              FloatP(1e-20f)),
                                      SWCSpectrumP(0.f));
                    });
            }

            // Surface and medium vertices.
            void OnVertex(const SamplerSource &src, LaneCore &core,
                          const Event &ev)
            {
                SWCSpectrumP &L = mL.L;
                SWCSpectrumP &throughput = core.beta;
                MaskP &alive = core.alive;
                const Int32P &depth = mL.depth;
                const Int32P &bounce = mL.bounce;
                const SpectrumWavelengthsP &sw = core.sw;

                const MaskP mediumEvent = m_mediumEvent;
                const MaskP hitMask = ev.surface;
                const MaskP valid = hitMask || mediumEvent;
                if (!any(valid))
                    return;
                const Vector3fP wo = -core.d;

                VertexP vtx;
                vtx.valid = valid;
                vtx.isMedium = mediumEvent;
                vtx.p = ev.hit.p; // Advance sets hit.p for both kinds
                vtx.dg = ev.dg;   // zeroed on medium lanes
                vtx.wo = wo;
                vtx.k = ev.k;
                vtx.bsdf = ev.bsdf; // null on medium lanes
                vtx.med = ev.med;

                alive &= !(valid && depth >= Int32P(m_cfg.maxDepth));
                const MaskP vtxAlive = valid && alive;
                if (!any(vtxAlive))
                    return;

                // Classify.
                MaskP storeSurf(false);
                if (any(hitMask))
                {
                    const UInt32P bflags = ev.bsdf->flags(hitMask);
                    const MaskP hasDiffuse =
                        hitMask && has_flag(bflags, BSDFType::Diffuse);
                    const MaskP hasGlossy =
                        hitMask && has_flag(bflags, BSDFType::Glossy);
                    storeSurf = hasDiffuse ||
                                (hasGlossy && MaskP(m_h.prm->storeGlossy));
                }
                const MaskP storeVol = mediumEvent && MaskP(m_h.prm->storeVolume);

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
                        [&](const auto &light, const UInt32P &lightIdx,
                            const UInt32P &shadowKey, const FloatP &infF,
                            const FloatP &pSel, const Point2fP &u2,
                            const FloatP &uc, const MaskP &la)
                        {
                            // Equiangular handles finite area lights at the
                            // medium vertex so disable their surface NEE.
                            const MaskP isArea =
                                enoki::gather<FloatP>(m_c.areaByIdx.data(),
                                                      lightIdx, la) >
                                FloatP(0.f);
                            const MaskP lb =
                                la && !(MaskP(kEquiangular) && mediumEvent &&
                                        (infF < FloatP(0.5f)) && isArea);

                            const LiSample li = SampleLi(
                                sw, light, infF, vtx.p, vtx.dg.n,
                                RecvHasNormal(hitMask, ev.bsdf), pSel, u2, uc,
                                lb);

                            const ShadowRng rng{core.seed, core.sampleIdx,
                                                bounce, depth, shadowKey,
                                                SHADOW_SALT};
                            const DirectEval de = ShadeDirect(
                                m_c.shadow, vtx, sw, li, rng,
                                [&](const Vector3fP &wiL)
                                {
                                    return select(mediumEvent, core.medium,
                                                  SwapMedium(ev.hit, wiL));
                                });
                            if (!any(de.ok))
                                return;
                            const SWCSpectrumP contrib =
                                select(de.ok,
                                       throughput * li.Le * de.ev.f * de.Tr /
                                           max(li.pdfL,
                                               FloatP(EPS_DENOM)),
                                       SWCSpectrumP(0.f));
                            L = L + contrib;
#ifdef LUX2_SPPM_DEBUG
                            SppmRecordNee(m_h.diag, m_h.diagThreshold,
                                          m_h.pass, mL.x, mL.y, de.ok,
                                          contrib, FloatP(throughput),
                                          FloatP(li.Le), de.Tr, li.pdfL,
                                          depth);
#endif
                        });
                }

                // Hitpoints.
                const MaskP surfRec = storeSurf && alive;
                if (any(surfRec))
                    WriteHitpoint(core, ev, surfRec);
                if (any(storeVol))
                    WriteVolumeHitpoint(core, ev, storeVol);
                // A phase function has no specular lobe.
                alive &= !storeVol;

                // Continuation.
                const MaskP contAlive = vtxAlive && alive;
                const DimsT dims = Dims();
                const Point2fP u2s = src.Get2D(dims.base);
                Point2fP u2 = u2s;
                if (m_c.hasMedia && any(mediumEvent && contAlive))
                {
                    // Medium lanes draw from the +1 stream.
                    const Point2fP u2m = src.Get2D(dims.base + UInt32P(1u));
                    u2 = Point2fP(select(mediumEvent, u2m.x(), u2s.x()),
                                  select(mediumEvent, u2m.y(), u2s.y()));
                }
                const FloatP ucomp = src.Get1D(dims.base + UInt32P(1u));
                m_urr = src.Get1D(dims.base + UInt32P(2u));

                BSDFSampleP sSpec, sAll;
                const MaskP mSpec = contAlive && storeSurf;
                const MaskP mAll = contAlive && !storeSurf;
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
                alive &= !(contAlive && (m_sample.pdf <= FloatP(0.f)));
            }

            // A lane's pixel is unique within a pass.
            void ResetClaims(const MaskP &fresh) { m_claimed &= !fresh; }

        private:
            // Crop pixel index, and the lanes allowed to write a hitpoint.
            MaskP ClaimPixel(const MaskP &active, UInt32P *pix)
            {
                const Int32P ix = enoki::floor2int<Int32P>(mL.x);
                const Int32P iy = enoki::floor2int<Int32P>(mL.y);
                const MaskP inCrop =
                    active && (ix >= Int32P(m_h.xStart)) &&
                    (iy >= Int32P(m_h.yStart)) &&
                    (ix < Int32P(int32_t(m_h.xStart + m_h.xCount))) &&
                    (iy < Int32P(int32_t(m_h.yStart + m_h.hCount)));
                *pix = UInt32P(iy - Int32P(m_h.yStart)) * UInt32P(m_h.xCount) +
                       UInt32P(ix - Int32P(m_h.xStart));
                return inCrop && !m_claimed;
            }

            void WriteVolumeHitpoint(const LaneCore &core, const Event &ev,
                                     const MaskP &active)
            {
                using namespace wf;
                UInt32P pix;
                const MaskP m = ClaimPixel(active, &pix);
                if (!any(m))
                    return;

                // sigma_s at the scatter point.
                const SWCSpectrumP ssS =
                    ev.med->SigmaS(core.sw, ev.hit.p, m);
                const FloatP ss = ssS;
                const MaskP okS = m && (ss > FloatP(EPS_DENOM));
                if (!any(okS))
                    return; // Can't normalise! Leave the pixel empty.

                VertexHvP r;
                r.p = ev.hit.p;
                r.wo = Point3fP(-core.d.x(), -core.d.y(), -core.d.z());
                // beta already includes exp(-sigma_a d) from Advance flight.
                r.betaOverSigmaS = FloatP(core.beta) / ss;
                // Medium ids are clamped to 16 bits at scene build.
                r.med = core.medium & UInt32P(0xFFFFu);
                alignas(64) recx::VecT f[HV_WORDS];
                ForEachTag(HvTag::All{}, [&](auto t)
                           { GetReg(r, f, t); });
                if (AppendRecords<HV_WORDS>(*m_h.logV, *m_h.poolV, f, okS, &pix))
                {
                    m_h.boxV->Add(okS, ev.hit.p.x(), ev.hit.p.y(), ev.hit.p.z());
                    m_claimed |= okS;
                }
            }

            void WriteHitpoint(const LaneCore &core, const Event &ev,
                               const MaskP &active)
            {
                using namespace wf;
                UInt32P pix;
                const MaskP m = ClaimPixel(active, &pix);
                if (!any(m))
                    return;

                const Vector3fP wo = -core.d;
                const HitP &h = ev.hit;
                const DifferentialGeometryP &dg = ev.dg;
                auto v3 = [](const auto &v)
                { return Point3fP(v.x(), v.y(), v.z()); };

                VertexHpP r;
                r.p = h.p;
                r.n = v3(dg.n);
                r.ng = v3(dg.ng);
                r.wo = v3(wo);
                r.dp_du = v3(dg.dp_du);
                r.dp_dv = v3(dg.dp_dv);
                r.dp_ds = v3(dg.dp_ds);
                r.dp_dt = v3(dg.dp_dt);
                r.uv = Point2fP(dg.uv_u, dg.uv_v);
                r.beta = FloatP(core.beta);
                r.spare = FloatP(0.f);
                // Pair with matID low half, entering in the high half.
                r.matID = h.matID & UInt32P(0xFFFFu);
                r.flags = select(dg.entering, UInt32P(1u), UInt32P(0u));
                // Words past the last field are padding but define them.
                alignas(64) recx::VecT f[HP_WORDS] = {};
                ForEachTag(HpTag::All{}, [&](auto t)
                           { GetReg(r, f, t); });
                if (AppendRecords<HP_WORDS>(*m_h.logS, *m_h.poolS, f, m, &pix))
                {
                    m_h.boxS->Add(m, h.p.x(), h.p.y(), h.p.z());
                    m_claimed |= m;
                }
            }

            MaskP m_claimed = MaskP(false);
            EyeHooks m_h;
        };

        // ------------------------------------------------------------------
        // Photon walker
        // ------------------------------------------------------------------
        template <typename Value>
        struct PhotonLanesT
        {
            using LaneCore = LaneCoreT<Value>;
            using UInt32P = enoki::uint32_array_t<Value>;
            using Int32P = enoki::int32_array_t<Value>;

            LaneCore core;
            UInt32P photon; // global photon index
            Int32P depth;   // surface scatterings so far
            Int32P bounce;  // RNG counter

            ENOKI_STRUCT(PhotonLanesT, core, photon, depth, bounce)
        };

        using PhotonLanes = PhotonLanesT<FloatP>;
        LUX2_BLEND_T(PhotonLanesT, core, photon, depth, bounce)

        struct PhotonHooks
        {
            const Params *prm = nullptr;
            // This worker's photon vertex logs.
            RecordPool *poolS = nullptr, *poolV = nullptr;
            RecordLog *logS = nullptr, *logV = nullptr;
            VBox *boxS = nullptr, *boxV = nullptr;
            uint32_t passSeed = 0;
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

            Int32P Bounce(const LaneCore &) const { return mL.bounce; }
            Int32P DepthBase(const LaneCore &) const { return mL.depth; }
            void OnPassThrough(LaneCore &, const HitP &, const MaskP &) {}
            void OnEvent(LaneCore &core, const Event &ev)
            {
                m_mediumEvent = ev.scatter;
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
                    PickLightPathOrigin(m_c, *m_c.lsP, src.Get1D(UInt32P(0u)), la);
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
                // The photon starts in the medium enclosing its light's
                // emission point.
                const UInt32P lmed = enoki::gather<UInt32P>(
                    m_c.lightMedium.data(), pick.idx, fill);
                mL.core.medium = select(fill, lmed, mL.core.medium);
            }

            void OnVertex(const SamplerSource &src, LaneCore &core,
                          const Event &ev)
            {
                const MaskP mediumEvent = m_mediumEvent;
                const MaskP hitMask = ev.surface;
                const MaskP valid = hitMask || mediumEvent;
                if (!any(valid))
                    return;
                MaskP &alive = core.alive;
                const int maxD = (m_h.prm->maxPhotonVolumeDepth >= 0)
                                     ? m_h.prm->maxPhotonVolumeDepth
                                     : m_h.prm->maxPhotonDepth;
                alive &= !(hitMask && mL.depth >= Int32P(m_h.prm->maxPhotonDepth));
                alive &= !(mediumEvent && mL.depth >= Int32P(maxD));
                const MaskP vtxAlive = valid && alive;
                if (!any(vtxAlive))
                    return;

                const SpectrumWavelengthsP &sw = core.sw;
                const Vector3fP wo = -core.d; // toward previous vertex
                const MaskP surfAlive = vtxAlive && hitMask;
                const MaskP medAlive = vtxAlive && mediumEvent;

                // depth counts ALL scatterings (surface, specular, and medium).
                const MaskP indirectOk =
                    (mL.depth > Int32P(0)) || MaskP(!m_h.prm->directLightSampling);

                if (any(surfAlive))
                {
                    const UInt32P bf = ev.bsdf->flags(surfAlive);
                    const MaskP dep =
                        surfAlive &&
                        (has_flag(bf, BSDFType::Diffuse) ||
                         has_flag(bf, BSDFType::Glossy)) &&
                        indirectOk;
                    if (any(dep))
                        LogVertex(*m_h.logS, *m_h.poolS, *m_h.boxS, core, ev,
                                  dep);
                }
                if (m_h.poolV && any(medAlive && indirectOk))
                    LogVertex(*m_h.logV, *m_h.poolV, *m_h.boxV, core, ev,
                              medAlive && indirectOk);

                // Importance transport.
                VertexP vtx;
                vtx.valid = valid;
                vtx.isMedium = mediumEvent;
                vtx.p = ev.hit.p;
                vtx.dg = ev.dg;
                vtx.wo = wo;
                vtx.k = ev.k;
                vtx.bsdf = ev.bsdf;
                vtx.med = ev.med;

                const UInt32P base =
                    UInt32P(8u) + UInt32P(mL.bounce) * UInt32P(4u);
                // Medium lanes reuse the surface dims.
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
                const MaskP mediumEvent = m_mediumEvent;
                const MaskP hitMask = ev.surface;
                const MaskP valid = hitMask || mediumEvent;
                core.beta = select(core.alive, core.beta * m_sample.f,
                                   core.beta);
                const Point3fP surfSpawn = OffsetRay(
                    ev.hit.p, ev.hit.ngeo, m_sample.wi, FloatP(EPS_RAY));
                const Point3fP medSpawn =
                    ev.hit.p + m_sample.wi * FloatP(EPS_RAY);
                core.o = select(valid,
                                select(mediumEvent, medSpawn, surfSpawn),
                                core.o);
                core.d = select(valid, m_sample.wi, core.d);
                core.mint = select(valid, FloatP(EPS_RAY), core.mint);
                core.maxt = select(valid, FloatP(INF_F), core.maxt);
                if (m_c.hasMedia)
                    // Required after glass/boundary hits.
                    core.medium =
                        select(mediumEvent, core.medium,
                               select(hitMask, SwapMedium(ev.hit, m_sample.wi),
                                      core.medium));
                // valid?.
                mL.depth = select(valid, mL.depth + Int32P(1), mL.depth);
                mL.bounce =
                    select(valid, mL.bounce + Int32P(1), mL.bounce);
            }

        private:
            // Append one photon vertex per set lane containing position, direction
            // toward the previous vertex, flux, photon index.
            void LogVertex(RecordLog &log, RecordPool &pool, VBox &box,
                           const LaneCore &core, const Event &ev,
                           const MaskP &m)
            {
                using namespace wf;
                const Vector3fP wi = -core.d;
                VertexPhVtxP r;
                r.p = ev.hit.p;
                r.wi = Point3fP(wi.x(), wi.y(), wi.z());
                r.phi = FloatP(core.beta);
                r.pad = mL.photon;
                alignas(64) recx::VecT f[PHV_WORDS];
                ForEachTag(PhVtxTag::All{}, [&](auto t)
                           { GetReg(r, f, t); });
                if (AppendRecords<PHV_WORDS>(log, pool, f, m))
                    box.Add(m, ev.hit.p.x(), ev.hit.p.y(), ev.hit.p.z());
            }

            const TileCtx &m_c;
            PhotonHooks m_h;
            PhotonLanes mL;
            BSDFSampleP m_sample;
            MaskP m_mediumEvent = MaskP(false);
            FloatP m_urr = FloatP(0.f);
            // CIE weight.
            FloatP m_cieX, m_cieY, m_cieZ;
            // Pass wavelength (constant).
            SpectrumWavelengthsP m_sw;
        };

    } // namespace sppm
} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::sppm::PhotonLanesT, core, photon, depth, bounce)

#endif // LUX2_INTEGRATORS_CONSUMERS_SPPM_CONSUMER_H
