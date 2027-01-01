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

#include "integrators/sppm.h"

#include "integrators/consumers/sppm_consumer.h"
#include "integrators/debug/integrator_debug.h"
#include "integrators/sppm/sppm_gather_policy.h"
#include "integrators/sppm/sppm_jobs.h"
#include "core/parallel/parallel_util.h"
#include "integrators/wavefront/lane/jobs.h"
#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/lane_core.h"
#include "integrators/wavefront/lane/retire.h"
#include "integrators/wavefront/lane/sampler_source.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/error.h"
#include "core/film.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"
#include "core/rng.h"
#include "core/scene.h"
#include "samplers/lowdiscrepancy.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#include <tbb/task_group.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace lux2
{
namespace
{
// =========================================================================
// Work Unit Sizes
// =========================================================================

// Photons claimed from the global counter at a time. Sets the
// tail at the end of the photon region (~100 us of work).
constexpr uint32_t kPhotonClaim = 256;

// Photons per round bounds the vertex pools and photon grids.
constexpr uint32_t kPhotonsPerRound = 1u << 24;

// Pixels per claim of the fused update sweep.
constexpr uint32_t kGrainUpdate = 1u << 12;

// Eye pass tile edge (spatial size).
constexpr int kTile = 32;

// Scalar draw from the mixer.
inline float
Hash01(uint64_t x)
{
    return float(SplitMix64(x) >> 40) * (1.f / float(1u << 24));
}
} // namespace

void
SPPMIntegrator::Start(const Scene &scene)
{
    scene_ = &scene;
    lsD_.clear();
    lsP_.clear();
    const int groups = std::max(1, scene.LightGroupCount());
    for (int g = 0; g < groups; ++g)
        {
            lsD_.push_back(CreateLightsSamplingStrategy(
                params_.lightStrategy, scene.GroupLights(g), g, scene,
                LightRole::Direct));
            lsP_.push_back(CreateLightsSamplingStrategy(
                params_.lightPathStrategy, scene.GroupLights(g), g, scene,
                LightRole::LightPath));
        }
    TileCtxOptions opts;
    opts.prebuiltD = &lsD_;
    opts.prebuiltP = &lsP_;
    BuildTileCtx(scene, opts, ctx_);
    stats_ = {};
    nValid_ = 0;
    nValidV_ = 0;
    arenaStale_ = true;
    radiusSeeded_ = false;
    radiusSeededV_ = false;
    // Medium enclosing the camera origin.
    camMedium_ = UInt32P(scene.CameraMediumID());

    // Resolve the eye pass traversal order from the pixelsampler.
    {
        auto &psReg = DynamicLoader::registeredPixelSamplers();
        std::string name = params_.pixelSampler;
        auto it = psReg.find(name);
        if (it == psReg.end())
            {
                LOG(LUX_WARNING, LUX_NOERROR)
                    << "SPPM: pixelsampler \"" << name
                    << "\" is not registered; using 'lowdiscrepancy'";
                name = "lowdiscrepancy";
                it = psReg.find(name);
            }
        if (it != psReg.end())
            {
                PluginContext pctx;
                eyePixelSampler_ = it->second(pctx);
            }
    }

    // Photons get their own ld stream sized to the pass.
    photonSampler_ = std::make_unique<LDSampler>(params_.photonsPerPass, 0);

#ifdef LUX2_SPPM_DEBUG
    if (params_.diag && params_.diagThreshold > 0.f && !diagStore_)
        diagStore_ = std::make_unique<SppmDiagStore>();
#endif
}

SPPMIntegrator::~SPPMIntegrator() = default;

void
SPPMIntegrator::End(const Scene &)
{
#ifdef LUX2_SPPM_DEBUG
    if (diagStore_)
        SppmEndDump(*diagStore_, params_.diagThreshold);
#endif
}

void
SPPMIntegrator::RenderPixels(const Scene &, PixelBlockSource &, Film &,
                             Sampler &, IntegratorWorkerState *, uint64_t,
                             uint32_t)
{
    LOG(LUX_ERROR, LUX_SEVERE)
        << "SPPM: RenderPixels called; the driver must use RenderPass";
}

// Eye and photons share one wavelength per pass.
SpectrumWavelengthsP
SPPMIntegrator::PassWavelength(uint32_t pass) const
{
    float u;
    if (params_.wavelengthStrata == 0)
        u = Hash01(0xA11CEull ^ pass);
    else
        {
            const uint32_t S = params_.wavelengthStrata;
            const uint32_t cycle = pass / S;
            const float xi = Hash01((uint64_t(cycle) << 8) ^ 0x5EEDull);
            // Visit strata in a scrambled order inside a cycle.
            const uint32_t k = uint32_t(SplitMix64(cycle) % S);
            const uint32_t stratum = (pass % S + k) % S;
            u = (float(stratum) + xi) / float(S);
        }
    SpectrumWavelengthsP sw;
    sw.Sample(FloatP(u));
    return sw;
}

void
SPPMIntegrator::RenderPass(const Scene &scene, Film &dest, Sampler &sampler,
                           uint32_t pass, uint64_t sampleBasis)
{
    const uint32_t W = uint32_t(dest.XCount()), H = uint32_t(dest.YCount());
    const uint32_t total = params_.photonsPerPass;
    const uint32_t round = std::min(total, kPhotonsPerRound);
    if (arena_.pixels != size_t(W) * size_t(H) || arenaStale_)
        {
            arena_.Init(W, H, params_, round, ctx_.hasMedia);
            arenaStale_ = false;
            radiusSeeded_ = radiusSeededV_ = false;
        }

    const uint64_t basis = SplitMix64(sampleBasis ^ (uint64_t(pass) << 32));
    const SpectrumWavelengthsP sw = PassWavelength(pass);
    const bool photons = ctx_.nLights > 0 && total > 0;
    const uint32_t photonEnd = photons ? round : 0u;

    {
        SppmTimer passTimer(SPPM_PH_PASS);
        arena_.ResetEyePools();
        arena_.ResetPhotonPools();

        // Eye tiles, then photons, on the same workers.
        {
            SppmTimer t(SPPM_PH_EYE);
            EyeAndPhotons(scene, dest, sampler, basis, sw, pass, photonEnd);
        }

        // Counts and bboxes O(workers + segments).
        sppm::Box eyeBoxS, eyeBoxV, phBoxS, phBoxV;
        for (uint32_t w = 0; w < arena_.nWorkers; ++w)
            {
                const sppm::WorkerState &ws = arena_.workers[w].v;
                eyeBoxS.Merge(ws.rEyeS.lo, ws.rEyeS.hi);
                eyeBoxV.Merge(ws.rEyeV.lo, ws.rEyeV.hi);
                phBoxS.Merge(ws.rPhS.lo, ws.rPhS.hi);
                phBoxV.Merge(ws.rPhV.lo, ws.rPhV.hi);
            }
        const uint64_t nS = arena_.eyeS.TotalRecords();
        const uint64_t nV = arena_.eyeV.TotalRecords();
        nValid_ = uint32_t(nS);
        nValidV_ = uint32_t(nV);
        boxS_ = eyeBoxS;
        boxV_ = eyeBoxV;
        if (arena_.eyeS.Overflowed() || arena_.eyeV.Overflowed())
            LOG(LUX_WARNING, LUX_NOERROR)
                << "SPPM: hitpoint pool exhausted; some hitpoints dropped";

        {
            SppmTimer t(SPPM_PH_COMPACT);
            SeedRadii(eyeBoxS, eyeBoxV, nS, nV);
        }

        // Hit sets and photon grids are independent, but build together.
        {
            SppmTimer t(SPPM_PH_GRID);
            const uint64_t pS = arena_.phS.TotalRecords();
            const uint64_t pV = ctx_.hasMedia && params_.storeVolume
                                    ? arena_.phV.TotalRecords()
                                    : 0u;
            tbb::task_group tg;
            if (nS)
                tg.run([&] { BuildHitSet(false, nS, eyeBoxS); });
            if (nV)
                tg.run([&] { BuildHitSet(true, nV, eyeBoxV); });
            if (nS && pS)
                tg.run([&] { BuildPhotonGrid(false, pS, phBoxS); });
            if (nV && pV)
                tg.run([&] { BuildPhotonGrid(true, pV, phBoxV); });
            tg.wait();
            // A grid that was not rebuilt must not keep last pass's data.
            if (!(nS && pS))
                arena_.gridS.Clear();
            if (!(nV && pV))
                arena_.gridV.Clear();
            // The cell size came from a radius bound. If a hitpoint
            // exceeds it, widen the grid.
            if (nS && pS && arena_.hitS.MaxR2() > arena_.boundR2S)
                {
                    arena_.boundR2S = arena_.hitS.MaxR2();
                    BuildPhotonGrid(false, pS, phBoxS);
                }
            if (nV && pV && arena_.hitV.MaxR2() > arena_.boundR2V)
                {
                    arena_.boundR2V = arena_.hitV.MaxR2();
                    BuildPhotonGrid(true, pV, phBoxV);
                }
        }

        {
            SppmTimer t(SPPM_PH_VOLDEP);
            Gather(sw, /*accumulate*/ false);
            // Rounds beyond the first (only for very large photon counts).
            uint32_t done = photonEnd;
            while (photons && done < total)
                {
                    const uint32_t end = std::min(total, done + round);
                    arena_.ResetPhotonPools();
                    PhotonRound(pass, basis, sw, done, end);
                    sppm::Box rb, rbV;
                    for (uint32_t w = 0; w < arena_.nWorkers; ++w)
                        {
                            rb.Merge(arena_.workers[w].v.rPhS.lo,
                                     arena_.workers[w].v.rPhS.hi);
                            rbV.Merge(arena_.workers[w].v.rPhV.lo,
                                      arena_.workers[w].v.rPhV.hi);
                        }
                    const uint64_t pS = arena_.phS.TotalRecords();
                    const uint64_t pV = ctx_.hasMedia && params_.storeVolume
                                            ? arena_.phV.TotalRecords()
                                            : 0u;
                    tbb::task_group tg;
                    if (nValid_ && pS)
                        tg.run([&] { BuildPhotonGrid(false, pS, rb); });
                    if (nValidV_ && pV)
                        tg.run([&] { BuildPhotonGrid(true, pV, rbV); });
                    tg.wait();
                    // Grids that were not rebuilt must read as empty.
                    if (!(nValid_ && pS))
                        arena_.gridS.Clear();
                    if (!(nValidV_ && pV))
                        arena_.gridV.Clear();
                    Gather(sw, /*accumulate*/ true);
                    done = end;
                }
        }
        stats_.photonsEmitted += double(total);

        {
            SppmTimer t(SPPM_PH_UPDATE);
            UpdateAndResolve(dest, pass);
        }
        stats_.pass = pass + 1;
    }

    SppmCountHitpoints(nValid_);
    SppmPassEnd(pass);
}

// =========================================================================
// Region A
// =========================================================================
void
SPPMIntegrator::EyeAndPhotons(const Scene &scene, Film &dest, Sampler &sampler,
                              uint64_t basis, const SpectrumWavelengthsP &sw,
                              uint32_t pass, uint32_t photonEnd)
{
    const Camera &camera = scene.GetCamera();
    sppm::TileGrid grid;
    grid.xStart = dest.XStart();
    grid.yStart = dest.YStart();
    grid.w = int(arena_.w);
    grid.h = int(arena_.h);
    grid.tile = kTile;
    ClaimCounter tileCtr, photonCtr;
    const uint32_t passSeed = uint32_t(SplitMix64(basis ^ 0xF07015ull) >> 32);
    const bool vol = params_.storeVolume && ctx_.hasMedia;

    PathConfig cfg;
    cfg.NEE = params_.directLightSampling;
    // MIS between NEE and the BSDF/probe partner.
    cfg.FULL_MIS = cfg.NEE;
    cfg.includeEnv = params_.includeEnvironment;
    // Equiangular medium sampling.
    cfg.equiangular = true;
    cfg.maxDepth = params_.maxEyeDepth;
    cfg.rrEfficiency = true;
    cfg.rrProb = FloatP(0.65f);

    RunWorkers(
        [&](uint32_t wi)
            {
                sppm::WorkerState &ws = arena_.workers[wi].v;
                ws.eyeS.Bind(&arena_.eyeS);
                ws.eyeV.Bind(&arena_.eyeV);
                ws.phS.Bind(&arena_.phS);
                if (vol)
                    ws.phV.Bind(&arena_.phV);
                ws.eyeBoxS.Clear();
                ws.eyeBoxV.Clear();
                ws.phBoxS.Clear();
                ws.phBoxV.Clear();

                {
                    // A PixelSampler clone.
                    std::unique_ptr<PixelSampler> ps
                        = eyePixelSampler_ ? eyePixelSampler_->Clone()
                                           : nullptr;
                    sppm::EyeHooks hooks;
                    hooks.prm = &params_;
                    hooks.xStart = dest.XStart();
                    hooks.yStart = dest.YStart();
                    hooks.xCount = arena_.w;
                    hooks.hCount = arena_.h;
                    hooks.poolS = &arena_.eyeS;
                    hooks.poolV = &arena_.eyeV;
                    hooks.logS = &ws.eyeS;
                    hooks.logV = &ws.eyeV;
                    hooks.boxS = &ws.eyeBoxS;
                    hooks.boxV = &ws.eyeBoxV;
#ifdef LUX2_SPPM_DEBUG
                    SppmDiagLocal dl;
                    hooks.diag = diagStore_ ? &dl : nullptr;
                    hooks.diagThreshold = params_.diagThreshold;
                    hooks.pass = pass;
#endif
                    sppm::SppmEyeConsumer cons(ctx_, cfg, hooks);
                    PathLanes &st = cons.Tail();
                    st.core.alive = MaskP(false);
                    st.prevRecvHasN = MaskP(true);
                    RetireBuffer retire;

                    // Lanes persist across tiles, so the cursor claims the next
                    // tile from the global counter.
                    sppm::TileJobCursorT<PixelSampler> jobs(grid, tileCtr,
                                                            ps.get());
                    auto refill = [&](int k)
                        {
                            const MaskP deadBefore = !st.core.alive;
                            RefillLanes(st, &camera, sampler, jobs, basis, k);
                            st.core.sw = sw;
                            const MaskP fresh = deadBefore && st.core.alive;
                            st.core.medium
                                = select(fresh, camMedium_, st.core.medium);
                            cons.ResetClaims(fresh);
                        };
                    refill(1);
                    while (any(st.core.alive))
                        {
                            const MaskP before = st.core.alive;
                            Event ev = Advance<Dir::Eye>(ctx_, st.core, cons,
                                                         st.core.alive);
                            cons.OnEvent(st.core, ev);
                            cons.OnVertex(SamplerSource{ sampler, st.core.seed,
                                                         st.core.sampleIdx },
                                          st.core, ev);
                            cons.Survival(st.core);
                            cons.PostVertex(st.core, ev);

                            const MaskP finished = before && !st.core.alive;
                            if (any(finished))
                                {
                                    retire.Push({ st.x, st.y, st.alpha,
                                                  st.camWeight, st.L,
                                                  st.core.sw.w, st.zDepth },
                                                finished);
                                    retire.Flush(dest, false);
                                }
                            refill(2);
                        }
                    retire.Flush(dest, true);
#ifdef LUX2_SPPM_DEBUG
                    if (diagStore_)
                        SppmMergeTile(*diagStore_, dl);
#endif
                }

                if (photonEnd)
                    {
                        sppm::BlockCursor cur(0u, photonEnd, kPhotonClaim,
                                              photonCtr);
                        TracePhotons(ws, sw, passSeed, cur);
                    }

                ws.eyeS.Close();
                ws.eyeV.Close();
                ws.phS.Close();
                ws.phV.Close();
                ws.eyeBoxS.Reduce(ws.rEyeS.lo, ws.rEyeS.hi);
                ws.eyeBoxV.Reduce(ws.rEyeV.lo, ws.rEyeV.hi);
                ws.phBoxS.Reduce(ws.rPhS.lo, ws.rPhS.hi);
                ws.phBoxV.Reduce(ws.rPhV.lo, ws.rPhV.hi);
            });
}

void
SPPMIntegrator::PhotonRound(uint32_t /*pass*/, uint64_t basis,
                            const SpectrumWavelengthsP &sw, uint32_t begin,
                            uint32_t end)
{
    ClaimCounter ctr;
    const uint32_t passSeed = uint32_t(SplitMix64(basis ^ 0xF07015ull) >> 32);
    const bool vol = params_.storeVolume && ctx_.hasMedia;
    RunWorkers(
        [&](uint32_t wi)
            {
                sppm::WorkerState &ws = arena_.workers[wi].v;
                ws.phS.Bind(&arena_.phS);
                if (vol)
                    ws.phV.Bind(&arena_.phV);
                ws.phBoxS.Clear();
                ws.phBoxV.Clear();
                sppm::BlockCursor cur(begin, end, kPhotonClaim, ctr);
                TracePhotons(ws, sw, passSeed, cur);
                ws.phS.Close();
                ws.phV.Close();
                ws.phBoxS.Reduce(ws.rPhS.lo, ws.rPhS.hi);
                ws.phBoxV.Reduce(ws.rPhV.lo, ws.rPhV.hi);
            });
}

// One worker's photons. Partial packets are only the last ones.
void
SPPMIntegrator::TracePhotons(sppm::WorkerState &ws,
                             const SpectrumWavelengthsP &sw, uint32_t passSeed,
                             sppm::BlockCursor &cur)
{
    Sampler &sampler = *photonSampler_;
    sppm::PhotonHooks hooks;
    hooks.prm = &params_;
    hooks.poolS = &arena_.phS;
    hooks.logS = &ws.phS;
    hooks.boxS = &ws.phBoxS;
    if (params_.storeVolume && ctx_.hasMedia)
        {
            hooks.poolV = &arena_.phV;
            hooks.logV = &ws.phV;
            hooks.boxV = &ws.phBoxV;
        }
    hooks.passSeed = passSeed;

    sppm::PhotonConsumer cons(ctx_, hooks, sw);
    sppm::PhotonLanes &st = cons.Tail();
    bool exhausted = false;

    auto refill = [&]()
        {
            if (exhausted)
                return;
            alignas(64) uint32_t idx[PACKET_WIDTH], take[PACKET_WIDTH];
            const MaskP dead = !st.core.alive;
            alignas(64) float deadF[PACKET_WIDTH];
            enoki::store_unaligned(deadF,
                                   select(dead, FloatP(1.f), FloatP(0.f)));
            bool any_ = false;
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    take[i] = 0;
                    idx[i] = 0;
                    if (deadF[i] > 0.f && !exhausted)
                        {
                            uint32_t n;
                            if (cur.Next(&n))
                                {
                                    idx[i] = n;
                                    take[i] = 1;
                                    any_ = true;
                                }
                            else
                                exhausted = true;
                        }
                }
            if (!any_)
                return;
            const MaskP fill
                = neq(enoki::load_unaligned<UInt32P>(take), UInt32P(0u));
            cons.Spawn(fill, enoki::load_unaligned<UInt32P>(idx), sampler);
        };

    for (;;)
        {
            if (enoki::count(!st.core.alive) >= 2 || !any(st.core.alive))
                refill();
            if (!any(st.core.alive))
                {
                    if (exhausted)
                        break;
                    continue;
                }
            Event ev = Advance<Dir::Light>(ctx_, st.core, cons, st.core.alive);
            cons.OnEvent(st.core, ev);
            cons.OnVertex(
                SamplerSource{ sampler, st.core.seed, st.core.sampleIdx },
                st.core, ev);
            cons.Survival(st.core);
            cons.PostVertex(st.core, ev);
        }
}

