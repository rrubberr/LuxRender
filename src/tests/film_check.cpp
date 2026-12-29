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

// FlexImageFilm accumulation core.
// Checks registration, crop-window math, filter-weight conservation,
// normalized readback, Merge, validity rejection, and premultiplied alpha.

#include "film/fleximage.h"
#include "film/cameraresponse.h"
#include "core/color/color.h"
#include "core/color/colorsystem.h"
#include "core/dynload.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/tonemap.h"
#include "filters/box.h"
#include "filters/gaussian.h"

#include <enoki/array.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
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
Close(float a, float b, float tol = 1e-4f)
{
    return std::fabs(a - b) <= tol * (1.f + std::fabs(a) + std::fabs(b));
}

float
RandUnit()
{
    return float(std::rand()) / float(RAND_MAX);
}

// Broadcast a scalar splat of a monochromatic spectrum value at wl.
void
SplatOne(Film &film, float px, float py, float wl, float L, float alpha,
         float weight, float z = 0.f)
{
    SpectrumWavelengthsP sw;
    sw.FromWavelength(FloatP(wl));
    film.Splat(FloatP(px), FloatP(py), SWCSpectrumP(L), sw, FloatP(alpha),
               FloatP(weight), FloatP(z));
}

XYZColorP
ExpectedXYZ(float wl, float L)
{
    SpectrumWavelengthsP sw;
    sw.FromWavelength(FloatP(wl));
    return SWCToXYZ(SWCSpectrumP(L), sw);
}

float
Lane0(const FloatP &p)
{
    float buf[PACKET_WIDTH];
    enoki::store_unaligned(buf, p);
    return buf[0];
}

void
CheckRegistration()
{
    auto &reg = DynamicLoader::registeredFilms();
    Check(reg.count("fleximage") == 1, "fleximage registered");
    Check(reg.count("multiimage") == 1, "multiimage alias registered");
}

void
CheckCropWindow()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm a(800, 600, &f, full, "out", false);
    Check(a.XStart() == 0 && a.XCount() == 800 && a.YStart() == 0
              && a.YCount() == 600,
          "full crop");

    const float half[4] = { 0.25f, 0.75f, 0.5f, 1.f };
    FlexImageFilm b(800, 600, &f, half, "out", false);
    Check(b.XStart() == 200 && b.XCount() == 400, "crop x window");
    Check(b.YStart() == 300 && b.YCount() == 300, "crop y window");
}

// Interior splats with weight 1: total accumulated weight equals splat count
// (each footprint is normalized to unit total).
void
CheckWeightConservation()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);

    const float wl = 550.f;

    const int n = 100;
    for (int i = 0; i < n; ++i)
        {
            // Keep splat centers well inside so footprints are fully contained.
            const float px = 8.f + RandUnit() * 47.f;
            const float py = 8.f + RandUnit() * 47.f;
            SplatOne(film, px, py, wl, 1.f, 1.f, 1.f);
        }

    double total = 0.0;
    for (float w : film.BufWeight())
        total += w;

    // Each Splat call contributes one footprint per packet lane, each
    // normalized to unit total.
    const double expected = double(n) * double(PACKET_WIDTH);
    Check(std::fabs(total - expected) < 1e-3 * expected,
          "filter weight conservation (unit-normalized footprints)");
}

// A splat at a pixel center reads back (after normalization) as the expected
// XYZ scaled by the footprint center weight ratio.
void
CheckSplatReadback()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);

    const float wl = 500.f;
    const float L = 0.8f;
    SplatOne(film, 32.5f, 32.5f, wl, L, 1.f, 1.f);

    const XYZColorP exp = ExpectedXYZ(wl, L);
    float xyz[3];
    float alpha;
    film.GetPixelNormalized(32, 32, xyz, &alpha);

    // Single splat: normalized L is the splat XYZ regardless of footprint.
    const bool ok = Close(xyz[0], Lane0(exp[0])) && Close(xyz[1], Lane0(exp[1]))
                    && Close(xyz[2], Lane0(exp[2])) && Close(alpha, 1.f);
    if (!ok)
        {
            std::cerr << "  [dbg got=(" << xyz[0] << "," << xyz[1] << ","
                      << xyz[2] << ") exp=(" << Lane0(exp[0]) << ","
                      << Lane0(exp[1]) << "," << Lane0(exp[2]) << ")]\n";
        }
    Check(ok, "splat readback matches SWCToXYZ");

    // Single-tap accumulation: a splat touches only its generating pixel.
    // Reconstruction filtering happens at output time, so the raw buffer has
    // no neighbor spread and unsampled pixels are exactly zero.
    float nxyz[3], nalpha;
    film.GetPixelNormalized(33, 32, nxyz, &nalpha);
    Check(nxyz[0] == 0.f && nalpha == 0.f, "single-tap: neighbor untouched");
    film.GetPixelNormalized(60, 60, nxyz, &nalpha);
    Check(nxyz[0] == 0.f && nalpha == 0.f, "far pixel unsampled");
}

// Z-buffer: unweighted average of positive finite depths, 0 untouched.
void
CheckZBuffer()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);

    Check(film.GetZBuffer() == nullptr, "no depth buffer before EnableZBuffer");
    SplatOne(film, 32.5f, 32.5f, 500.f, 1.f, 1.f, 1.f, 4.f);

    film.EnableZBuffer();
    float *z = film.GetZBuffer();
    Check(z != nullptr, "depth buffer after EnableZBuffer");
    const size_t nPix = 64 * 64;
    Check(z[32 * 64 + 32] == 0.f, "pre-enable splat not recorded");

    SplatOne(film, 32.5f, 32.5f, 500.f, 1.f, 1.f, 1.f, 2.f);
    SplatOne(film, 32.5f, 32.5f, 500.f, 1.f, 1.f, 1.f, 4.f);
    // Background (INF) and zero-depth splats must not count.
    SplatOne(film, 32.5f, 32.5f, 500.f, 1.f, 0.f, 1.f,
             std::numeric_limits<float>::infinity());
    z = film.GetZBuffer();
    Check(Close(z[32 * 64 + 32], 3.f), "depth averages (2+4)/2 = 3");
    Check(z[10 * 64 + 10] == 0.f, "untouched pixel depth is 0");

    // Merge sums the accumulators: averaging across films.
    FlexImageFilm b(64, 64, &f, full, "out", false);
    b.EnableZBuffer();
    SplatOne(b, 32.5f, 32.5f, 500.f, 1.f, 1.f, 1.f, 9.f);
    film.Merge(&b);
    z = film.GetZBuffer();
    Check(Close(z[32 * 64 + 32], 5.f), "merged depth averages (2+4+9)/3 = 5");

    // Clear resets depth.
    film.Clear();
    z = film.GetZBuffer();
    bool allZero = true;
    for (size_t i = 0; i < nPix; ++i)
        if (z[i] != 0.f)
            allZero = false;
    Check(allZero, "Clear resets depth");
}

