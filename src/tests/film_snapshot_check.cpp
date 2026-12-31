/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 ***************************************************************************/

// Phase 1 verification for multi-node (NUMA) film combine. Exercises the raw
// snapshot/combine primitives on FlexImageFilm in a single process: summed
// channels add across nodes, iRGB is averaged weighted by each node's pass
// count, and totalCommitted_ sums. No processes or sockets required.

#include "film/fleximage.h"
#include "filters/gaussian.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

bool
Close(float a, float b, float tol = 1e-5f)
{
    return std::fabs(a - b) <= tol * (1.f + std::fabs(a) + std::fabs(b));
}

// Construct an 8x8 FlexImageFilm in place (the type is non-copyable).
#define MAKE_FILM(name)                                                        \
    const float full##name[4] = { 0.f, 1.f, 0.f, 1.f };                        \
    FlexImageFilm name(8, 8, &f, full##name, "out", false)

// Sum of the active group's BufY (a summed channel).
double
SumY(FlexImageFilm &film)
{
    double s = 0.0;
    for (float v : film.BufY())
        s += v;
    return s;
}

// BufY at a pixel of the active group.
float
YAt(FlexImageFilm &film, size_t i)
{
    return film.BufY()[i];
}

// Set the active group's BufY[i] to a value (via the public buffer accessor
// is read-only; instead accumulate deterministically through Splat-free
// writes by using CombineSnapshots itself). We build node snapshots directly.
void
CheckSummedChannelsAdd()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    MAKE_FILM(a);
    MAKE_FILM(b);
    MAKE_FILM(m);

    // Give each node a distinct total committed and BufY via splats is hard to
    // control exactly; instead export empty snapshots, then hand-craft two
    // byte buffers with known contents and combine them.
    const size_t bytes = a.SnapshotBytes();
    Check(bytes > 0, "SnapshotBytes reports a positive size");

    std::vector<std::byte> bufA(bytes), bufB(bytes);
    std::memset(bufA.data(), 0, bytes);
    std::memset(bufB.data(), 0, bytes);

    // Layout: [double total][per group: u64 iPasses, double samples,
    // bX,bY,bZ,bAlpha,bW,lXYZ (each npix*k floats), iRGB (npix*3 floats)].
    const size_t nPix = 8 * 8;
    auto writeTotal = [&](std::vector<std::byte> &buf, double t)
        { std::memcpy(buf.data(), &t, sizeof(double)); };
    writeTotal(bufA, 10.0);
    writeTotal(bufB, 25.0);

    // iPasses sits right after the total (single group).
    const size_t offPass = sizeof(double);
    uint64_t pa = 3, pb = 7;
    std::memcpy(bufA.data() + offPass, &pa, sizeof(uint64_t));
    std::memcpy(bufB.data() + offPass, &pb, sizeof(uint64_t));

    // BufY is the second summed buffer after bX. Offsets within a group:
    // iPasses(8) | samples(8) | bX(nPix*1) | bY(nPix*1) | ...
    const size_t offBY = offPass + sizeof(uint64_t) + sizeof(double)
                         + nPix * sizeof(float);
    auto fillBufY = [&](std::vector<std::byte> &buf, float v)
        {
            for (size_t i = 0; i < nPix; ++i)
                {
                    const float x = v;
                    std::memcpy(buf.data() + offBY + i * sizeof(float), &x,
                                sizeof(float));
                }
        };
    fillBufY(bufA, 2.0f);
    fillBufY(bufB, 5.0f);

    std::vector<const std::byte *> nodes{ bufA.data(), bufB.data() };
    m.CombineSnapshots(nodes);

    Check(Close(float(m.SampleCount() * nPix), 35.0f),
          "combined total committed sums across nodes");
    bool yOk = true;
    for (size_t i = 0; i < nPix; ++i)
        if (!Close(YAt(m, i), 7.0f))
            yOk = false;
    Check(yOk, "summed channel BufY adds across nodes (2+5=7)");
}