// =========================================================================
// Radii, hit sets, grids
// =========================================================================
void
SPPMIntegrator::SeedRadii(const sppm::Box &boxS, const sppm::Box &boxV,
                          uint64_t nS, uint64_t nV)
{
    auto ext3 = [](const sppm::Box &b)
        {
            return ((b.hi[0] - b.lo[0]) + (b.hi[1] - b.lo[1])
                    + (b.hi[2] - b.lo[2]))
                   / 3.f;
        };
    sppm::PixelState *px = arena_.px.data();
    // Initial surface radius (2D disk spacing ~ ext / sqrt(N)).
    if (!radiusSeeded_ && nS > 0)
        {
            float R0 = params_.startRadiusScale * ext3(boxS)
                       / std::sqrt(float(nS)) * 2.f;
            if (!(R0 > EPS_RAY) || !std::isfinite(R0))
                R0 = EPS_RAY;
            const float r2 = R0 * R0;
            ParallelChunks(arena_.pixels, 1u << 14,
                           [&](uint32_t, uint64_t b, uint64_t e)
                               {
                                   for (uint64_t i = b; i != e; ++i)
                                       px[i].R2 = r2;
                               });
            arena_.boundR2S = r2;
            radiusSeeded_ = true;
        }
    // Initial volume radius (3D ball spacing ~ ext / cbrt(N)).
    if (!radiusSeededV_ && nV > 0)
        {
            float R0v = params_.startRadiusVolume > 0.f
                            ? params_.startRadiusVolume
                            : params_.startRadiusScale * ext3(boxV)
                                  / std::cbrt(float(nV)) * 2.f;
            if (!(R0v > EPS_RAY) || !std::isfinite(R0v))
                R0v = EPS_RAY;
            const float r2 = R0v * R0v;
            ParallelChunks(arena_.pixels, 1u << 14,
                           [&](uint32_t, uint64_t b, uint64_t e)
                               {
                                   for (uint64_t i = b; i != e; ++i)
                                       px[i].R2V = r2;
                               });
            arena_.boundR2V = r2;
            radiusSeededV_ = true;
        }
}

