/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 *                                                                         *
 ***************************************************************************/
// Tests are machine generated. Proceed with caution!

// Verifies the LDSampler.

#include "samplers/lowdiscrepancy.h"
#include "core/qmc.h"
#include "core/math/vecp.h"

#include <enoki/array.h>

#include <cmath>
#include <iostream>
#include <vector>

using namespace lux2;

namespace
{

int g_failures = 0;

void
Check(bool cond, const char *what)
{
    if (!cond)
        {
            std::cerr << "  FAIL: " << what << std::endl;
            ++g_failures;
        }
    else
        {
            std::cout << "  ok:   " << what << std::endl;
        }
}

} // namespace

int
main()
{
    std::cout << "lux2 sampler_check (Stage 2)" << std::endl;

    // ---- 1. power-of-two rounding, floored at PACKET_WIDTH --------------
    {
        const uint32_t W = uint32_t(PACKET_WIDTH);
        Check(LDSampler(1, 0).SampleCount() == W, "spp 1 -> W");
        Check(LDSampler(W, 0).SampleCount() == W, "spp W -> W");
        Check(LDSampler(W + 1, 0).SampleCount() == 2 * W, "spp W+1 -> 2W");
        Check(LDSampler(2 * W, 0).SampleCount() == 2 * W, "spp 2W -> 2W");
        Check(LDSampler(2 * W + 1, 0).SampleCount() == 4 * W, "spp 2W+1 -> 4W");
    }

    // ---- 2. range -------------------------------------------------------
    {
        LDSampler s(16, 42);
        s.Seed(0, PACKET_WIDTH);
        bool inRange = true;
        for (uint32_t i = 0; i < 16; ++i)
            {
                const FloatP v = s.Next1D();
                const Point2fP p = s.Next2D();
                for (size_t l = 0; l < PACKET_WIDTH; ++l)
                    {
                        if (!(v[l] >= 0.f && v[l] < 1.f))
                            inRange = false;
                        if (!(p.x()[l] >= 0.f && p.x()[l] < 1.f))
                            inRange = false;
                        if (!(p.y()[l] >= 0.f && p.y()[l] < 1.f))
                            inRange = false;
                    }
                s.Advance();
            }
        Check(inRange, "Next1D/Next2D values in [0,1)");
    }

    // ---- 3. 1D stratification (lane 0, one sequence) --------------------
    {
        constexpr uint32_t spp = 64;
        LDSampler s(spp, 7);
        s.Seed(0, PACKET_WIDTH);
        std::vector<int> bins(spp, 0);
        for (uint32_t i = 0; i < spp; ++i)
            {
                const FloatP v = s.Next1D();
                const int b = int(float(v[0]) * float(spp));
                if (b >= 0 && b < int(spp))
                    bins[b]++;
                s.Advance();
            }
        bool perfect = true;
        for (uint32_t i = 0; i < spp; ++i)
            if (bins[i] != 1)
                perfect = false;
        Check(perfect, "1D stratification perfect over spp draws");
    }

    // ---- 4. reproducibility + decorrelation -----------------------------
    {
        LDSampler a(16, 123), b(16, 123);
        a.Seed(0, PACKET_WIDTH);
        b.Seed(0, PACKET_WIDTH);
        bool repro = true;
        for (uint32_t i = 0; i < 16; ++i)
            {
                const FloatP va = a.Next1D(), vb = b.Next1D();
                for (size_t l = 0; l < PACKET_WIDTH; ++l)
                    if (float(va[l]) != float(vb[l]))
                        repro = false;
                a.Advance();
                b.Advance();
            }
        Check(repro, "same base seed reproduces stream");

        LDSampler c(16, 123);
        c.Seed(999, PACKET_WIDTH); // different seedOffset
        a.Seed(0, PACKET_WIDTH);
        bool differ = false;
        const FloatP va = a.Next1D(), vc = c.Next1D();
        for (size_t l = 0; l < PACKET_WIDTH; ++l)
            if (float(va[l]) != float(vc[l]))
                differ = true;
        Check(differ, "different seedOffset decorrelates");
    }

    // ---- 5. lanes distinct ----------------------------------------------
    {
        LDSampler s(16, 5);
        s.Seed(0, PACKET_WIDTH);
        const FloatP v = s.Next1D();
        bool lanesDiffer = false;
        for (size_t l = 1; l < PACKET_WIDTH; ++l)
            if (float(v[l]) != float(v[0]))
                lanesDiffer = true;
        Check(lanesDiffer, "lanes (sequences) produce distinct values");
    }

    // ---- 6. random access == sequential, per lane -----------------------
    // The compaction refactor reads via Get1D/Get2D(seed, sidx, dim). For a
    // given scramble base and sample index it must yield exactly what the
    // sequential Next* cursor produces, lane by lane (not just per packet),
    // so compacted renders match non-compacted ones.
    {
        constexpr uint32_t spp = 16;
        constexpr uint32_t nDim = 8; // covers a primary + one bounce's streams
        LDSampler s(spp, 31);
        s.Seed(0, PACKET_WIDTH);

        // Reconstruct each lane's scramble base the way Seed() does:
        // sample_tea_32(seq, laneIdx) with seq = baseSeed + seedOffset.
        const UInt32P seq(uint32_t(31u) + uint32_t(0u));
        const UInt32P scramble = sample_tea_32(seq, enoki::arange<UInt32P>());
        bool match = true;
        for (uint32_t i = 0; i < spp; ++i)
            {
                // Snapshot the sequential draws for this sample index.
                FloatP s1[nDim];
                Point2fP s2[nDim];
                // Interleave to mirror a plausible consumption order, but the
                // pure form is order-independent, so just pull each dim once.
                for (uint32_t d = 0; d < nDim; ++d)
                    {
                        if (d & 1u)
                            s2[d] = s.Next2D();
                        else
                            s1[d] = s.Next1D();
                    }
                s.Advance();

                // Now the pure random-access form for the same (seed, sidx=i).
                const UInt32P sidx(i);
                for (uint32_t d = 0; d < nDim; ++d)
                    {
                        if (d & 1u)
                            {
                                const Point2fP p
                                    = s.Get2D(scramble, sidx, UInt32P(d));
                                for (size_t l = 0; l < PACKET_WIDTH; ++l)
                                    {
                                        if (float(p.x()[l])
                                            != float(s2[d].x()[l]))
                                            match = false;
                                        if (float(p.y()[l])
                                            != float(s2[d].y()[l]))
                                            match = false;
                                    }
                            }
                        else
                            {
                                const FloatP v
                                    = s.Get1D(scramble, sidx, UInt32P(d));
                                for (size_t l = 0; l < PACKET_WIDTH; ++l)
                                    if (float(v[l]) != float(s1[d][l]))
                                        match = false;
                            }
                    }
            }
        Check(match, "Get1D/Get2D equal sequential Next* per lane");
    }

    // ---- 7. lane invariance under broadcast inputs ----------------------
    // Bisect (stripe artifact): identical (seed, sidx, dim) broadcast to
    // every lane must produce identical values on every lane.
    {
        LDSampler s(16, 0);
        bool ok = true;
        for (uint32_t dim : { 0u, 1u, 2u, 4u, 5u, 70u })
            for (uint32_t sidx : { 0u, 3u, 7u })
                {
                    const FloatP u
                        = s.Get1D(UInt32P(12345u), UInt32P(sidx), UInt32P(dim));
                    const Point2fP v
                        = s.Get2D(UInt32P(12345u), UInt32P(sidx), UInt32P(dim));
                    for (size_t l = 1; l < PACKET_WIDTH; ++l)
                        {
                            if (float(u[l]) != float(u[0])
                                || float(v.x()[l]) != float(v.x()[0])
                                || float(v.y()[l]) != float(v.y()[0]))
                                {
                                    ok = false;
                                    std::cerr
                                        << "  divergent: dim=" << dim
                                        << " sidx=" << sidx << " lane=" << l
                                        << " u=" << float(u[l]) << "/"
                                        << float(u[0])
                                        << " vx=" << float(v.x()[l]) << "/"
                                        << float(v.x()[0])
                                        << " vy=" << float(v.y()[l]) << "/"
                                        << float(v.y()[0]) << std::endl;
                                }
                        }
                }
        Check(ok, "Get1D/Get2D lane-invariant for broadcast inputs");
    }

    std::cout << (g_failures == 0 ? "ALL PASSED" : "FAILURES") << " ("
              << g_failures << ")" << std::endl;
    return g_failures == 0 ? 0 : 1;
}
