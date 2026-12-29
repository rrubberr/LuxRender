#include <tbb/global_control.h>
#include "integrators/sppm/sppm_jobs.h"
#include <vector>
#include <cstdio>
#include <atomic>
using namespace lux2;
using namespace lux2::sppm;
struct FakePS
{ // column-major within tile, to prove ps order is honoured
    uint32_t
    TotalPixels(const Tile &t) const
    {
        return (t.x1 - t.x0) * (t.y1 - t.y0);
    }
    void
    GetPixel(uint32_t p, const Tile &t, int *x, int *y) const
    {
        int th = t.y1 - t.y0;
        *x = t.x0 + p / th;
        *y = t.y0 + p % th;
    }
};
int
main()
{
    int bad = 0;
    for (int usePs = 0; usePs < 2; ++usePs)
        for (unsigned thr : { 1u, 7u, 64u })
            {
                tbb::global_control gc(
                    tbb::global_control::max_allowed_parallelism, thr);
                TileGrid g;
                g.xStart = 5;
                g.yStart = 3;
                g.w = 203;
                g.h = 77;
                g.tile = 32;
                std::vector<std::atomic<int>> seen(g.w * g.h);
                for (auto &s : seen)
                    s = 0;
                ClaimCounter ctr;
                FakePS ps;
                RunWorkers(
                    [&](uint32_t)
                        {
                            TileJobCursorT<FakePS> c(g, ctr,
                                                     usePs ? &ps : nullptr);
                            Job j;
                            while (c.Next(j))
                                {
                                    int x = j.px - g.xStart,
                                        y = j.py - g.yStart;
                                    if (x < 0 || y < 0 || x >= g.w || y >= g.h)
                                        {
                                            ++bad;
                                            continue;
                                        }
                                    seen[y * g.w + x]++;
                                }
                        });
                for (auto &s : seen)
                    if (s != 1)
                        ++bad;
                // photons
                const uint32_t N = 1000003;
                std::vector<std::atomic<int>> ph(N);
                for (auto &s : ph)
                    s = 0;
                ClaimCounter pc;
                RunWorkers(
                    [&](uint32_t)
                        {
                            BlockCursor b(0, N, 256, pc);
                            uint32_t i;
                            while (b.Next(&i))
                                ph[i]++;
                        });
                for (auto &s : ph)
                    if (s != 1)
                        ++bad;
                // offset range
                ClaimCounter pc2;
                std::vector<std::atomic<int>> ph2(N);
                for (auto &s : ph2)
                    s = 0;
                RunWorkers(
                    [&](uint32_t)
                        {
                            BlockCursor b(1000, 1000 + 500000, 256, pc2);
                            uint32_t i;
                            while (b.Next(&i))
                                {
                                    if (i < 1000 || i >= 501000)
                                        {
                                            ++bad;
                                            continue;
                                        }
                                    ph2[i - 1000]++;
                                }
                        });
                for (uint32_t i = 0; i < 500000; ++i)
                    if (ph2[i] != 1)
                        ++bad;
            }
    printf("bad=%d\n", bad);
    return bad != 0;
}
