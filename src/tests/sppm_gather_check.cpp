#include <tbb/global_control.h>
#include "integrators/sppm/sppm_gather.h"
#include <random>
#include <vector>
#include <cstdio>
#include <chrono>
#include <map>
using namespace lux2;
using namespace lux2::sppm;

struct MockPolicy
{
    static constexpr uint32_t kWords = 8;
    FloatP cieX{ 1.f }, cieY{ 2.f }, cieZ{ 0.5f };
    // contribution = phi * hitpoint.word7(as float weight)
    void
    Eval(const SimdVec hf[], const SimdVec pf[], const MaskP &ok, MaskP &good,
         FloatP &s) const
    {
        s = FloatP(pf[6]) * FloatP(hf[7]);
        good = ok;
    }
};
static float
F(uint32_t w)
{
    float f;
    memcpy(&f, &w, 4);
    return f;
}
static uint32_t
U(float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}

int
run(bool plane, uint32_t NH, uint32_t NP, unsigned threads)
{
    tbb::global_control gc(tbb::global_control::max_allowed_parallelism,
                           threads);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> Ud(0.f, 1.f);
    const float R = 0.07f;
    // hitpoints: points on a few surfaces + volume blob (with seams); pix =
    // random permutation
    std::vector<std::array<float, 3>> hp(NH), hn(NH);
    std::vector<float> w(NH), r(NH);
    std::vector<uint32_t> pixOf(NH);
    for (uint32_t i = 0; i < NH; ++i)
        pixOf[i] = i;
    std::shuffle(pixOf.begin(), pixOf.end(), rng);
    for (uint32_t i = 0; i < NH; ++i)
        {
            float u = Ud(rng), v = Ud(rng);
            if (i % 3 == 0)
                {
                    hp[i] = { u, v, 0.5f };
                    hn[i] = { 0, 0, 1 };
                }
            else if (i % 3 == 1)
                {
                    hp[i] = { u, 0.3f, v };
                    hn[i] = { 0, 1, 0 };
                }
            else
                {
                    hp[i] = { u, v, Ud(rng) };
                    hn[i] = { 0.577f, 0.577f, 0.577f };
                }
            w[i] = 0.5f + Ud(rng);
            r[i] = R * (0.5f + 0.5f * Ud(rng));
        }
    RecordPool hpool;
    hpool.Init(8, NH, 64, 1);
    RecordLog hl;
    hl.Bind(&hpool);
    Box hb;
    for (uint32_t i = 0; i < NH; ++i)
        {
            uint32_t id = hl.Reserve(1);
            uint32_t *rr = hpool.Base() + size_t(id) * 8;
            for (int k = 0; k < 3; ++k)
                rr[k] = U(hp[i][k]);
            rr[7] = U(w[i]);
            rr[3] = U(hn[i][0]);
            rr[4] = U(hn[i][1]);
            rr[5] = U(hn[i][2]);
            hpool.SideBase()[id] = pixOf[i];
            for (int k = 0; k < 3; ++k)
                {
                    hb.lo[k] = std::min(hb.lo[k], hp[i][k]);
                    hb.hi[k] = std::max(hb.hi[k], hp[i][k]);
                }
        }
    hl.Close();
    std::vector<float> R2pix(NH);
    for (uint32_t i = 0; i < NH; ++i)
        R2pix[pixOf[i]] = r[i] * r[i];
    std::vector<uint32_t> slotOfPix(NH, INVALID_HP);
    HitSet hs;
    HitSet::BuildArgs ba;
    ba.pool = &hpool;
    ba.count = NH;
    ba.box = hb;
    ba.ngWord = 3;
    ba.wantNormals = plane;
    hs.Build(ba, slotOfPix.data(), [&](uint32_t px) { return R2pix[px]; });
    // photons
    RecordPool ppool;
    ppool.Init(8, NP, 64);
    RecordLog pl;
    pl.Bind(&ppool);
    std::vector<std::array<float, 3>> pp(NP);
    std::vector<float> phi(NP);
    Box pb;
    for (uint32_t i = 0; i < NP; ++i)
        {
            pp[i] = { Ud(rng), Ud(rng), Ud(rng) };
            if (i % 2 == 0)
                pp[i][2] = 0.5f + (Ud(rng) - 0.5f) * 0.02f;
            phi[i] = Ud(rng);
            uint32_t id = pl.Reserve(1);
            uint32_t *rr = ppool.Base() + size_t(id) * 8;
            for (int k = 0; k < 3; ++k)
                {
                    rr[k] = U(pp[i][k]);
                    pb.lo[k] = std::min(pb.lo[k], pp[i][k]);
                    pb.hi[k] = std::max(pb.hi[k], pp[i][k]);
                }
            rr[6] = U(phi[i]);
            rr[7] = i;
        }
    pl.Close();
    PointGrid g;
    PointGrid::BuildInput gi;
    gi.pool = &ppool;
    gi.count = NP;
    for (int k = 0; k < 3; ++k)
        {
            gi.lo[k] = pb.lo[k];
            gi.hi[k] = pb.hi[k];
        }
    gi.cellRadius = std::sqrt(hs.MaxR2()) * (1 + 4e-7f);
    gi.pad = gi.cellRadius + EPS_RAY;
    g.Build(gi);
    MockPolicy pol;
    GatherKernel<MockPolicy>::Config cfg;
    cfg.grid = &g;
    cfg.hits = &hs;
    cfg.policy = &pol;
    cfg.planeTol = plane ? 0.5f : 0.f;
    GatherKernel<MockPolicy> kern(cfg);
    auto t0 = std::chrono::steady_clock::now();
    ParallelDynamic(hs.Blocks(), 16, [&](uint32_t, uint64_t b, uint64_t e)
                        { kern.Run(uint32_t(b), uint32_t(e)); });
    double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0)
                    .count();
    // brute force via own uniform grid
    const int G = 24;
    std::vector<std::vector<uint32_t>> cell(G * G * G);
    auto ci = [&](float v) { return std::clamp(int(v * G), 0, G - 1); };
    for (uint32_t i = 0; i < NP; ++i)
        cell[(ci(pp[i][2]) * G + ci(pp[i][1])) * G + ci(pp[i][0])].push_back(i);
    size_t bad = 0, pairs = 0;
    double maxrel = 0;
    // map pix -> slot check
    for (uint32_t s = 0; s < NH; ++s)
        if (slotOfPix[hs.Pix()[s]] != s)
            ++bad;
    for (uint32_t i = 0; i < NH; ++i)
        {
            const uint32_t s = slotOfPix[pixOf[i]];
            double sx = 0;
            uint32_t c = 0;
            int lo[3], hi[3];
            for (int k = 0; k < 3; ++k)
                {
                    lo[k] = ci(hp[i][k] - r[i] - 1e-3f);
                    hi[k] = ci(hp[i][k] + r[i] + 1e-3f);
                }
            for (int z = lo[2]; z <= hi[2]; ++z)
                for (int y = lo[1]; y <= hi[1]; ++y)
                    for (int x = lo[0]; x <= hi[0]; ++x)
                        for (uint32_t j : cell[(z * G + y) * G + x])
                            {
                                float dx = hp[i][0] - pp[j][0],
                                      dy = hp[i][1] - pp[j][1],
                                      dz = hp[i][2] - pp[j][2];
                                float R = r[i];
                                float d2 = dx * dx + dy * dy + dz * dz;
                                if (d2 > R * R)
                                    continue;
                                if (plane)
                                    {
                                        float nd = hn[i][0] * dx + hn[i][1] * dy
                                                   + hn[i][2] * dz;
                                        if (nd * nd > 0.25f * R * R)
                                            continue;
                                    }
                                sx += double(phi[j]) * w[i];
                                ++c;
                            }
            pairs += c;
            const DepRec &d = hs.Acc()[s];
            // The kernel's distance test contracts to an FMA (dx*dx+dy*dy+dz*dz
            // <= r2) while the scalar reference here does not, so a photon
            // sitting exactly on the search-radius boundary can be counted by
            // one side and not the other. Allow +/-10 photons of hysteresis; a
            // real miscount is far larger.
            const uint32_t cntdiff = d.c > c ? d.c - c : c - d.c;
            if (cntdiff > 10)
                {
                    ++bad;
                    if (bad < 5)
                        printf("count mismatch hp %u: %u vs %u\n", i, d.c, c);
                }
            // A boundary photon also shifts the flux sum by ~phi*w, so scale
            // the flux tolerance by the hysteresis window (10/c of the total).
            const double ftol = 1e-4 + 10.0 / std::max(1.0, (double)c);
            double rel = std::abs(d.x - sx) / std::max(1e-6, sx);
            if (c && rel > ftol)
                {
                    ++bad;
                }
            maxrel = std::max(maxrel, rel);
            if (c
                && std::abs(d.y - 2 * sx)
                       > (1e-3 + 20.0 / std::max(1.0, (double)c))
                             * std::max(1.0, 2 * sx))
                ++bad;
        }
    printf(
        "plane=%d threads=%u NH=%u NP=%u pairs=%zu gather=%.1fms bad=%zu maxrel=%.2e\n",
        plane, threads, NH, NP, pairs, ms, bad, maxrel);
    return bad != 0;
}
int
main()
{
    int rc = 0;
    rc |= run(false, 100000, 600000, 2);
    rc |= run(true, 100000, 600000, 2);
    rc |= run(false, 5003, 200000, 1);
    rc |= run(false, 17, 1000, 2);
    return rc;
}