void
SPPMIntegrator::BuildHitSet(bool vol, uint64_t n, const sppm::Box &box)
{
    const sppm::PixelState *px = arena_.px.data();
    sppm::HitSet::BuildArgs a;
    a.pool = vol ? &arena_.eyeV : &arena_.eyeS;
    a.count = n;
    a.box = box;
    if (!vol)
        {
            a.ngWord = int(wf::HpTag::ng::Word);
            a.wantNormals = params_.planeTol > 0.f;
            arena_.hitS.Build(a, arena_.slotS.data(),
                              [px](uint32_t p) { return px[p].R2; });
        }
    else
        arena_.hitV.Build(a, arena_.slotV.data(),
                          [px](uint32_t p) { return px[p].R2V; });
}

void
SPPMIntegrator::BuildPhotonGrid(bool vol, uint64_t n, const sppm::Box &box)
{
    PointGrid::BuildInput in;
    in.pool = vol ? &arena_.phV : &arena_.phS;
    in.count = n;
    for (int k = 0; k < 3; ++k)
        {
            in.lo[k] = box.lo[k];
            in.hi[k] = box.hi[k];
        }
    const float b2 = vol ? arena_.boundR2V : arena_.boundR2S;
    in.cellRadius = std::max(std::sqrt(b2), float(EPS_RAY));
    in.pad = in.cellRadius;
    (vol ? arena_.gridV : arena_.gridS).Build(in);
}

