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
#include <tbb/parallel_reduce.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lux2
{
    namespace
    {
    // =========================================================================
    // Work Unit Sizes
    // =========================================================================

        // Photons processed per parallel task: smaller doubles
        // setup cost, larger loses TBB stealing.
        constexpr uint32_t kPhotonBatch = 1u << 10;

        // Per pixel grain: reads dep + writes tau/N/R2.
        constexpr uint32_t kGrainUpdate = 1u << 12;

        // Eye-pass tile edge (spatial, not a chunk grain).
        constexpr int kTile = 32;

        // Scalar draw from the mixer.
        inline float Hash01(uint64_t x)
        {
            return float(SplitMix64(x) >> 40) * (1.f / float(1u << 24));
        }
    } // namespace

    void SPPMIntegrator::Start(const Scene &scene)
    {
        m_scene = &scene;
        m_lsD.clear();
        m_lsP.clear();
        const int groups = std::max(1, scene.LightGroupCount());
        for (int g = 0; g < groups; ++g)
        {
            m_lsD.push_back(CreateLightsSamplingStrategy(
                m_p.lightStrategy, scene.GroupLights(g), g, scene,
                LightRole::Direct));
            m_lsP.push_back(CreateLightsSamplingStrategy(
                m_p.lightPathStrategy, scene.GroupLights(g), g, scene,
                LightRole::LightPath));
        }
        TileCtxOptions opts;
        opts.prebuiltD = &m_lsD;
        opts.prebuiltP = &m_lsP;
        BuildTileCtx(scene, opts, m_ctx);
        m_stats = {};
        m_nValid = 0;
        m_nValidV = 0;
        m_arenaStale = true;
        m_radiusSeeded = false;
        m_radiusSeededV = false;
        // Medium enclosing the camera origin.
        m_camMedium = UInt32P(scene.CameraMediumID());

        // Resolve the eye pass traversal order from the pixelsampler.
        {
            auto &psReg = DynamicLoader::registeredPixelSamplers();
            std::string name = m_p.pixelSampler;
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
                m_eyePixelSampler = it->second(pctx);
            }
        }

        // Photons get their own ld stream sized to the pass.
        m_photonSampler =
            std::make_unique<LDSampler>(m_p.photonsPerPass, 0);

#ifdef LUX2_SPPM_DEBUG
        if (m_p.diag && m_p.diagThreshold > 0.f && !m_diagStore)
            m_diagStore = std::make_unique<SppmDiagStore>();
#endif
    }

    SPPMIntegrator::~SPPMIntegrator() = default;

    void SPPMIntegrator::End(const Scene &)
    {
#ifdef LUX2_SPPM_DEBUG
        if (m_diagStore)
            SppmEndDump(*m_diagStore, m_p.diagThreshold);
#endif
    }

    void SPPMIntegrator::RenderTile(const Scene &, const Tile &, Film &, Sampler &,
                                    IntegratorWorkerState *, uint64_t, uint32_t)
    {
        LOG(LUX_ERROR, LUX_SEVERE)
            << "SPPM: RenderTile called; the driver must use RenderPass";
    }

    // Eye and photons share one wavelength per pass.
    SpectrumWavelengthsP SPPMIntegrator::PassWavelength(uint32_t pass) const
    {
        float u;
        if (m_p.wavelengthStrata == 0)
            u = Hash01(0xA11CEull ^ pass);
        else
        {
            const uint32_t S = m_p.wavelengthStrata;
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

    void SPPMIntegrator::RenderPass(const Scene &scene, Film &dest,
                                    Sampler &sampler, uint32_t pass,
                                    uint64_t sampleBasis)
    {
        const uint32_t W = uint32_t(dest.XCount()), H = uint32_t(dest.YCount());
        if (m_arena.pixels != size_t(W) * size_t(H) || m_arenaStale)
        {
            m_arena.Init(W, H); // zeroes R2/N/tau/seen/dep/gridByPx
            m_arenaStale = false;
        }

        const uint64_t basis = SplitMix64(sampleBasis ^ (uint64_t(pass) << 32));
        const SpectrumWavelengthsP sw = PassWavelength(pass);

        {
            SppmTimer passTimer(SPPM_PH_PASS);

            // A pixel without a hitpoint this pass must not keep last pass's
            // grid record!
            {
                SppmTimer t(SPPM_PH_INVALIDATE);
                const size_t P = m_arena.pixels;
                uint32_t *g = m_arena.gridByPx.data();
                tbb::parallel_for(tbb::blocked_range<size_t>(0, P, kGrainScan),
                                  [&](const tbb::blocked_range<size_t> &r)
                                  {
                                      for (size_t i = r.begin(); i != r.end(); ++i)
                                          g[i * 8u + sppm::GW_ID] =
                                              sppm::INVALID_HP;
                                  });
            }

            {
                SppmTimer t(SPPM_PH_EYE);
                EyePhase(scene, dest, sampler, basis, sw,
                         pass); // parallel over tiles
            }
            {
                SppmTimer t(SPPM_PH_COMPACT);
                CompactAndInitRadius(pass); // parallel scan
            }
            {
                SppmTimer t(SPPM_PH_GRID);
                BuildGrid(); // parallel
            }
            {
                SppmTimer t(SPPM_PH_PHOTON);
                PhotonPhase(*m_photonSampler, pass, basis, sw); // parallel
            }
            m_stats.photonsEmitted += double(m_p.photonsPerPass);
#ifdef LUX2_SPPM_DEBUG
            {
                const auto *dep = m_arena.dep.data();
                const size_t P = m_arena.pixels;
                const uint64_t deposited = tbb::parallel_reduce(
                    tbb::blocked_range<size_t>(0, P, kGrainScan), uint64_t(0),
                    [&](const tbb::blocked_range<size_t> &r, uint64_t acc)
                    {
                        for (size_t i = r.begin(); i != r.end(); ++i)
                            acc += dep[i].c;
                        return acc;
                    },
                    [](uint64_t a, uint64_t b)
                    { return a + b; });
                SppmCountPhotons(m_p.photonsPerPass, deposited);
            }
#endif
            {
                SppmTimer t(SPPM_PH_UPDATE);
                UpdatePhase(pass); // parallel over pixels
            }
            {
                SppmTimer t(SPPM_PH_RESOLVE);
                ResolveIndirect(dest); // parallel over pixels
            }
            m_stats.pass = pass + 1;
        } // passTimer records SPPM_PH_PASS before the summary

        SppmCountHitpoints(m_nValid);
        SppmPassEnd(pass);
    }

    // =========================================================================
    // Eye
    // =========================================================================
    void SPPMIntegrator::EyePhase(const Scene &scene, Film &dest, Sampler &sampler,
                                  uint64_t basis, const SpectrumWavelengthsP &sw,
                                  uint32_t pass)
    {
        const int xStart = dest.XStart(), yStart = dest.YStart();
        const int nx = (int(m_arena.w) + kTile - 1) / kTile;
        const int ny = (int(m_arena.h) + kTile - 1) / kTile;
        tbb::parallel_for(
            tbb::blocked_range<int>(0, nx * ny, 1),
            [&](const tbb::blocked_range<int> &r)
            {
                for (int t = r.begin(); t != r.end(); ++t)
                {
                    // Tiles are in film coordinates: offset by the crop
                    // origin and clamp to the crop extent.
                    Tile tile;
                    tile.x0 = xStart + (t % nx) * kTile;
                    tile.y0 = yStart + (t / nx) * kTile;
                    tile.x1 =
                        std::min(tile.x0 + kTile, xStart + int(m_arena.w));
                    tile.y1 =
                        std::min(tile.y0 + kTile, yStart + int(m_arena.h));
                    EyeTile(scene, tile, dest, sampler, basis, sw,
                            m_eyePixelSampler.get(), pass);
                }
            });
    }

    void SPPMIntegrator::EyeTile(const Scene &scene, const Tile &tile, Film &dest,
                                 Sampler &sampler, uint64_t basis,
                                 const SpectrumWavelengthsP &sw,
                                 const PixelSampler *psProto, uint32_t pass)
    {
        const Camera &camera = scene.GetCamera();

        // Each tile runs on its own worker and a PixelSampler instance must not
        // be shared, so clone.
        std::unique_ptr<PixelSampler> ps =
            psProto ? psProto->Clone() : nullptr;

        sppm::EyeHooks hooks;
        hooks.prm = &m_p;
        hooks.xStart = dest.XStart();
        hooks.yStart = dest.YStart();
        hooks.xCount = m_arena.w;
        hooks.hCount = m_arena.h;
        hooks.aux = m_arena.aux.data();
        hooks.gridByPx = m_arena.gridByPx.data();

#ifdef LUX2_SPPM_DEBUG
        SppmDiagLocal dl;
        hooks.diag = m_diagStore ? &dl : nullptr;
        hooks.diagThreshold = m_p.diagThreshold;
        hooks.pass = pass;
#endif

        PathConfig cfg;
        cfg.FULL_MIS = false; // NEE only
        cfg.NEE = m_p.directLightSampling;
        cfg.includeEnv = m_p.includeEnvironment;
        cfg.maxDepth = m_p.maxEyeDepth;
        cfg.rrEfficiency = true;
        cfg.rrProb = FloatP(0.65f);

        sppm::SppmEyeConsumer cons(m_ctx, cfg, hooks);
        PathLanes &st = cons.Tail();
        st.core.alive = MaskP(false);
        st.prevIsMedium = MaskP(false);
        st.prevRecvHasN = MaskP(true);

        RetireBuffer retire;

        // One sample per pixel per pass.
        auto walk = [&](auto &jobs)
        {
            // Refill dead lanes.
            auto refill = [&](int k)
            {
                const MaskP deadBefore = !st.core.alive;
                RefillLanes(st, &camera, sampler, jobs, basis, k);
                st.core.sw = sw;
                st.core.medium = select(deadBefore && st.core.alive,
                                        m_camMedium, st.core.medium);
            };
            refill(1);
            while (any(st.core.alive))
            {
                const MaskP before = st.core.alive;
                Event ev =
                    Advance<Dir::Eye>(m_ctx, st.core, cons, st.core.alive);
                cons.OnEvent(st.core, ev);
                cons.OnVertex(
                    SamplerSource{sampler, st.core.seed, st.core.sampleIdx},
                    st.core, ev);
                cons.Survival(st.core);
                cons.PostVertex(st.core, ev);

                const MaskP finished = before && !st.core.alive;
                if (any(finished))
                {
                    retire.Push({st.x, st.y, st.alpha, st.camWeight, st.L,
                                 st.core.sw.w},
                                finished);
                    retire.Flush(dest, false);
                }
                refill(2);
            }
        };

        if (ps)
        {
            PixelSamplerCursor jobs(ps.get(), tile, 1u);
            walk(jobs);
        }
        else
        {
            JobCursor jobs(tile, 1u);
            walk(jobs);
        }
        retire.Flush(dest, true);

#ifdef LUX2_SPPM_DEBUG
        if (m_diagStore)
            SppmMergeTile(*m_diagStore, dl);
#endif
    }

    // =========================================================================
    // Compaction and radius reduction
    // =========================================================================
    void SPPMIntegrator::CompactAndInitRadius(uint32_t /*pass*/)
    {
        const size_t P = m_arena.pixels;
        const uint32_t nChunks =
            uint32_t((P + kGrainData - 1) / kGrainData);
        // Counts split by hitpoint kind.
        std::vector<uint32_t> chunkS(nChunks + 1u, 0u),
            chunkV(nChunks + 1u, 0u);
        const uint32_t *g = m_arena.gridByPx.data();

        tbb::parallel_for(0u, nChunks, [&](uint32_t c)
                          {
            const size_t a = size_t(c) * kGrainData;
            const size_t b = std::min(P, a + kGrainData);
            uint32_t ns = 0, nv = 0;
            for (size_t i = a; i < b; ++i)
            {
                const uint32_t id = g[i * 8u + sppm::GW_ID];
                if (id == sppm::INVALID_HP)
                    continue;
                (id & sppm::HP_VOLUME_BIT ? nv : ns)++;
            }
            chunkS[c] = ns;
            chunkV[c] = nv; });

        // Exclusive scans over the chunk counts.
        uint32_t runS = 0, runV = 0;
        for (uint32_t c = 0; c < nChunks; ++c)
        {
            const uint32_t ns = chunkS[c], nv = chunkV[c];
            chunkS[c] = runS;
            chunkV[c] = runV;
            runS += ns;
            runV += nv;
        }
        m_nValid = runS;
        m_nValidV = runV;

        // Bounding box of hitpoints.
        auto bbox = [&](bool volume)
        {
            struct BB
            {
                float lo[3], hi[3];
            };
            const BB id{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
            return tbb::parallel_reduce(
                tbb::blocked_range<size_t>(0, P, kGrainScan), id,
                [&](const tbb::blocked_range<size_t> &r, BB acc)
                {
                    for (size_t i = r.begin(); i != r.end(); ++i)
                    {
                        const uint32_t id = g[i * 8u + sppm::GW_ID];
                        if (id == sppm::INVALID_HP ||
                            bool(id & sppm::HP_VOLUME_BIT) != volume)
                            continue;
                        for (int k = 0; k < 3; ++k)
                        {
                            const float v =
                                std::bit_cast<float>(g[i * 8u + k]);
                            acc.lo[k] = std::min(acc.lo[k], v);
                            acc.hi[k] = std::max(acc.hi[k], v);
                        }
                    }
                    return acc;
                },
                [](BB a, const BB &b)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        a.lo[k] = std::min(a.lo[k], b.lo[k]);
                        a.hi[k] = std::max(a.hi[k], b.hi[k]);
                    }
                    return a;
                });
        };

        // Initial surface radius (2D disk spacing ~ ext / sqrt(N)).
        if (!m_radiusSeeded && runS > 0)
        {
            const auto bb = bbox(false);
            const float ext = ((bb.hi[0] - bb.lo[0]) + (bb.hi[1] - bb.lo[1]) +
                               (bb.hi[2] - bb.lo[2])) /
                              3.f;
            float R0 = m_p.startRadiusScale * ext / std::sqrt(float(runS)) * 2.f;
            if (!(R0 > EPS_RAY) || !std::isfinite(R0))
                R0 = EPS_RAY;
            std::fill(m_arena.R2.begin(), m_arena.R2.end(), R0 * R0);
            m_radiusSeeded = true;
        }

        // Initial volume radius (3D ball spacing ~ ext / cbrt(N)).
        if (!m_radiusSeededV && runV > 0)
        {
            const auto bb = bbox(true);
            const float ext = ((bb.hi[0] - bb.lo[0]) + (bb.hi[1] - bb.lo[1]) +
                               (bb.hi[2] - bb.lo[2])) /
                              3.f;
            float R0v = m_p.startRadiusVolume > 0.f
                            ? m_p.startRadiusVolume
                            : m_p.startRadiusScale * ext /
                                      std::cbrt(float(runV)) * 2.f;
            if (!(R0v > EPS_RAY) || !std::isfinite(R0v))
                R0v = EPS_RAY;
            std::fill(m_arena.R2V.begin(), m_arena.R2V.end(), R0v * R0v);
            m_radiusSeededV = true;
        }

        // Copy valid records.
        const float *R2 = m_arena.R2.data();
        const float *R2V = m_arena.R2V.data();
        uint32_t *outS = m_arena.gridRecs.data();
        uint32_t *outV = m_arena.gridRecsV.data();
        tbb::parallel_for(0u, nChunks, [&](uint32_t c)
                          {
            const size_t a = size_t(c) * kGrainData;
            const size_t b = std::min(P, a + kGrainData);
            size_t oS = chunkS[c], oV = chunkV[c];
            for (size_t i = a; i < b; ++i)
            {
                const uint32_t id = g[i * 8u + sppm::GW_ID];
                if (id == sppm::INVALID_HP)
                    continue;
                if (id & sppm::HP_VOLUME_BIT)
                {
                    std::memcpy(outV + oV * 8u, g + i * 8u,
                                8u * sizeof(uint32_t));
                    outV[oV * 8u + sppm::GW_R] =
                        std::bit_cast<uint32_t>(std::sqrt(R2V[i]));
                    outV[oV * 8u + sppm::GW_ID] = id & ~sppm::HP_VOLUME_BIT;
                    m_arena.seenV[i] = 1;
                    ++oV;
                }
                else
                {
                    std::memcpy(outS + oS * 8u, g + i * 8u,
                                8u * sizeof(uint32_t));
                    outS[oS * 8u + sppm::GW_R] =
                        std::bit_cast<uint32_t>(std::sqrt(R2[i]));
                    m_arena.seen[i] = 1;
                    ++oS;
                }
            } });
    }

    void SPPMIntegrator::BuildGrid()
    {
        // Max radius over a compacted record array (radius in GW_R).
        auto maxRadius = [](const uint32_t *recs, uint32_t n)
        {
            return tbb::parallel_reduce(
                tbb::blocked_range<uint32_t>(0, n, kGrainScan), 0.f,
                [&](const tbb::blocked_range<uint32_t> &r, float acc)
                {
                    for (uint32_t i = r.begin(); i != r.end(); ++i)
                        acc = std::max(
                            acc,
                            std::bit_cast<float>(recs[i * 8u + sppm::GW_R]));
                    return acc;
                },
                [](float a, float b)
                { return std::max(a, b); });
        };

        // Surface grid. Cell = 2 * current max radius every sphere spans
        // <= 2 cells/axis.
        if (m_nValid == 0)
            m_grid.BuildSpheres(nullptr, 0, 1.f, sppm::GW_R, sppm::GW_ID,
                                false);
        else
        {
            const uint32_t *recs = m_arena.gridRecs.data();
            const float maxR = maxRadius(recs, m_nValid);
            m_grid.BuildSpheres(recs, m_nValid, 2.f * maxR, sppm::GW_R,
                                sppm::GW_ID, m_p.planeTol > 0.f, sppm::GW_NG);
        }

        // Volume grid: plain ball records, no plane test.
        if (m_nValidV == 0)
            m_gridV.BuildSpheres(nullptr, 0, 1.f, sppm::GW_R, sppm::GW_ID,
                                 false);
        else
        {
            const uint32_t *recsV = m_arena.gridRecsV.data();
            const float maxRv = maxRadius(recsV, m_nValidV);
            m_gridV.BuildSpheres(recsV, m_nValidV, 2.f * maxRv, sppm::GW_R,
                                 sppm::GW_ID, /*plane*/ false);
        }
    }

    // Photons
    void SPPMIntegrator::PhotonPhase(Sampler &sampler, uint32_t pass,
                                     uint64_t basis,
                                     const SpectrumWavelengthsP &sw)
    {
        const size_t P = m_arena.pixels;
        tbb::parallel_for(tbb::blocked_range<size_t>(0, P, kGrainScan),
                          [&](const tbb::blocked_range<size_t> &r)
                          {
                              for (size_t i = r.begin(); i != r.end(); ++i)
                              {
                                  m_arena.dep[i] = sppm::DepRec{};
                                  m_arena.depV[i] = sppm::DepRec{};
                              }
                          });
        if ((m_grid.Empty() && m_gridV.Empty()) || !m_ctx.nLights)
            return;

        const uint32_t total = m_p.photonsPerPass;
        // Photon index.
        const uint32_t passSeed =
            uint32_t(SplitMix64(basis ^ 0xF07015ull) >> 32);

#ifdef LUX2_SPPM_DEBUG
        const unsigned long long phaseWallT0 = SppmRdtsc();
#endif
        tbb::parallel_for(
            tbb::blocked_range<uint32_t>(0u, total, kPhotonBatch),
            [&](const tbb::blocked_range<uint32_t> &range)
            {
                const uint32_t first = range.begin();
                const uint32_t last = range.end();
#ifdef LUX2_SPPM_DEBUG
                // Worker lambda cycles.
                const unsigned long long chunkT0 = SppmRdtsc();
#endif

                sppm::PhotonHooks hooks;
                hooks.prm = &m_p;
                hooks.grid = &m_grid;
                hooks.aux = m_arena.aux.data();
                hooks.dep = m_arena.dep.data();
                hooks.gridV = m_gridV.Empty() ? nullptr : &m_gridV;
                hooks.depV = m_arena.depV.data();
                hooks.passSeed = passSeed;
                hooks.table = m_ctx.table;

#ifdef LUX2_SPPM_DEBUG
                SppmDiagLocal dl;
                hooks.diag = m_diagStore ? &dl : nullptr;
                hooks.diagThreshold = m_p.diagThreshold;
                hooks.pass = pass;
#endif

                sppm::PhotonConsumer cons(m_ctx, hooks, sw);
                sppm::PhotonLanes &st = cons.Tail();
                uint32_t next = first;

                auto refill = [&]()
                {
                    alignas(64) uint32_t idx[PACKET_WIDTH],
                        take[PACKET_WIDTH];
                    const MaskP dead = !st.core.alive;
                    alignas(64) float deadF[PACKET_WIDTH];
                    enoki::store_unaligned(
                        deadF, select(dead, FloatP(1.f), FloatP(0.f)));
                    bool any_ = false;
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                    {
                        take[i] = 0;
                        idx[i] = 0;
                        if (deadF[i] > 0.f && next < last)
                        {
                            idx[i] = next++;
                            take[i] = 1;
                            any_ = true;
                        }
                    }
                    if (!any_)
                        return;
                    const MaskP fill =
                        neq(enoki::load_unaligned<UInt32P>(take), UInt32P(0u));
                    cons.Spawn(fill, enoki::load_unaligned<UInt32P>(idx),
                               sampler);
                };

                for (;;)
                {
                    if (enoki::count(!st.core.alive) >= 2 ||
                        !any(st.core.alive))
                        refill();
                    if (!any(st.core.alive))
                    {
                        if (next >= last)
                            break;
                        continue;
                    }
                    Event ev;
                    {
                        SppmPhotonTimer tt(&PhotonStats::trace);
                        ev = Advance<Dir::Light>(m_ctx, st.core, cons,
                                                 st.core.alive);
                    }
                    cons.OnEvent(st.core, ev);
                    cons.OnVertex(
                        SamplerSource{sampler, st.core.seed, st.core.sampleIdx},
                        st.core, ev);
                    cons.Survival(st.core);
                    cons.PostVertex(st.core, ev);
                }
                {
                    // Shade the last partial packet of this chunk.
                    SppmPhotonTimer dt(&PhotonStats::deposit);
                    cons.FlushDeposits();
                }
#ifdef LUX2_SPPM_DEBUG
                if (m_diagStore)
                    SppmMergeTile(*m_diagStore, dl);
                SppmPhotonStats().chunk +=
                    uint64_t(SppmRdtsc() - chunkT0);
                SppmPhotonFlush();
#endif
            },
            tbb::simple_partitioner{});
#ifdef LUX2_SPPM_DEBUG
        SppmPhotonPhaseWall(SppmRdtsc() - phaseWallT0,
                            uint32_t(tbb::this_task_arena::max_concurrency()));
#endif
    }

    // Update.
    void SPPMIntegrator::UpdatePhase(uint32_t pass)
    {
        const size_t P = m_arena.pixels;
        const double alpha = m_p.alpha;
        const bool proba = m_p.useProba;
        // Proba.
        const double gProba =
            (double(pass) + alpha) / double(pass + 1u);

        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, P, kGrainUpdate),
            [&](const tbb::blocked_range<size_t> &r)
            {
                for (size_t i = r.begin(); i != r.end(); ++i)
                {
                    const double M = double(m_arena.dep[i].c);
                    const double Np = m_arena.N[i];
                    double g = 1.0;
                    if (proba)
                    {
                        // Shrink every pixel each pass.
                        g = gProba;
                    }
                    else if (M > 0.0)
                    {
                        // Lux non-proba where g = alpha*(P+M)/(alpha*P + M).
                        g = alpha * (Np + M) / (alpha * Np + M);
                    }
                    if (g <= 0.0 || !std::isfinite(g))
                        g = 1.0;

                    m_arena.R2[i] *= float(g);
                    const double gx = g, gy = g, gz = g;
                    m_arena.tauX[i] = float((double(m_arena.tauX[i]) +
                                             double(m_arena.dep[i].x)) *
                                            gx);
                    m_arena.tauY[i] = float((double(m_arena.tauY[i]) +
                                             double(m_arena.dep[i].y)) *
                                            gy);
                    m_arena.tauZ[i] = float((double(m_arena.tauZ[i]) +
                                             double(m_arena.dep[i].z)) *
                                            gz);
                    // Lux photonCount += accumPhotonCount (raw, not g*M).
                    m_arena.N[i] = Np + M;

                    // R^3 *= g R^2 *= g^(2/3); tau *= g unchanged.
                    const double Mv = double(m_arena.depV[i].c);
                    const double Npv = m_arena.NV[i];
                    double gv = 1.0;
                    if (proba)
                        gv = gProba;
                    else if (Mv > 0.0)
                        gv = alpha * (Npv + Mv) / (alpha * Npv + Mv);
                    if (gv <= 0.0 || !std::isfinite(gv))
                        gv = 1.0;
                    m_arena.R2V[i] *= float(std::pow(gv, 2.0 / 3.0));
                    m_arena.tauVX[i] = float((double(m_arena.tauVX[i]) +
                                              double(m_arena.depV[i].x)) *
                                             gv);
                    m_arena.tauVY[i] = float((double(m_arena.tauVY[i]) +
                                              double(m_arena.depV[i].y)) *
                                             gv);
                    m_arena.tauVZ[i] = float((double(m_arena.tauVZ[i]) +
                                              double(m_arena.depV[i].z)) *
                                             gv);
                    m_arena.NV[i] = Npv + Mv;
                }
            });
    }

    // L_indirect(pixel) = tau / (pi R^2 Ne).
    void SPPMIntegrator::ResolveIndirect(Film &dest)
    {
        const double Ne = std::max(m_stats.photonsEmitted, 1.0);
        const size_t P = m_arena.pixels;
#ifdef LUX2_SPPM_DEBUG
        SppmDiagStore *ds = m_diagStore.get();
        const float thr = m_p.diagThreshold;
        const uint32_t diagPass = m_stats.pass;
        const uint32_t w = m_arena.w;
#endif
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, P, kGrainScan),
            [&](const tbb::blocked_range<size_t> &r)
            {
                for (size_t i = r.begin(); i != r.end(); ++i)
                {
                    // Surface: tau / (pi R^2 Ne). Volume:
                    // tauV / ((4/3) pi R^3 Ne), with R^3 = (R^2)^1.5.
                    double x = 0.0, y = 0.0, z = 0.0;
                    if (m_arena.seen[i])
                    {
                        const double R2 = m_arena.R2[i];
                        if (R2 > 0.0)
                        {
                            const double inv = 1.0 / (double(PI) * R2 * Ne);
                            x += m_arena.tauX[i] * inv;
                            y += m_arena.tauY[i] * inv;
                            z += m_arena.tauZ[i] * inv;
#ifdef LUX2_SPPM_DEBUG
                            SppmRecordResolve(ds, thr, diagPass,
                                              uint32_t(i % w), uint32_t(i / w),
                                              float(m_arena.tauY[i] * inv),
                                              m_arena.tauY[i],
                                              m_arena.R2[i], Ne,
                                              m_arena.dep[i].c, false);
#endif
                        }
                    }
                    if (m_arena.seenV[i])
                    {
                        const double R2V = m_arena.R2V[i];
                        if (R2V > 0.0)
                        {
                            const double R3 = std::pow(R2V, 1.5);
                            const double inv =
                                1.0 / ((4.0 / 3.0) * double(PI) * R3 * Ne);
                            x += m_arena.tauVX[i] * inv;
                            y += m_arena.tauVY[i] * inv;
                            z += m_arena.tauVZ[i] * inv;
#ifdef LUX2_SPPM_DEBUG
                            SppmRecordResolve(ds, thr, diagPass,
                                              uint32_t(i % w), uint32_t(i / w),
                                              float(m_arena.tauVY[i] * inv),
                                              m_arena.tauVY[i],
                                              m_arena.R2V[i], Ne,
                                              m_arena.depV[i].c, true);
#endif
                        }
                    }
                    m_arena.indirect[i * 3 + 0] = float(x);
                    m_arena.indirect[i * 3 + 1] = float(y);
                    m_arena.indirect[i * 3 + 2] = float(z);
                }
            });
        dest.SetIndirectXYZ(m_arena.indirect.data());
    }

    // Create!
    std::shared_ptr<SurfaceIntegrator> SPPMIntegrator::CreateSurfaceIntegrator(
        const PluginContext &ctx)
    {
        const ParamSet &ps = ctx.Params();
        sppm::Params p;
        p.photonsPerPass =
            uint32_t(std::max(1, ps.FindOneInt("photonperpass", 1000000)));
        p.maxEyeDepth =
            std::min(ps.FindOneInt("maxeyedepth", 16), int(MAX_DEPTH));
        p.maxPhotonDepth =
            std::min(ps.FindOneInt("maxphotondepth", 16), int(MAX_DEPTH));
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
        p.maxPhotonVolumeDepth =
            std::min(ps.FindOneInt("maxphotonvolumedepth", -1), int(MAX_DEPTH));

        // Firefly diagnosis (requires a LUX2_SPPM_DEBUG build).
        p.diag = ps.FindOneBool("diag", false);
        p.diagThreshold = ps.FindOneFloat("diagthreshold", 0.f);

        // These parameters are ignored, but accepted for compatibility.
        const std::string acc =
            ps.FindOneString("lookupaccel", "hybridhashgrid");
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