// Merging two films equals a film that received all splats directly.
void
CheckMerge()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm a(64, 64, &f, full, "out", false);
    FlexImageFilm b(64, 64, &f, full, "out", false);
    FlexImageFilm ref(64, 64, &f, full, "out", false);

    const float wl = 600.f;

    SplatOne(a, 20.5f, 20.5f, wl, 1.f, 1.f, 1.f);
    SplatOne(ref, 20.5f, 20.5f, wl, 1.f, 1.f, 1.f);
    a.AddSampleCount(7.0);
    ref.AddSampleCount(7.0);

    SplatOne(b, 30.5f, 25.5f, wl, 0.5f, 1.f, 2.f);
    SplatOne(ref, 30.5f, 25.5f, wl, 0.5f, 1.f, 2.f);
    b.AddSampleCount(5.0);
    ref.AddSampleCount(5.0);

    a.Merge(&b);

    bool ok = Close(float(a.SampleCount()), float(ref.SampleCount()));
    const size_t n = a.BufX().size();
    for (size_t i = 0; i < n && ok; ++i)
        ok = Close(a.BufX()[i], ref.BufX()[i])
             && Close(a.BufY()[i], ref.BufY()[i])
             && Close(a.BufZ()[i], ref.BufZ()[i])
             && Close(a.BufAlpha()[i], ref.BufAlpha()[i])
             && Close(a.BufWeight()[i], ref.BufWeight()[i]);
    Check(ok, "Merge equals direct accumulation");
}

// Invalid lanes (NaN, negative, infinite) are discarded like legacy.
void
CheckValidity()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);

    const float wl = 550.f;

    // Negative weight: discarded.
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, -1.f);
    // NaN alpha: discarded.
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, std::nanf(""), 1.f);

    double total = 0.0;
    for (float w : film.BufWeight())
        total += w;
    Check(total == 0.0, "invalid samples rejected");

    // Valid splat lands.
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, 1.f);
    total = 0.0;
    for (float w : film.BufWeight())
        total += w;
    Check(total > 0.0, "valid sample accepted");
}

// Premultiplied alpha scales the stored XYZ by alpha.
void
CheckPremultiply()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm pm(64, 64, &f, full, "out", true);
    FlexImageFilm np(64, 64, &f, full, "out", false);

    const float wl = 480.f;
    SplatOne(pm, 32.5f, 32.5f, wl, 0.9f, 0.5f, 1.f);
    SplatOne(np, 32.5f, 32.5f, wl, 0.9f, 0.5f, 1.f);

    float pxyz[3], nxyz[3], pa, na;
    pm.GetPixelNormalized(32, 32, pxyz, &pa);
    np.GetPixelNormalized(32, 32, nxyz, &na);

    Check(Close(pxyz[0], 0.5f * nxyz[0]) && Close(pxyz[1], 0.5f * nxyz[1])
              && Close(pxyz[2], 0.5f * nxyz[2]),
          "premultiply scales XYZ by alpha");
    Check(Close(pa, na), "alpha buffer unaffected by premultiply");
}

// Live parameter get/set round-trips; unknown ids ignored.
void
CheckParameters()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);

    Check(film.GetParameterValue(LUX_FILM_TM_TONEMAPKERNEL, 0)
              == FlexImageFilm::TMK_AUTOLINEAR,
          "default kernel autolinear");
    film.SetParameterValue(LUX_FILM_TM_LINEAR_EXPOSURE, 4.0, 0);
    Check(Close(float(film.GetParameterValue(LUX_FILM_TM_LINEAR_EXPOSURE, 0)),
                4.f),
          "exposure set/get");
    Check(Close(float(film.GetDefaultParameterValue(LUX_FILM_TM_LINEAR_EXPOSURE,
                                                    0)),
                1.f),
          "default exposure unchanged");

    film.SetParameterValue(LUX_FILM_TORGB_X_RED, 0.7, 0);
    Check(Close(float(film.GetParameterValue(LUX_FILM_TORGB_X_RED, 0)), 0.7f),
          "colorspace red x set/get");
}

// Compare all accumulation buffers of two films.
bool
BuffersEqual(const FlexImageFilm &a, const FlexImageFilm &b, float tol = 1e-4f)
{
    const size_t n = a.BufX().size();
    if (n != b.BufX().size())
        return false;
    for (size_t i = 0; i < n; ++i)
        {
            if (!Close(a.BufX()[i], b.BufX()[i], tol)
                || !Close(a.BufY()[i], b.BufY()[i], tol)
                || !Close(a.BufZ()[i], b.BufZ()[i], tol)
                || !Close(a.BufAlpha()[i], b.BufAlpha()[i], tol)
                || !Close(a.BufWeight()[i], b.BufWeight()[i], tol))
                return false;
        }
    return true;
}

// Clear() zeroes the buffers and sample count so a block can be reused.
void
CheckClear()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);

    SplatOne(film, 32.5f, 32.5f, 550.f, 1.f, 1.f, 1.f);
    film.AddSampleCount(9.0);

    double before = 0.0;
    for (float w : film.BufWeight())
        before += w;
    Check(before > 0.0, "film has samples before clear");

    film.Clear();

    double after = 0.0;
    for (float w : film.BufWeight())
        after += w;
    Check(after == 0.0, "Clear zeroes weight buffer");
    Check(film.SampleCount() == 0.0, "Clear zeroes sample count");
}

