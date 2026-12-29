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

// Phase B verification for FlexImageFilm resume-film (.flm) I/O. Splats known
// contributions into a film, writes an FLM, merges it into a fresh film, and
// checks that the beauty buffers and total sample count are restored —
// including the light-tracing fold into the 5-float Pixel.

#include "film/fleximage.h"
#include "core/color/color.h"
#include "core/color/colorsystem.h"
#include "core/math/math.h"
#include "filters/gaussian.h"

#include <enoki/array.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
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

// Broadcast a scalar splat of a monochromatic spectrum value at wl.
void
SplatOne(Film &film, float px, float py, float wl, float L, float alpha,
         float weight)
{
    SpectrumWavelengthsP sw;
    sw.FromWavelength(FloatP(wl));
    film.Splat(FloatP(px), FloatP(py), SWCSpectrumP(L), sw, FloatP(alpha),
               FloatP(weight), FloatP(0.f));
}

// Sum a beauty channel across the active group.
double
SumChannel(const HugeVector<float> &v)
{
    double s = 0.0;
    for (float x : v)
        s += x;
    return s;
}

// Build an 8x8 film with a Gaussian filter.
FlexImageFilm
MakeFilm(GaussianFilter &f)
{
    const float full[4] = { 0.f, 1.f, 0.f, 1.f };
    return FlexImageFilm(8, 8, &f, full, "out", false);
}

// Beauty-only round-trip: splat, write to a stream, merge into a fresh film.
void
TestBeautyRoundTrip()
{
    std::cout << "[beauty round-trip]" << std::endl;
    GaussianFilter f(2.f, 2.f, 2.f);
    FlexImageFilm src = MakeFilm(f);

    // A handful of deterministic splats across distinct pixels.
    for (int i = 0; i < 8; ++i)
        SplatOne(src, float(i) + 0.5f, float(i) + 0.5f, 550.f, float(1 + i),
                 1.f, 1.f);
    src.AddSampleCount(8.0);

    // Serialize to an in-memory FLM stream via the file path (temp file).
    const std::string path = "flm_film_beauty_test.flm";
    Check(src.WriteFilmToFile(path), "WriteFilmToFile succeeds");

    std::ifstream is(path, std::ios_base::in | std::ios_base::binary);
    Check(is.good(), "written FLM file opens for read");

    FlexImageFilm dst = MakeFilm(f);
    const double got = dst.MergeFilmFromStream(is);
    Check(Close(float(got), 8.0f), "MergeFilmFromStream returns sample count");
    Check(Close(float(dst.SampleCount() * 64.0), 8.0f),
          "total committed restored (8)");

    // Beauty channels must match the source exactly (no light to fold).
    bool xOk = true, yOk = true, wOk = true;
    for (size_t i = 0; i < src.BufX().size(); ++i)
        {
            if (!Close(src.BufX()[i], dst.BufX()[i]))
                xOk = false;
            if (!Close(src.BufY()[i], dst.BufY()[i]))
                yOk = false;
            if (!Close(src.BufWeight()[i], dst.BufWeight()[i]))
                wOk = false;
        }
    Check(xOk, "BufX restored");
    Check(yOk, "BufY restored");
    Check(wOk, "BufWeight restored");
    Check(Close(float(SumChannel(src.BufY())), float(SumChannel(dst.BufY()))),
          "BufY total matches across round-trip");

    std::remove(path.c_str());
}

// Light fold: with light splats present, the folded beauty must equal
// bX + lXYZ*invP*w so that a merge (which zeroes lXYZ) reproduces the same
// composite. We verify the folded BufY equals the source's composite mean.
void
TestLightFold()
{
    std::cout << "[light fold]" << std::endl;
    GaussianFilter f(2.f, 2.f, 2.f);
    FlexImageFilm src = MakeFilm(f);

    // Beauty splat at pixel (2,3) and a light splat at the same pixel.
    SplatOne(src, 2.5f, 3.5f, 550.f, 4.f, 1.f, 1.f);
    {
        SpectrumWavelengthsP sw;
        sw.FromWavelength(FloatP(550.f));
        src.SplatLight(FloatP(2.5f), FloatP(3.5f), SWCSpectrumP(2.f), sw,
                       MaskP(true));
    }
    src.AddSampleCount(4.0); // invP = 1/4

    const std::string path = "flm_film_light_test.flm";
    Check(src.WriteFilmToFile(path), "WriteFilmToFile (with light) succeeds");

    std::ifstream is(path, std::ios_base::in | std::ios_base::binary);
    FlexImageFilm dst = MakeFilm(f);
    dst.MergeFilmFromStream(is);

    // The merged film has no light buffer; its BufY at the pixel must equal
    // the source's folded value: bY + lY*invP*w. Read it back via the
    // normalized composite at that pixel and compare to the source composite.
    const int px = 2, py = 3;
    float sxyz[3], dxyz[3], sa = 0.f, da = 0.f;
    src.GetPixelNormalized(px, py, sxyz, &sa);
    dst.GetPixelNormalized(px, py, dxyz, &da);
    Check(Close(sxyz[1], dxyz[1]),
          "folded light reproduces source composite Y at pixel");
    Check(Close(sa, da), "alpha preserved through fold round-trip");

    std::remove(path.c_str());
}

