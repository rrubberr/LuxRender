#include <tbb/global_control.h>
#include "core/spatial/point_grid.h"
#include <random>
#include <cstdio>
#include <chrono>
using namespace lux2;
int
main(int argc, char **argv)
{
    const uint32_t N = argc > 1 ? atoi(argv[1]) : 3000000;
    RecordPool pool;
    pool.Init(8, N, 64);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> U(0.f, 10.f);
    // simulate 8 writers appending
    std::vector<RecordLog> logs(8);
    for (auto &l : logs)
        l.Bind(&pool);
    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
    std::vector<float> P(size_t(N) * 3);
    for (uint32_t i = 0; i < N; ++i)
        {
            auto &lg = logs[rng() % 8];
            uint32_t id = lg.Reserve(1);
            uint32_t *r = pool.Base() + size_t(id) * 8;
            for (int k = 0; k < 3; ++k)
                {
                    float v = U(rng);
                    P[size_t(i) * 3 + k] = v;
                    std::memcpy(r + k, &v, 4);
                    lo[k] = std::min(lo[k], v);
                    hi[k] = std::max(hi[k], v);
                }
            r[7] = i;
        }
    for (auto &l : logs)
        l.Close();
    tbb::global_control gc(tbb::global_control::max_allowed_parallelism, 2);
    PointGrid g;
    PointGrid::BuildInput in;
    in.pool = &pool;
    in.count = N;
    for (int k = 0; k < 3; ++k)
        {
            in.lo[k] = lo[k];
            in.hi[k] = hi[k];
        }
    in.cellRadius = 0.2f;
    in.pad = 0.2f + EPS_RAY;
    for (int rep = 0; rep < 2; ++rep)
        {
            auto t0 = std::chrono::steady_clock::now();
            g.Build(in);
            auto t1 = std::chrono::steady_clock::now();
            printf("build %.1f ms\n",
                   std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
    // verify: every record sits in the bucket of its own cell; cellStart
    // monotone; payload is a permutation
    size_t bad = 0;
    std::vector<char> seen(N, 0);
    const uint32_t *cs = g.CellStart();
    const uint32_t *pl = g.Payload();
    for (uint32_t s = 0; s <= g.SlotMask(); ++s)
        if (cs[s] > cs[s + 1])
            ++bad;
    if (cs[g.SlotMask() + 1] != N)
        ++bad;
    for (uint32_t s = 0; s <= g.SlotMask(); ++s)
        for (uint32_t i = cs[s]; i < cs[s + 1]; ++i)
            {
                const uint32_t *r = pl + size_t(i) * 8;
                float p[3];
                std::memcpy(p, r, 12);
                uint32_t id = r[7];
                if (seen[id])
                    ++bad;
                seen[id] = 1;
                if (std::memcmp(p, &P[size_t(id) * 3], 12))
                    ++bad;
                if (g.SlotOfCell(g.CellOf(p[0], 0), g.CellOf(p[1], 1),
                                 g.CellOf(p[2], 2))
                    != s)
                    ++bad;
            }
    for (uint32_t i = 0; i < N; ++i)
        if (!seen[i])
            ++bad;
    printf("bad=%zu\n", bad);
    return bad != 0;
}