// =========================================================================
// Gather
// =========================================================================
void
SPPMIntegrator::Gather(const SpectrumWavelengthsP &sw, bool accumulate)
{
    sppm::SurfacePolicy sp;
    sppm::VolumePolicy vp;
    const XYZColorP cie = SWCToXYZ(SWCSpectrumP(1.f), sw);
    for (sppm::PolicyBase *pb : { static_cast<sppm::PolicyBase *>(&sp),
                                  static_cast<sppm::PolicyBase *>(&vp) })
        {
            pb->sw = sw;
            pb->cieX = cie[0];
            pb->cieY = cie[1];
            pb->cieZ = cie[2];
            pb->bsdfTable = ctx_.table;
            pb->mediumTable = ctx_.mediumTable;
            pb->storeGlossy = params_.storeGlossy;
        }

    sppm::HitSet &hS = arena_.hitS, &hV = arena_.hitV;
    const bool haveS = nValid_ > 0 && hS.Size() > 0;
    const bool haveV = nValidV_ > 0 && hV.Size() > 0;
    const bool runS = haveS && !arena_.gridS.Empty();
    const bool runV = haveV && !arena_.gridV.Empty();

    // No photons for a kind, but its accumulators must still read zero.
    auto zero = [&](sppm::HitSet &h)
        {
            sppm::DepRec *acc = h.Acc();
            ParallelChunks(h.Size(), 1u << 14,
                           [&](uint32_t, uint64_t b, uint64_t e)
                               {
                                   for (uint64_t i = b; i != e; ++i)
                                       acc[i]
                                           = sppm::DepRec{ 0.f, 0.f, 0.f, 0u };
                               });
        };
    if (!accumulate)
        {
            if (haveS && !runS)
                zero(hS);
            if (haveV && !runV)
                zero(hV);
        }

    typename sppm::GatherKernel<sppm::SurfacePolicy>::Config cS;
    cS.grid = &arena_.gridS;
    cS.hits = &hS;
    cS.policy = &sp;
    cS.planeTol = params_.planeTol;
    cS.accumulate = accumulate;
    typename sppm::GatherKernel<sppm::VolumePolicy>::Config cV;
    cV.grid = &arena_.gridV;
    cV.hits = &hV;
    cV.policy = &vp;
    cV.planeTol = 0.f;
    cV.accumulate = accumulate;
    const sppm::GatherKernel<sppm::SurfacePolicy> kS(cS);
    const sppm::GatherKernel<sppm::VolumePolicy> kV(cV);

    const uint64_t nbS = runS ? hS.Blocks() : 0u;
    const uint64_t nbV = runV ? hV.Blocks() : 0u;
    const uint64_t nb = nbS + nbV;
    if (!nb)
        return;
    // A block's cost depends on photon density, so keep the claim
    // short enough that the last one is a few microseconds.
    const uint64_t grain
        = std::clamp<uint64_t>(nb / (uint64_t(WorkerCount()) * 64u), 1u, 8u);
    ParallelDynamic(nb, grain,
                    [&](uint32_t, uint64_t b, uint64_t e)
                        {
                            if (b < nbS)
                                kS.Run(uint32_t(b), uint32_t(std::min(e, nbS)));
                            if (e > nbS)
                                kV.Run(uint32_t(std::max(b, nbS) - nbS),
                                       uint32_t(e - nbS));
#ifdef LUX2_SPPM_DEBUG
                            SppmPhotonFlush();
#endif
                        });
}