// Concurrent merges from workers are serialized.
void
CheckConcurrentMerge()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };

    const int nWorkers = 8;
    const int splatsPerWorker = 40;
    const float wl = 590.f;

    // Build workers with deterministic splat sets.
    std::vector<std::unique_ptr<Film>> blocks;
    blocks.reserve(nWorkers);
    for (int w = 0; w < nWorkers; ++w)
        {
            auto b = std::make_unique<FlexImageFilm>(64, 64, &f, full, "out",
                                                     false);
            for (int i = 0; i < splatsPerWorker; ++i)
                {
                    const float px = 8.f + float((w * 7 + i * 3) % 47);
                    const float py = 8.f + float((w * 5 + i * 11) % 47);
                    SplatOne(*b, px + 0.5f, py + 0.5f, wl, 1.f, 1.f, 1.f);
                }
            b->AddSampleCount(double(splatsPerWorker));
            blocks.push_back(std::move(b));
        }

    // Merge all blocks into one master sequentially.
    FlexImageFilm serialRef(64, 64, &f, full, "out", false);
    for (auto &b : blocks)
        serialRef.Merge(b.get());

    // Merge from nWorkers threads.
    FlexImageFilm master(64, 64, &f, full, "out", false);
    std::vector<std::thread> threads;
    threads.reserve(nWorkers);
    for (int w = 0; w < nWorkers; ++w)
        {
            threads.emplace_back([&master, &blocks, w]()
                                     { master.Merge(blocks[w].get()); });
        }
    for (auto &t : threads)
        t.join();

    Check(BuffersEqual(master, serialRef),
          "concurrent merges equal serial merge");
    Check(Close(float(master.SampleCount()), float(serialRef.SampleCount())),
          "concurrent merges carry total sample count");
}

// Replicate the display pipeline from the film's raw accumulation buffers:
// normalize, apply the named tonemap kernel, convert to RGB via the film's
// colorspace, clamp, and gamma-encode. Returns the linear RGB and the 8-bit
// byte for one crop pixel; `meanY` is the autolinear scene average.
struct RefPixel
{
    float lin[3];
    unsigned char byte[3];
};

RefPixel
ExpectedPixel(const FlexImageFilm &film, int x, int y, const char *kernel)
{
    const int ix = x - film.XStart();
    const int iy = y - film.YStart();
    const size_t idx = size_t(iy) * film.XCount() + size_t(ix);
    const float w = film.BufWeight()[idx];

    RefPixel out{};
    if (w == 0.f)
        return out; // untouched pixel stays black

    XYZColor xyz(film.BufX()[idx] / w, film.BufY()[idx] / w,
                 film.BufZ()[idx] / w);

    const float gamma = film.LinearGamma();
    if (std::strcmp(kernel, "linear") == 0)
        {
            const float factor = film.LinearExposure()
                                 / (film.LinearFStop() * film.LinearFStop())
                                 * film.LinearSensitivity() * 0.65f / 10.f
                                 * std::pow(118.f / 255.f, gamma);
            xyz *= factor;
        }
    else
        { // autolinear (EVOp)
            double sum = 0.0;
            int n = 0;
            for (size_t i = 0; i < film.BufWeight().size(); ++i)
                {
                    const float ww = film.BufWeight()[i];
                    if (ww == 0.f)
                        continue;
                    const float Y = film.BufY()[i] / ww;
                    if (Y <= 0.f)
                        continue;
                    sum += Y;
                    ++n;
                }
            const float meanY = n > 0 ? float(sum / n) : 0.f;
            if (meanY > 0.f)
                xyz *= (1.25f / meanY) * std::pow(118.f / 255.f, gamma);
        }

    const ColorSystem cs(film.ColorspaceRed()[0], film.ColorspaceRed()[1],
                         film.ColorspaceGreen()[0], film.ColorspaceGreen()[1],
                         film.ColorspaceBlue()[0], film.ColorspaceBlue()[1],
                         film.ColorspaceWhite()[0], film.ColorspaceWhite()[1],
                         1.f);
    const RGBColor limited = cs.Limit(cs.ToRGBConstrained(xyz), 0);
    for (int c = 0; c < 3; ++c)
        out.lin[c] = limited[c];

    const RGBColor g = limited.Pow(1.f / film.Gamma());
    for (int c = 0; c < 3; ++c)
        out.byte[c] = static_cast<unsigned char>(
            enoki::clamp(255.f * g[c], 0.f, 255.f));
    return out;
}

void
CheckFrameBufferBasics()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(32, 32, &f, full, "out", false);

    // Lazily allocated buffers start all-zero.
    unsigned char *fb = film.GetFrameBuffer();
    float *ffb = film.GetFloatFrameBuffer();
    float *ab = film.GetAlphaBuffer();
    Check(fb != nullptr && ffb != nullptr && ab != nullptr,
          "framebuffer pointers non-null after lazy allocation");

    const size_t n = 32 * 32;
    bool zero = true;
    for (size_t i = 0; i < n * 3; ++i)
        if (fb[i] != 0 || ffb[i] != 0.f)
            zero = false;
    for (size_t i = 0; i < n; ++i)
        if (ab[i] != 0.f)
            zero = false;
    Check(zero, "framebuffer all-zero before any splat");
}