void
CheckIndirectWeightedAverage()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    MAKE_FILM(a);
    MAKE_FILM(m);

    const size_t bytes = a.SnapshotBytes();
    std::vector<std::byte> bufA(bytes), bufB(bytes);
    std::memset(bufA.data(), 0, bytes);
    std::memset(bufB.data(), 0, bytes);

    const size_t nPix = 8 * 8;
    const size_t offPass = sizeof(double);
    uint64_t pa = 1, pb = 3; // weights 1/4 and 3/4
    std::memcpy(bufA.data() + offPass, &pa, sizeof(uint64_t));
    std::memcpy(bufB.data() + offPass, &pb, sizeof(uint64_t));

    // iRGB offset: after total, iPasses, and the six summed buffers
    // (bX,bY,bZ,bAlpha,bW each nPix*1; lXYZ nPix*4). Strides mirror BufferSet:
    // kStride=4, kIndStride=3.
    const size_t kStride = 4;
    const size_t kIndStride = 3;
    const size_t offIRGB = offPass + sizeof(uint64_t) + sizeof(double)
                           + (nPix * 5 + nPix * kStride) * sizeof(float);
    auto fillIRGB = [&](std::vector<std::byte> &buf, float v)
        {
            for (size_t i = 0; i < nPix * kIndStride; ++i)
                std::memcpy(buf.data() + offIRGB + i * sizeof(float), &v,
                            sizeof(float));
        };
    fillIRGB(bufA, 4.0f);
    fillIRGB(bufB, 8.0f);

    std::vector<const std::byte *> nodes{ bufA.data(), bufB.data() };
    m.CombineSnapshots(nodes);

    // Weighted average: (1*4 + 3*8) / 4 = 7. Read it back through the
    // composite by checking the indirect contribution is present; here we
    // verify via a second combine that iRGB is not simply summed (would be
    // 12) but averaged (7).
    // We can't read iRGB directly, so re-export the master and inspect.
    std::vector<std::byte> out(m.SnapshotBytes());
    m.ExportSnapshot(out.data());
    float got = 0.f;
    std::memcpy(&got, out.data() + offIRGB, sizeof(float));
    Check(Close(got, 7.0f),
          "iRGB combined as pass-weighted average (1/4*4 + 3/4*8 = 7)");
}

void
CheckExportRoundTrip()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    MAKE_FILM(a);
    a.EnableZBuffer();
    // One splat so BufY is nonzero at the generating pixel.
    SpectrumWavelengthsP sw;
    sw.FromWavelength(FloatP(550.f));
    a.Splat(FloatP(4.5f), FloatP(4.5f), SWCSpectrumP(1.f), sw, FloatP(1.f),
            FloatP(1.f), FloatP(2.5f));

    std::vector<std::byte> buf(a.SnapshotBytes());
    a.ExportSnapshot(buf.data());

    MAKE_FILM(m);
    m.EnableZBuffer();
    std::vector<const std::byte *> nodes{ buf.data() };
    m.CombineSnapshots(nodes);

    // Single-node combine must reproduce the source's BufY exactly.
    bool ok = true;
    for (size_t i = 0; i < size_t(8) * 8; ++i)
        if (!Close(YAt(m, i), YAt(a, i)))
            ok = false;
    Check(ok, "single-node export/combine round-trips BufY");
    Check(Close(float(SumY(m)), float(SumY(a))),
          "single-node combine preserves total BufY");

    // The film-level Z accumulators ride along in the snapshot too.
    if (const float *za = a.GetZBuffer(); za)
        {
            const float *zm = m.GetZBuffer();
            bool zok = zm != nullptr;
            for (size_t i = 0; zok && i < size_t(8) * 8; ++i)
                if (!Close(zm[i], za[i]))
                    zok = false;
            Check(zok, "single-node export/combine round-trips the Z buffer");
        }
    else
        {
            Check(false, "Z buffer available after EnableZBuffer");
        }

    // A master without a Z-buffer must still consume the payload cleanly.
    MAKE_FILM(m2);
    m2.CombineSnapshots(nodes);
    Check(Close(float(SumY(m2)), float(SumY(a))),
          "combine into a master without a Z buffer stays aligned");
}

} // namespace

int
main()
{
    std::cout << "lux2filmsnapshotcheck:" << std::endl;
    CheckSummedChannelsAdd();
    CheckIndirectWeightedAverage();
    CheckExportRoundTrip();

    if (g_failures == 0)
        {
            std::cout << "lux2filmsnapshotcheck: all checks passed"
                      << std::endl;
            return EXIT_SUCCESS;
        }
    std::cerr << "lux2filmsnapshotcheck: " << g_failures << " failure(s)"
              << std::endl;
    return EXIT_FAILURE;
}