// =========================================================================
// Update + resolve
// =========================================================================
void
SPPMIntegrator::UpdateAndResolve(Film &dest, uint32_t pass)
{
    const double alpha = params_.alpha;
    const bool proba = params_.useProba;
    const double gProba = (double(pass) + alpha) / double(pass + 1u);
    const double Ne = std::max(stats_.photonsEmitted, 1.0);

    sppm::PixelState *px = arena_.px.data();
    float *indirect = arena_.indirect.data();
    uint32_t *slotS = arena_.slotS.data(), *slotV = arena_.slotV.data();
    const sppm::DepRec *accS = arena_.hitS.Size() ? arena_.hitS.Acc() : nullptr;
    const sppm::DepRec *accV = arena_.hitV.Size() ? arena_.hitV.Acc() : nullptr;
    for (uint32_t w = 0; w < arena_.nWorkers; ++w)
        {
            arena_.workers[w].v.maxR2S = arena_.workers[w].v.maxR2V = 0.f;
            arena_.workers[w].v.deposited = 0;
        }
#ifdef LUX2_SPPM_DEBUG
    SppmDiagStore *ds = diagStore_.get();
    const float thr = params_.diagThreshold;
    const uint32_t diagPass = stats_.pass;
    const uint32_t w0 = arena_.w;
#endif

    ParallelChunks(
        arena_.pixels, kGrainUpdate,
        [&](uint32_t wi, uint64_t b, uint64_t e)
            {
                sppm::WorkerState &ws = arena_.workers[wi].v;
                float mxS = ws.maxR2S, mxV = ws.maxR2V;
                uint64_t dep = ws.deposited;
                for (uint64_t i = b; i != e; ++i)
                    {
                        sppm::PixelState &p = px[i];
                        // This pass's accumulators slot maps are consumed
                        // here so the next pass starts clean.
                        sppm::DepRec d{ 0.f, 0.f, 0.f, 0u }, dv = d;
                        if (slotS[i] != sppm::INVALID_HP)
                            {
                                d = accS[slotS[i]];
                                slotS[i] = sppm::INVALID_HP;
                                p.seen = 1;
                            }
                        if (slotV[i] != sppm::INVALID_HP)
                            {
                                dv = accV[slotV[i]];
                                slotV[i] = sppm::INVALID_HP;
                                p.seenV = 1;
                            }
                        dep += d.c;

                        // Surface update (Legacy proba).
                        const double M = double(d.c);
                        const double Np = p.N;
                        double g = 1.0;
                        if (proba)
                            g = gProba;
                        else if (M > 0.0)
                            g = alpha * (Np + M) / (alpha * Np + M);
                        if (g <= 0.0 || !std::isfinite(g))
                            g = 1.0;
                        p.R2 *= float(g);
                        p.tau[0] = float((double(p.tau[0]) + double(d.x)) * g);
                        p.tau[1] = float((double(p.tau[1]) + double(d.y)) * g);
                        p.tau[2] = float((double(p.tau[2]) + double(d.z)) * g);
                        p.N = Np + M;

                        // Volume update.
                        const double Mv = double(dv.c);
                        const double Npv = p.NV;
                        double gv = 1.0;
                        if (proba)
                            gv = gProba;
                        else if (Mv > 0.0)
                            gv = alpha * (Npv + Mv) / (alpha * Npv + Mv);
                        if (gv <= 0.0 || !std::isfinite(gv))
                            gv = 1.0;
                        p.R2V *= float(std::pow(gv, 2.0 / 3.0));
                        p.tauV[0]
                            = float((double(p.tauV[0]) + double(dv.x)) * gv);
                        p.tauV[1]
                            = float((double(p.tauV[1]) + double(dv.y)) * gv);
                        p.tauV[2]
                            = float((double(p.tauV[2]) + double(dv.z)) * gv);
                        p.NV = Npv + Mv;

                        mxS = std::max(mxS, p.R2);
                        mxV = std::max(mxV, p.R2V);

                        // Resolve for L = tau / (pi R^2 Ne), tauV / (4/3 pi R^3
                        // Ne).
                        double x = 0.0, y = 0.0, z = 0.0;
                        if (p.seen)
                            {
                                const double R2 = p.R2;
                                if (R2 > 0.0)
                                    {
                                        const double inv
                                            = 1.0 / (double(PI) * R2 * Ne);
                                        x += p.tau[0] * inv;
                                        y += p.tau[1] * inv;
                                        z += p.tau[2] * inv;
#ifdef LUX2_SPPM_DEBUG
                                        SppmRecordResolve(
                                            ds, thr, diagPass, uint32_t(i % w0),
                                            uint32_t(i / w0),
                                            float(p.tau[1] * inv), p.tau[1],
                                            p.R2, Ne, d.c, false);
#endif
                                    }
                            }
                        if (p.seenV)
                            {
                                const double R2V = p.R2V;
                                if (R2V > 0.0)
                                    {
                                        const double R3 = std::pow(R2V, 1.5);
                                        const double inv
                                            = 1.0
                                              / ((4.0 / 3.0) * double(PI) * R3
                                                 * Ne);
                                        x += p.tauV[0] * inv;
                                        y += p.tauV[1] * inv;
                                        z += p.tauV[2] * inv;
#ifdef LUX2_SPPM_DEBUG
                                        SppmRecordResolve(
                                            ds, thr, diagPass, uint32_t(i % w0),
                                            uint32_t(i / w0),
                                            float(p.tauV[1] * inv), p.tauV[1],
                                            p.R2V, Ne, dv.c, true);
#endif
                                    }
                            }
                        indirect[i * 3 + 0] = float(x);
                        indirect[i * 3 + 1] = float(y);
                        indirect[i * 3 + 2] = float(z);
                    }
                ws.maxR2S = mxS;
                ws.maxR2V = mxV;
                ws.deposited = dep;
            });

    float bS = 0.f, bV = 0.f;
    uint64_t deposited = 0;
    for (uint32_t w = 0; w < arena_.nWorkers; ++w)
        {
            bS = std::max(bS, arena_.workers[w].v.maxR2S);
            bV = std::max(bV, arena_.workers[w].v.maxR2V);
            deposited += arena_.workers[w].v.deposited;
        }
    arena_.boundR2S = bS;
    arena_.boundR2V = bV;
#ifdef LUX2_SPPM_DEBUG
    SppmCountPhotons(params_.photonsPerPass, deposited);
#else
    (void)deposited;
#endif
    dest.SetIndirectXYZ(indirect);
}