void
CheckFrameBufferLinear()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(32, 32, &f, full, "out", false);

    // Deterministic linear exposure: sensitivity=10, exposure=1, fstop=1.
    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_LINEAR), 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_SENSITIVITY, 10.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_EXPOSURE, 1.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_FSTOP, 1.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_GAMMA, 2.2, 0);

    // A uniform interior splat field so the center pixel is well-defined.
    // L is scaled so the tonemapped result lands mid-gray: saturation would
    // make the linear and gamma'd buffers indistinguishable at 1.0.
    const float wl = 550.f;
    for (int py = 6; py < 26; ++py)
        for (int px = 6; px < 26; ++px)
            SplatOne(film, float(px) + 0.5f, float(py) + 0.5f, wl, 2e-5f, 1.f,
                     1.f);

    film.UpdateFrameBuffer();
    unsigned char *fb = film.GetFrameBuffer();
    float *ffb = film.GetFloatFrameBuffer();

    const RefPixel ref = ExpectedPixel(film, 16, 16, "linear");
    const size_t off = size_t(16) * 32 + size_t(16);
    bool linOk = std::fabs(ffb[3 * off] - ref.lin[0]) < 1e-4f
                 && std::fabs(ffb[3 * off + 1] - ref.lin[1]) < 1e-4f
                 && std::fabs(ffb[3 * off + 2] - ref.lin[2]) < 1e-4f;
    Check(linOk,
          "float framebuffer matches linear reference (full-res offset)");

    bool byteOk = std::abs(int(fb[3 * off]) - int(ref.byte[0])) <= 1
                  && std::abs(int(fb[3 * off + 1]) - int(ref.byte[1])) <= 1
                  && std::abs(int(fb[3 * off + 2]) - int(ref.byte[2])) <= 1;
    Check(byteOk, "8-bit framebuffer matches gamma-encoded reference");

    // The float buffer is linear (pre-gamma); the byte buffer is gamma'd.
    // A monochromatic splat is saturated, so scan all three channels for one
    // strictly in range: there linear v and gamma'd v^(1/2.2) must differ,
    // proving gamma is applied exactly once and only to the 8-bit path.
    bool anyInRange = false, gammaDiffers = false;
    for (int c = 0; c < 3; ++c)
        {
            const float lin = ffb[3 * off + c];
            if (lin > 0.05f && lin < 0.95f)
                {
                    anyInRange = true;
                    if (std::fabs(lin - fb[3 * off + c] / 255.f) >= 1e-3f)
                        gammaDiffers = true;
                }
        }
    Check(anyInRange, "tonemapped center pixel has an unsaturated channel");
    Check(gammaDiffers, "float buffer is linear while byte buffer is gamma'd");

    // A pixel with no contribution stays black in both buffers.
    const size_t corner = size_t(0) * 32 + size_t(0);
    Check(fb[3 * corner] == 0 && ffb[3 * corner] == 0.f,
          "uncovered pixel stays black at full-res offset");
}

void
CheckFrameBufferAutoLinear()
{
    // Box filter (width <= 0.5) skips output-time reconstruction, so the
    // autolinear mean is taken over the raw single-tap buffers and the
    // reference below matches exactly.
    BoxFilter f(0.5f, 0.5f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(32, 32, &f, full, "out", false);

    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_AUTOLINEAR), 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_GAMMA, 2.2, 0);

    const float wl = 500.f;
    for (int py = 6; py < 26; ++py)
        for (int px = 6; px < 26; ++px)
            SplatOne(film, float(px) + 0.5f, float(py) + 0.5f, wl, 0.3f, 1.f,
                     1.f);

    film.UpdateFrameBuffer();
    const RefPixel ref = ExpectedPixel(film, 16, 16, "autolinear");
    const size_t off = size_t(16) * 32 + size_t(16);
    float *ffb = film.GetFloatFrameBuffer();
    bool ok = std::fabs(ffb[3 * off] - ref.lin[0]) < 1e-4f
              && std::fabs(ffb[3 * off + 1] - ref.lin[1]) < 1e-4f
              && std::fabs(ffb[3 * off + 2] - ref.lin[2]) < 1e-4f;
    Check(ok, "float framebuffer matches autolinear reference");
}

void
CheckFrameBufferCropOffset()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    // Crop the right-bottom quadrant of a 64x64 frame.
    const float crop[4] = { 0.5f, 1.f, 0.5f, 1.f };
    FlexImageFilm film(64, 64, &f, crop, "out", false);
    Check(film.XStart() == 32 && film.YStart() == 32, "crop starts at (32,32)");

    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_LINEAR), 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_SENSITIVITY, 10.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_EXPOSURE, 1.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_FSTOP, 1.0, 0);

    const float wl = 550.f;
    for (int py = 36; py < 60; ++py)
        for (int px = 36; px < 60; ++px)
            SplatOne(film, float(px) + 0.5f, float(py) + 0.5f, wl, 0.05f, 1.f,
                     1.f);

    film.UpdateFrameBuffer();
    unsigned char *fb = film.GetFrameBuffer();

    // Inside the crop: written at full-res offset (48,48).
    const size_t inside = size_t(48) * 64 + size_t(48);
    Check(fb[3 * inside] != 0 || fb[3 * inside + 1] != 0
              || fb[3 * inside + 2] != 0,
          "crop pixel written at full-resolution offset");

    // Outside the crop (top-left): must remain untouched.
    const size_t outside = size_t(4) * 64 + size_t(4);
    Check(fb[3 * outside] == 0 && fb[3 * outside + 1] == 0
              && fb[3 * outside + 2] == 0,
          "pixels outside the crop window stay black");
}

// ---------------------------------------------------------------------------
// Stage 3: light-group buffer-sets, routing, and composite
// ---------------------------------------------------------------------------

// A single group with an identity convert must reproduce bX/W exactly
// (D9 regression anchor).
void
CheckGroupSingleIdentity()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);
    Check(film.GroupCount() == 1, "default film has one group");
    Check(film.GroupConvertIsIdentity(0), "default group convert is identity");

    const float wl = 550.f;
    for (int py = 8; py < 24; ++py)
        for (int px = 8; px < 24; ++px)
            SplatOne(film, float(px) + 0.5f, float(py) + 0.5f, wl, 0.4f, 1.f,
                     1.f);

    // GetPixelNormalized must equal the raw bX/W for the identity group.
    const size_t idx = size_t(16) * film.XCount() + size_t(16);
    const float w = film.BufWeight()[idx];
    Check(w > 0.f, "single-group pixel has weight");
    float xyz[3], alpha;
    film.GetPixelNormalized(16, 16, xyz, &alpha);
    const bool ok = Close(xyz[0], film.BufX()[idx] / w)
                    && Close(xyz[1], film.BufY()[idx] / w)
                    && Close(xyz[2], film.BufZ()[idx] / w)
                    && Close(alpha, film.BufAlpha()[idx] / w);
    Check(ok, "single identity group readback is exactly bX/W");
}

