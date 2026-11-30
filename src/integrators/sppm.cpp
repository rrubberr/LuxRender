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
        m_arenaStale = true;
        m_radiusSeeded = false;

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
    }

    void SPPMIntegrator::End(const Scene &) {}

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
                EyePhase(scene, dest, sampler, basis, sw); // parallel over tiles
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
                                  uint64_t basis, const SpectrumWavelengthsP &sw)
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
                            m_eyePixelSampler.get());
                }
            });
    }

    void SPPMIntegrator::EyeTile(const Scene &scene, const Tile &tile, Film &dest,
                                 Sampler &sampler, uint64_t basis,
                                 const SpectrumWavelengthsP &sw,
                                 const PixelSampler *psProto)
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
            RefillLanes(st, &camera, sampler, jobs, basis, 1);
            st.core.sw = sw; // pass wide wavelength overrides the per lane one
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
                RefillLanes(st, &camera, sampler, jobs, basis);
                st.core.sw = sw;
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
    }

    // =========================================================================
    // Compaction and radius reduction
    // =========================================================================
    void SPPMIntegrator::CompactAndInitRadius(uint32_t /*pass*/)
    {
        const size_t P = m_arena.pixels;
        const uint32_t nChunks =
            uint32_t((P + kGrainData - 1) / kGrainData);
        std::vector<uint32_t> chunkCount(nChunks + 1u, 0u);
        const uint32_t *g = m_arena.gridByPx.data();

        tbb::parallel_for(0u, nChunks, [&](uint32_t c)
                          {
            const size_t a = size_t(c) * kGrainData;
            const size_t b = std::min(P, a + kGrainData);
            uint32_t n = 0;
            for (size_t i = a; i < b; ++i)
                n += (g[i * 8u + sppm::GW_ID] != sppm::INVALID_HP);
            chunkCount[c] = n; });
        // Exclusive scan over chunk counts.
        uint32_t run = 0;
        for (uint32_t c = 0; c < nChunks; ++c)
        {
            const uint32_t n = chunkCount[c];
            chunkCount[c] = run;
            run += n;
        }
        m_nValid = run;

        // Initial radius.
        if (!m_radiusSeeded && run > 0)
        {
            struct BB
            {
                float lo[3], hi[3];
            };
            const BB id{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
            const BB bb = tbb::parallel_reduce(
                tbb::blocked_range<size_t>(0, P, kGrainScan), id,
                [&](const tbb::blocked_range<size_t> &r, BB acc)
                {
                    for (size_t i = r.begin(); i != r.end(); ++i)
                    {
                        if (g[i * 8u + sppm::GW_ID] == sppm::INVALID_HP)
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
            const float ext = ((bb.hi[0] - bb.lo[0]) + (bb.hi[1] - bb.lo[1]) +
                               (bb.hi[2] - bb.lo[2])) /
                              3.f;
            float R0 = m_p.startRadiusScale * ext /
                       std::sqrt(float(run)) * 2.f;
            // Floor at EPS_RAY so R0*R2 stays finite.
            if (!(R0 > EPS_RAY) || !std::isfinite(R0))
                R0 = EPS_RAY;
            std::fill(m_arena.R2.begin(), m_arena.R2.end(), R0 * R0);
            m_radiusSeeded = true;
        }

        // Copy valid records, patching in the search radius.
        const float *R2 = m_arena.R2.data();
        uint32_t *out = m_arena.gridRecs.data();
        tbb::parallel_for(0u, nChunks, [&](uint32_t c)
                          {
            const size_t a = size_t(c) * kGrainData;
            const size_t b = std::min(P, a + kGrainData);
            size_t o = chunkCount[c];
            for (size_t i = a; i < b; ++i)
            {
                if (g[i * 8u + sppm::GW_ID] == sppm::INVALID_HP)
                    continue;
                std::memcpy(out + o * 8u, g + i * 8u, 8u * sizeof(uint32_t));
                const float r = std::sqrt(R2[i]);
                out[o * 8u + sppm::GW_R] = std::bit_cast<uint32_t>(r);
                m_arena.seen[i] = 1;
                ++o;
            } });
    }

    void SPPMIntegrator::BuildGrid()
    {
        const uint32_t n = m_nValid;
        if (n == 0)
        {
            m_grid.BuildSpheres(nullptr, 0, 1.f, sppm::GW_R, sppm::GW_ID, false);
            return;
        }
        // Cell = 2 * current max radius: every sphere spans <= 2 cells/axis.
        const uint32_t *recs = m_arena.gridRecs.data();
        const float maxR = tbb::parallel_reduce(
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
        m_grid.BuildSpheres(recs, n, 2.f * maxR, sppm::GW_R, sppm::GW_ID,
                            m_p.planeTol > 0.f, sppm::GW_NG);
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
                                  m_arena.dep[i] = sppm::DepRec{};
                          });
        if (m_grid.Empty() || !m_ctx.nLights)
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
                hooks.passSeed = passSeed;
                hooks.table = m_ctx.table;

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
                }
            });
    }

    // L_indirect(pixel) = tau / (pi R^2 Ne).
    void SPPMIntegrator::ResolveIndirect(Film &dest)
    {
        const double Ne = std::max(m_stats.photonsEmitted, 1.0);
        const size_t P = m_arena.pixels;
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, P, kGrainScan),
            [&](const tbb::blocked_range<size_t> &r)
            {
                for (size_t i = r.begin(); i != r.end(); ++i)
                {
                    if (!m_arena.seen[i])
                    {
                        m_arena.indirect[i * 3 + 0] = 0.f;
                        m_arena.indirect[i * 3 + 1] = 0.f;
                        m_arena.indirect[i * 3 + 2] = 0.f;
                        continue;
                    }
                    const double R2 = m_arena.R2[i];
                    if (!(R2 > 0.0))
                        continue;
                    const double inv = 1.0 / (double(PI) * R2 * Ne);
                    m_arena.indirect[i * 3 + 0] =
                        float(m_arena.tauX[i] * inv);
                    m_arena.indirect[i * 3 + 1] =
                        float(m_arena.tauY[i] * inv);
                    m_arena.indirect[i * 3 + 2] =
                        float(m_arena.tauZ[i] * inv);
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