// A second merge into an already-populated film must accumulate (resume).
void
TestResumeAccumulates()
{
    std::cout << "[resume accumulates]" << std::endl;
    GaussianFilter f(2.f, 2.f, 2.f);
    FlexImageFilm a = MakeFilm(f);
    SplatOne(a, 1.5f, 1.5f, 550.f, 3.f, 1.f, 1.f);
    a.AddSampleCount(2.0);

    const std::string path = "flm_film_resume_test.flm";
    Check(a.WriteFilmToFile(path), "WriteFilmToFile succeeds");

    FlexImageFilm b = MakeFilm(f);
    SplatOne(b, 1.5f, 1.5f, 550.f, 3.f, 1.f, 1.f);
    b.AddSampleCount(2.0);

    std::ifstream is(path, std::ios_base::in | std::ios_base::binary);
    b.MergeFilmFromStream(is);
    Check(Close(float(b.SampleCount() * 64.0), 4.0f),
          "resume adds sample counts (2+2=4)");
    Check(Close(float(SumChannel(b.BufY())), 2.f * float(SumChannel(a.BufY()))),
          "resume accumulates beauty (doubles a single copy)");

    std::remove(path.c_str());
}

// In-memory buffer round-trip: WriteFilmToBuffer must produce a gzip stream
// identical in content to the file path, mergeable via MergeFilmFromStream.
// This mirrors the luxSaveFLMToStream / luxUpdateFLMFromStream C-API path.
void
TestWriteFilmToBuffer()
{
    std::cout << "[write film to buffer]" << std::endl;
    GaussianFilter f(2.f, 2.f, 2.f);
    FlexImageFilm src = MakeFilm(f);
    for (int i = 0; i < 8; ++i)
        SplatOne(src, float(i) + 0.5f, float(7 - i) + 0.5f, 550.f, float(2 + i),
                 1.f, 1.f);
    src.AddSampleCount(6.0);

    unsigned int size = 0;
    unsigned char *buf = src.WriteFilmToBuffer(size);
    Check(buf != nullptr && size > 0, "WriteFilmToBuffer returns a buffer");
    if (!buf)
        return;

    // Merge the in-memory buffer into a fresh film.
    std::stringstream stream(std::ios_base::in | std::ios_base::out);
    stream.write(reinterpret_cast<const char *>(buf),
                 static_cast<std::streamsize>(size));
    FlexImageFilm dst = MakeFilm(f);
    const double got = dst.MergeFilmFromStream(stream);
    Check(Close(float(got), 6.0f), "buffer merge returns sample count");

    bool yOk = true, wOk = true;
    for (size_t i = 0; i < src.BufY().size(); ++i)
        {
            if (!Close(src.BufY()[i], dst.BufY()[i]))
                yOk = false;
            if (!Close(src.BufWeight()[i], dst.BufWeight()[i]))
                wOk = false;
        }
    Check(yOk, "buffer merge restores BufY");
    Check(wOk, "buffer merge restores BufWeight");

    delete[] buf;
}

} // namespace

int
main()
{
    TestBeautyRoundTrip();
    TestLightFold();
    TestResumeAccumulates();
    TestWriteFilmToBuffer();

    if (g_failures == 0)
        {
            std::cout << "ALL FLM FILM CHECKS PASSED" << std::endl;
            return 0;
        }
    std::cerr << g_failures << " FLM FILM CHECK(S) FAILED" << std::endl;
    return 1;
}