// Splat routing: with two groups, a splat lands only in the active set.
void
CheckGroupRouting()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);
    film.SetLightGroupCount(2);
    Check(film.GroupCount() == 2, "SetLightGroupCount grows to two sets");

    const float wl = 550.f;
    // Group 0 contribution.
    film.SetActiveGroup(0);
    SplatOne(film, 16.5f, 16.5f, wl, 1.f, 1.f, 1.f);
    // Group 1 contribution at a distinct pixel.
    film.SetActiveGroup(1);
    SplatOne(film, 40.5f, 40.5f, wl, 1.f, 1.f, 1.f);

    const size_t i0 = size_t(16) * film.XCount() + size_t(16);
    const size_t i1 = size_t(40) * film.XCount() + size_t(40);
    // BufWeight() reads the active set (group 1 now).
    Check(film.BufWeight()[i1] > 0.f,
          "active set (g1) has weight at its splat");
    Check(film.BufWeight()[i0] == 0.f,
          "active set (g1) empty where only g0 splatted");
}

// Composite: two groups with scale 2 / disabled. Group A scaled by 2 doubles
// its contribution; group B disabled contributes nothing.
void
CheckGroupCompositeScaleDisable()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);
    film.SetLightGroupCount(2);

    // Linear tonemap so the composite is a plain linear sum of adapted XYZ.
    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_LINEAR), 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_SENSITIVITY, 10.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_EXPOSURE, 1.0, 0);
    film.SetParameterValue(LUX_FILM_TM_LINEAR_FSTOP, 1.0, 0);

    const float wl = 550.f;
    // Same splat into both groups at the same pixel.
    film.SetActiveGroup(0);
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, 1.f);
    film.SetActiveGroup(1);
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, 1.f);

    // Reference: expected XYZ for a single group at this pixel (bX/W).
    const size_t idx = size_t(32) * film.XCount() + size_t(32);
    const float w = film.BufWeight()[idx];
    Check(w > 0.f, "composite pixel has weight in active set");
    const XYZColor single(film.BufX()[idx] / w, film.BufY()[idx] / w,
                          film.BufZ()[idx] / w);

    // Case 1: both enabled, group A scale 2, group B identity.
    film.SetGroupGlobalScale(0, 2.f);
    float xyzA[3], aA;
    film.GetPixelNormalized(32, 32, xyzA, &aA);
    // Expected = 2*single + single = 3*single (both groups same pixel).
    const bool scaleOk = Close(xyzA[0], 3.f * single[0])
                         && Close(xyzA[1], 3.f * single[1])
                         && Close(xyzA[2], 3.f * single[2]);
    Check(scaleOk, "two-group composite: scale 2 + identity sums to 3x");

    // Case 2: disable group B -> only scaled group A remains (2*single).
    film.SetGroupEnable(1, false);
    float xyzB[3], aB;
    film.GetPixelNormalized(32, 32, xyzB, &aB);
    const bool disOk = Close(xyzB[0], 2.f * single[0])
                       && Close(xyzB[1], 2.f * single[1])
                       && Close(xyzB[2], 2.f * single[2]);
    Check(disOk, "disabled group contributes nothing");
}

// A not-yet-started group (W==0) must contribute nothing to the composite.
void
CheckGroupNotStartedGuard()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);
    film.SetLightGroupCount(2);

    const float wl = 550.f;
    // Only group 0 receives samples; group 1 stays empty.
    film.SetActiveGroup(0);
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, 1.f);

    const size_t idx = size_t(32) * film.XCount() + size_t(32);
    const float w0 = film.BufWeight()[idx]; // active set is group 0
    const XYZColor single(film.BufX()[idx] / w0, film.BufY()[idx] / w0,
                          film.BufZ()[idx] / w0);

    float xyz[3], alpha;
    film.GetPixelNormalized(32, 32, xyz, &alpha);
    const bool ok = Close(xyz[0], single[0]) && Close(xyz[1], single[1])
                    && Close(xyz[2], single[2]);
    Check(ok, "empty group (W==0) contributes nothing to composite");
}

// Alpha is averaged over the started groups.
void
CheckGroupAlphaAverage()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(64, 64, &f, full, "out", false);
    film.SetLightGroupCount(3);

    const float wl = 550.f;
    // Groups 0 and 1 splat alpha 1.0 at the same pixel; group 2 stays empty.
    film.SetActiveGroup(0);
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, 1.f);
    film.SetActiveGroup(1);
    SplatOne(film, 32.5f, 32.5f, wl, 1.f, 1.f, 1.f);

    float xyz[3], alpha;
    film.GetPixelNormalized(32, 32, xyz, &alpha);
    Check(Close(alpha, 1.f), "alpha averaged over two started groups == 1");

    // A pixel where only one group splatted: alpha still 1 (mean over one).
    film.SetActiveGroup(0);
    SplatOne(film, 20.5f, 20.5f, wl, 1.f, 1.f, 1.f);
    float xyz2[3], alpha2;
    film.GetPixelNormalized(20, 20, xyz2, &alpha2);
    Check(Close(alpha2, 1.f), "alpha over a single started group == 1");
}

// ---------------------------------------------------------------------------
// Tonemap kernel registry.
// ---------------------------------------------------------------------------

void
CheckTonemapRegistry()
{
    auto &maps = RegisteredToneMaps();
    Check(maps.count("reinhard") == 1, "reinhard registered");
    Check(maps.count("contrast") == 1, "contrast registered");
    Check(maps.count("maxwhite") == 1, "maxwhite registered");
    Check(maps.count("linear") == 1, "linear registered");
    Check(maps.count("autolinear") == 1, "autolinear registered");
}