// Create!
std::shared_ptr<SurfaceIntegrator>
SPPMIntegrator::CreateSurfaceIntegrator(const PluginContext &ctx)
{
    const ParamSet &ps = ctx.Params();
    sppm::Params p;
    p.photonsPerPass
        = uint32_t(std::max(1, ps.FindOneInt("photonperpass", 1000000)));
    p.maxEyeDepth = std::min(ps.FindOneInt("maxeyedepth", 16), int(MAX_DEPTH));
    p.maxPhotonDepth
        = std::min(ps.FindOneInt("maxphotondepth", 16), int(MAX_DEPTH));
    p.alpha = double(ps.FindOneFloat("alpha", .7f));
    p.startRadiusScale = ps.FindOneFloat("startradius", 2.f);
    p.includeEnvironment = ps.FindOneBool("includeenvironment", true);
    p.directLightSampling = ps.FindOneBool("directlightsampling", true);
    p.storeGlossy = ps.FindOneBool("storeglossy", false);
    p.useProba = ps.FindOneBool("useproba", true);
    p.planeTol = ps.FindOneFloat("planetol", 0.f);
    p.wavelengthStrata = uint32_t(
        std::max(0, ps.FindOneInt("wavelengthstratificationpasses", 8)));
    p.lightStrategy = ps.FindOneString("lightstrategy", "one");
    p.lightPathStrategy = ps.FindOneString("lightpathstrategy", "one");
    p.pixelSampler = ps.FindOneString("pixelsampler", "hilbert");

    // Participating media.
    p.storeVolume = ps.FindOneBool("storevolume", true);
    p.startRadiusVolume = ps.FindOneFloat("startradiusvolume", 0.f);
    p.maxPhotonVolumeDepth
        = std::min(ps.FindOneInt("maxphotonvolumedepth", -1), int(MAX_DEPTH));

    // Firefly diagnosis (requires LUX2_SPPM_DEBUG build).
    p.diag = ps.FindOneBool("diag", false);
    p.diagThreshold = ps.FindOneFloat("diagthreshold", 0.f);

    // These parameters are ignored, but accepted for compatibility.
    const std::string acc = ps.FindOneString("lookupaccel", "hybridhashgrid");
    if (acc == "kdtree")
        LOG(LUX_WARNING, LUX_NOERROR)
            << "SPPM: lookupaccel \"kdtree\" is not implemented; using "
               "hash grid";
    const std::string psamp = ps.FindOneString("photonsampler", "halton");
    if (psamp == "amc")
        LOG(LUX_WARNING, LUX_NOERROR)
            << "SPPM: photonsampler \"amc\" is not implemented; using "
               "lowdiscrepancy";

    return std::make_shared<SPPMIntegrator>(p);
}

LUX2_REGISTER_SURFACE_INTEGRATOR(SPPMIntegrator, "sppm");

} // namespace lux2