void
CheckTonemapReinhardMath()
{
    // Uniform image with Y == 1 Ywa == 1, so scale == a == 0.1.
    ParamSet ps;
    const float pre = 1.f, post = 1.f, burn = 6.f;
    ps.AddFloat("prescale", &pre, 1);
    ps.AddFloat("postscale", &post, 1);
    ps.AddFloat("burn", &burn, 1);
    std::unique_ptr<ToneMap> tm = MakeToneMap("reinhard", ps);
    Check(tm != nullptr, "reinhard tonemap built");
    if (!tm)
        return;

    const int n = 4;
    std::vector<XYZColor> xyz(size_t(n), XYZColor(1.f, 1.f, 1.f));
    tm->Map(xyz, n, 1, 1.f);

    // ys = Y * (a/Ywa) * pre = 0.1; factor = post*(a/Ywa)*(1+ys/b^2)/(1+ys)
    const float a = .1f;
    const float ys = 1.f * a * pre;
    const float expect = a * post * (1.f + ys / (burn * burn)) / (1.f + ys);
    Check(Close(xyz[0][1], expect), "reinhard uniform scale factor");
    // Chromaticity preserved X == Y after a pure scale.
    Check(Close(xyz[0][0], xyz[0][1]), "reinhard preserves chromaticity");

    // TODO: reinhard multiplies by pre_scale, legacy divided?
    ps.EraseFloat("prescale");
    const float pre2 = 4.f;
    ps.AddFloat("prescale", &pre2, 1);
    std::vector<XYZColor> hi(size_t(n), XYZColor(1.f, 1.f, 1.f));
    MakeToneMap("reinhard", ps)->Map(hi, n, 1, 1.f);
    const float ys2 = 1.f * a * pre2;
    const float expect2 = a * post * (1.f + ys2 / (burn * burn)) / (1.f + ys2);
    Check(Close(hi[0][1], expect2), "reinhard prescale multiplies into ys");
    Check(hi[0][1] < xyz[0][1], "reinhard prescale increases compression");

    // Black image must stay black and finite.
    std::vector<XYZColor> black(size_t(n), XYZColor(0.f));
    tm->Map(black, n, 1, 1.f);
    Check(black[0][1] == 0.f && std::isfinite(black[0][1]),
          "reinhard leaves black pixels finite");
}

void
CheckTonemapMaxWhiteMath()
{
    ParamSet ps;
    std::unique_ptr<ToneMap> tm = MakeToneMap("maxwhite", ps);
    Check(tm != nullptr, "maxwhite tonemap built");
    if (!tm)
        return;

    std::vector<XYZColor> xyz
        = { XYZColor(0.f), XYZColor(.5f, .5f, .5f), XYZColor(2.f, 2.f, 2.f),
            XYZColor(.25f, .1f, .05f) };
    tm->Map(xyz, 2, 2, 1.f);
    Check(Close(xyz[2].Y(), 1.f), "maxwhite maps brightest Y to 1");
    Check(Close(xyz[1].Y(), .25f), "maxwhite scales mid pixel by 1/maxY");

    // Fully black image must not produce NaN.
    std::vector<XYZColor> black(4, XYZColor(0.f));
    tm->Map(black, 2, 2, 1.f);
    Check(std::isfinite(black[0][0]) && std::isfinite(black[0][1]),
          "maxwhite black image stays finite");
}

void
CheckTonemapContrastMath()
{
    // Higher display adaptation luminance must brighten the image.
    float ywa = 1.f;
    ParamSet ps;
    ps.AddFloat("ywa", &ywa, 1);
    std::unique_ptr<ToneMap> tm = MakeToneMap("contrast", ps);
    Check(tm != nullptr, "contrast tonemap built");
    if (!tm)
        return;

    const int n = 4;
    std::vector<XYZColor> base(size_t(n), XYZColor(1.f, 1.f, 1.f));
    std::vector<XYZColor> lo(base), hi(base);
    tm->Map(lo, n, 1, 1.f);

    ParamSet ps2;
    const float ywa2 = 50.f;
    ps2.AddFloat("ywa", &ywa2, 1);
    MakeToneMap("contrast", ps2)->Map(hi, n, 1, 1.f);
    Check(hi[0][1] > lo[0][1], "contrast ywa increase brightens image");

    // Ywa matching the image mean leaves it unchanged (s == 1/maxDisplayY).
    ParamSet ps3;
    const float ywa3 = 1.f;
    ps3.AddFloat("ywa", &ywa3, 1);
    std::vector<XYZColor> same(size_t(n), XYZColor(1.f, 1.f, 1.f));
    MakeToneMap("contrast", ps3)->Map(same, n, 1, 1.f);
    Check(Close(same[0][1], 1.f), "contrast matched adaptation is identity");

    // Black image must stay finite.
    std::vector<XYZColor> black(size_t(n), XYZColor(0.f));
    tm->Map(black, n, 1, 1.f);
    Check(std::isfinite(black[0][1]), "contrast black image stays finite");
}

void
CheckTonemapParameters()
{
    GaussianFilter f(2.f, 2.f, 2.f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(32, 32, &f, full, "out", false);

    Check(film.GetParameterValue(LUX_FILM_TM_TONEMAPKERNEL, 0)
              == FlexImageFilm::TMK_AUTOLINEAR,
          "default kernel is still autolinear");

    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_REINHARD), 0);
    Check(film.GetParameterValue(LUX_FILM_TM_TONEMAPKERNEL, 0)
              == FlexImageFilm::TMK_REINHARD,
          "reinhard kernel set/get");
    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_CONTRAST), 0);
    Check(film.GetParameterValue(LUX_FILM_TM_TONEMAPKERNEL, 0)
              == FlexImageFilm::TMK_CONTRAST,
          "contrast kernel set/get");
    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_MAXWHITE), 0);
    Check(film.GetParameterValue(LUX_FILM_TM_TONEMAPKERNEL, 0)
              == FlexImageFilm::TMK_MAXWHITE,
          "maxwhite kernel set/get");

    // Reinhard ids were already plumbed; verify they still round-trip.
    film.SetParameterValue(LUX_FILM_TM_REINHARD_BURN, 9.0, 0);
    Check(
        Close(float(film.GetParameterValue(LUX_FILM_TM_REINHARD_BURN, 0)), 9.f),
        "reinhard burn set/get");
    Check(Close(float(film.GetDefaultParameterValue(LUX_FILM_TM_REINHARD_BURN,
                                                    0)),
                6.f),
          "reinhard burn default unchanged");

    // New contrast ywa id.
    Check(
        Close(float(film.GetParameterValue(LUX_FILM_TM_CONTRAST_YWA, 0)), 1.f),
        "contrast ywa defaults to 1");
    Check(
        Close(float(film.GetDefaultParameterValue(LUX_FILM_TM_CONTRAST_YWA, 0)),
              1.f),
        "contrast ywa default is 1");
    film.SetParameterValue(LUX_FILM_TM_CONTRAST_YWA, 25.0, 0);
    Check(
        Close(float(film.GetParameterValue(LUX_FILM_TM_CONTRAST_YWA, 0)), 25.f),
        "contrast ywa set/get");
    Check(Close(film.ContrastYwa(), 25.f), "contrast ywa accessor");
}

// End-to-end: the film must apply reinhard without falling back to autolinear.
void
CheckFrameBufferReinhard()
{
    BoxFilter f(0.5f, 0.5f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(32, 32, &f, full, "out", false);

    film.SetParameterValue(LUX_FILM_TM_TONEMAPKERNEL,
                           double(FlexImageFilm::TMK_REINHARD), 0);
    film.SetParameterValue(LUX_FILM_TM_REINHARD_BURN, 6.0, 0);

    const float wl = 500.f;
    for (int py = 6; py < 26; ++py)
        for (int px = 6; px < 26; ++px)
            SplatOne(film, float(px) + 0.5f, float(py) + 0.5f, wl, 0.3f, 1.f,
                     1.f);

    film.UpdateFrameBuffer();
    const size_t off = size_t(16) * 32 + size_t(16);
    float *ffb = film.GetFloatFrameBuffer();
    Check(ffb[3 * off + 1] > 0.f && std::isfinite(ffb[3 * off + 1]),
          "reinhard framebuffer is lit and finite");

    // Reference: uniform Y over the splatted region, so Ywa == Y and the
    // tonemapped pixel is the normalized XYZ times the analytic factor.
    float pxyz[3], pa;
    film.GetPixelNormalized(16, 16, pxyz, &pa);
    const float a = .1f;
    const float scale = a / pxyz[1]; // a / Ywa, pre_scale == post_scale == 1
    const float ys = pxyz[1] * scale;
    const float expect = scale * (1.f + ys / 36.f) / (1.f + ys);
    const ColorSystem cs(film.ColorspaceRed()[0], film.ColorspaceRed()[1],
                         film.ColorspaceGreen()[0], film.ColorspaceGreen()[1],
                         film.ColorspaceBlue()[0], film.ColorspaceBlue()[1],
                         film.ColorspaceWhite()[0], film.ColorspaceWhite()[1],
                         1.f);
    const RGBColor ref = cs.Limit(
        cs.ToRGBConstrained(XYZColor(pxyz[0], pxyz[1], pxyz[2]) * expect), 0);
    Check(Close(ffb[3 * off], ref[0], 1e-3f)
              && Close(ffb[3 * off + 1], ref[1], 1e-3f)
              && Close(ffb[3 * off + 2], ref[2], 1e-3f),
          "reinhard framebuffer matches analytic reference");
}

// ---------------------------------------------------------------------------
// Camera response function
// ---------------------------------------------------------------------------

struct CrfBlock
{
    std::string name; // funcname, e.g. "TestFilmRed"
    std::vector<float> I;
    std::vector<float> B;
};

// Writes a .crf fixture in the layout used by real-world files: name line,
// graph line, "I =" with the float table on the next line, then B.
void
WriteCrfFile(const std::string &path, const std::vector<CrfBlock> &blocks)
{
    std::ofstream out(path);
    for (const CrfBlock &b : blocks)
        {
            out << b.name << "\ngraph-log-log-pos\nI =\n";
            for (size_t i = 0; i < b.I.size(); ++i)
                out << (i ? " " : "") << std::scientific << b.I[i];
            out << "\nB =\n";
            for (size_t i = 0; i < b.B.size(); ++i)
                out << (i ? " " : "") << std::scientific << b.B[i];
            out << "\n";
        }
}

std::vector<float>
LinspaceF(float lo, float hi, int n)
{
    std::vector<float> v(n + 1);
    for (int i = 0; i <= n; ++i)
        v[i] = lo + (hi - lo) * float(i) / float(n);
    return v;
}

void
CheckCameraResponsePreset()
{
    CameraResponse crf("Kodachrome_64CD");
    Check(crf.validFile, "CRF preset Kodachrome_64CD loads");

    bool finiteOut = true, monotone = true;
    float prev = -1.f;
    for (int i = 0; i <= 100; ++i)
        {
            RGBColor c(float(i) / 100.f);
            crf.Map(c);
            if (!std::isfinite(c[0]) || !std::isfinite(c[1])
                || !std::isfinite(c[2]))
                finiteOut = false;
            const float y = c.Y();
            if (y < prev - 1e-5f)
                monotone = false;
            prev = y;
        }
    Check(finiteOut, "CRF preset Map() is finite");
    Check(monotone, "CRF preset luma is non-decreasing");

    CameraResponse bogus("NoSuchFilmPreset");
    Check(!bogus.validFile, "unknown CRF preset name is invalid");
}

void
CheckCameraResponseMonoFile()
{
    const std::string path = "/tmp/lux2crf_mono_check.crf";
    // Table spans [0.2, 0.8] so the clamping branches are exercised.
    const std::vector<float> I = LinspaceF(0.2f, 0.8f, 60);
    const std::vector<float> B = LinspaceF(0.f, 1.f, 60);
    WriteCrfFile(path, { { "ClampTestRed", I, B } });

    CameraResponse crf(path);
    Check(crf.validFile, "monochrome CRF fixture loads");

    RGBColor lo(0.1f);
    crf.Map(lo);
    Check(Close(lo[0], 0.f, 1e-6f) && Close(lo[1], 0.f, 1e-6f)
              && Close(lo[2], 0.f, 1e-6f),
          "CRF clamps below table min");

    RGBColor hi(0.95f);
    crf.Map(hi);
    Check(Close(hi[0], 1.f, 1e-6f) && Close(hi[1], 1.f, 1e-6f)
              && Close(hi[2], 1.f, 1e-6f),
          "CRF clamps above table max");

    // Monochrome maps every channel from luma, so a non-gray input must
    // produce equal channels.
    RGBColor c(0.7f, 0.3f, 0.5f);
    crf.Map(c);
    Check(c[0] == c[1] && c[1] == c[2],
          "monochrome CRF maps all channels from luma");

    std::remove(path.c_str());
}

void
CheckCameraResponseColorFile()
{
    const std::string goodPath = "/tmp/lux2crf_color_check.crf";
    const std::string badPath = "/tmp/lux2crf_mixed_check.crf";
    const std::vector<float> I = LinspaceF(0.f, 1.f, 50);
    std::vector<float> Br, Bg, Bb;
    for (float x : I)
        {
            Br.push_back(x * x);
            Bg.push_back(std::pow(x, 1.8f));
            Bb.push_back(std::pow(x, 2.4f));
        }
    WriteCrfFile(goodPath, { { "ColorTestRed", I, Br },
                             { "ColorTestGreen", I, Bg },
                             { "ColorTestBlue", I, Bb } });

    CameraResponse crf(goodPath);
    Check(crf.validFile, "color CRF fixture loads");
    RGBColor c(0.5f, 0.5f, 0.5f);
    crf.Map(c);
    Check(c[0] != c[1] && c[1] != c[2],
          "color CRF maps channels independently");

    // Blocks with mismatched film names must disable the response.
    WriteCrfFile(badPath, { { "FilmARed", I, Br },
                            { "FilmBGreen", I, Bg },
                            { "FilmBBlue", I, Bb } });
    CameraResponse bad(badPath);
    Check(!bad.validFile, "mismatched CRF names disable the response");

    std::remove(goodPath.c_str());
    std::remove(badPath.c_str());
}

void
CheckCameraResponseGammaCompensation()
{
    const std::string path = "/tmp/lux2crf_gamma_check.crf";
    // B approximates I^2.2; the constructor must estimate the source gamma
    // and pre-compensate so the mapped curve is close to identity.
    const std::vector<float> I = LinspaceF(0.f, 1.f, 100);
    std::vector<float> B;
    for (float x : I)
        B.push_back(std::pow(x, 2.2f));
    WriteCrfFile(path, { { "GammaTestRed", I, B } });

    CameraResponse crf(path);
    Check(crf.validFile, "gamma CRF fixture loads");

    float maxerr = 0.f;
    for (int i = 10; i <= 90; ++i)
        {
            const float v = float(i) / 100.f;
            RGBColor c(v);
            crf.Map(c);
            maxerr = std::max(maxerr, std::fabs(c[0] - v));
        }
    // Raw table error at v=0.5 would be ~0.28; compensation must remove it.
    Check(maxerr < 0.05f, "gamma compensation linearizes the response");

    std::remove(path.c_str());
}

void
CheckCameraResponseFilmWiring()
{
    BoxFilter f(0.5f, 0.5f);
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    FlexImageFilm film(32, 32, &f, full, "out", false);

    Check(film.GetParameterValue(LUX_FILM_CAMERA_RESPONSE_ENABLED, 0) == 0.0,
          "CRF disabled by default");

    const float wl = 500.f;
    for (int py = 6; py < 26; ++py)
        for (int px = 6; px < 26; ++px)
            SplatOne(film, float(px) + 0.5f, float(py) + 0.5f, wl, 0.3f, 1.f,
                     1.f);

    film.UpdateFrameBuffer();
    const size_t off = size_t(16) * 32 + size_t(16);
    float *ffb = film.GetFloatFrameBuffer();
    const float baseR = ffb[3 * off], baseG = ffb[3 * off + 1],
                baseB = ffb[3 * off + 2];

    film.SetStringParameterValue(LUX_FILM_CAMERA_RESPONSE_FILE,
                                 "Kodachrome_64CD", 0);
    film.SetParameterValue(LUX_FILM_CAMERA_RESPONSE_ENABLED, 1.0, 0);
    Check(film.GetParameterValue(LUX_FILM_CAMERA_RESPONSE_ENABLED, 0) == 1.0,
          "CRF enabled flag round-trips");
    Check(film.GetStringParameterValue(LUX_FILM_CAMERA_RESPONSE_FILE, 0)
              == "Kodachrome_64CD",
          "CRF file name round-trips");

    film.UpdateFrameBuffer();
    const bool changed = !Close(ffb[3 * off], baseR, 1e-4f)
                         || !Close(ffb[3 * off + 1], baseG, 1e-4f)
                         || !Close(ffb[3 * off + 2], baseB, 1e-4f);
    Check(changed, "enabled CRF changes tonemapped output");

    // Disabling must restore the baseline exactly.
    film.SetParameterValue(LUX_FILM_CAMERA_RESPONSE_ENABLED, 0.0, 0);
    film.UpdateFrameBuffer();
    Check(Close(ffb[3 * off], baseR, 1e-6f)
              && Close(ffb[3 * off + 1], baseG, 1e-6f)
              && Close(ffb[3 * off + 2], baseB, 1e-6f),
          "disabling CRF restores baseline output");
}

} // namespace

int
main()
{
    std::srand(20260925);
    std::cout << "lux2 film_check (Phase 6 Stage C)" << std::endl;

    CheckRegistration();
    CheckCropWindow();
    CheckWeightConservation();
    CheckSplatReadback();
    CheckZBuffer();
    CheckMerge();
    CheckValidity();
    CheckPremultiply();
    CheckParameters();
    CheckClear();
    CheckConcurrentMerge();
    CheckFrameBufferBasics();
    CheckFrameBufferLinear();
    CheckFrameBufferAutoLinear();
    CheckFrameBufferCropOffset();
    CheckGroupSingleIdentity();
    CheckGroupRouting();
    CheckGroupCompositeScaleDisable();
    CheckGroupNotStartedGuard();
    CheckGroupAlphaAverage();

    CheckTonemapRegistry();
    CheckTonemapReinhardMath();
    CheckTonemapMaxWhiteMath();
    CheckTonemapContrastMath();
    CheckTonemapParameters();
    CheckFrameBufferReinhard();

    CheckCameraResponsePreset();
    CheckCameraResponseMonoFile();
    CheckCameraResponseColorFile();
    CheckCameraResponseGammaCompensation();
    CheckCameraResponseFilmWiring();

    if (g_failures == 0)
        {
            std::cout << "lux2filmcheck: ALL CHECKS PASSED" << std::endl;
            return 0;
        }
    std::cerr << "lux2filmcheck: " << g_failures << " CHECK(S) FAILED"
              << std::endl;
    return 1;
}
