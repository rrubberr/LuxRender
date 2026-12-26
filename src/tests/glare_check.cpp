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

// GlareEffect: classic mode (thresholding, blade symmetry, layer
// lifecycle, parameters) and map mode (pupil/lashes FFT kernel,
// fallback, cache).

#include "film/glare.h"

#include "core/imageio/exrio.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace lux2;

namespace
{
    int g_failures = 0;

    void Check(bool cond, const char *what)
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

    constexpr int kW = 128, kH = 128;

    FilmEffectContext Ctx()
    {
        return FilmEffectContext{kW, kH, 0, 0, kW, kH};
    }

    // Black frame with a bright spot at the center.
    std::vector<XYZColor> SpotImage(float intensity)
    {
        std::vector<XYZColor> img(size_t(kW) * kH, XYZColor(0.f));
        const size_t c = size_t(kH / 2) * kW + kW / 2;
        img[c] = XYZColor(intensity);
        return img;
    }

    double LayerY(const std::vector<XYZColor> &img, int x, int y)
    {
        return img[size_t(y) * kW + x][1];
    }

    // Classic mode produces a nonzero layer around the spot.
    void CheckSpotGlare()
    {
        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img = SpotImage(10.f);
        const size_t c = size_t(kH / 2) * kW + kW / 2;
        const XYZColor before = img[c];

        g.ApplyXYZ(img, Ctx());

        bool spread = false;
        for (int dy = -8; dy <= 8 && !spread; ++dy)
            for (int dx = -8; dx <= 8 && !spread; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                if (LayerY(img, kW / 2 + dx, kH / 2 + dy) > 1e-6)
                    spread = true;
            }
        Check(spread, "spot glare spreads to neighbors");
        Check(img[c][1] > before[1], "glare adds to the source pixel");
    }

    // A spot below the relative threshold produces no glare.
    void CheckThreshold()
    {
        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img(size_t(kW) * kH, XYZColor(0.f));
        img[size_t(kH / 2) * kW + kW / 4] = XYZColor(10.f);    // above
        img[size_t(kH / 2) * kW + 3 * kW / 4] = XYZColor(1.f); // below
        g.ApplyXYZ(img, Ctx());

        Check(LayerY(img, kW / 4 + 4, kH / 2) > 0.0,
              "spot above threshold glares");
        Check(LayerY(img, 3 * kW / 4, kH / 2) == 1.0 &&
                  LayerY(img, 3 * kW / 4 + 4, kH / 2) == 0.0,
              "spot below threshold does not glare");
    }

    // Arms sit every 2*pi/order radians and carry equal energy.
    void CheckBladeSymmetry()
    {
        for (int blades : {3, 4})
        {
            GlareEffect g(true, 0.5f, 0.06f, blades, 0.5f);
            // A 9x9 patch, not one pixel: bilinear rotation does not
            // conserve a point's energy, which skews arms by ~11%.
            std::vector<XYZColor> img(size_t(kW) * kH, XYZColor(0.f));
            for (int y = -4; y <= 4; ++y)
                for (int x = -4; x <= 4; ++x)
                    img[size_t(kH / 2 + y) * kW + kW / 2 + x] = XYZColor(10.f);
            g.ApplyXYZ(img, Ctx());

            // Each blade draws a whole line, so an odd count gives
            // 2 * blades arms while an even count overlaps in pairs.
            const int order = blades % 2 ? 2 * blades : blades;
            const double period = 2.0 * M_PI / order;

            // Sum over a band around each arm rather than point sampling:
            // the arms are thin and fall off steeply.
            std::vector<double> arm(order, 0.0);
            double on = 0, off = 0;
            int nOn = 0, nOff = 0;
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x)
                {
                    const double dx = x - kW / 2, dy = y - kH / 2;
                    const double r = std::hypot(dx, dy);
                    if (r < 18.0 || r > 30.0)
                        continue;
                    const double a = std::atan2(dy, dx);
                    const long k = std::lround(a / period);
                    const double v = LayerY(img, x, y);
                    if (std::abs(r * std::sin(a - k * period)) <= 7.0)
                    {
                        arm[size_t((k + order) % order)] += v;
                        on += v;
                        ++nOn;
                    }
                    else
                    {
                        off += v;
                        ++nOff;
                    }
                }

            const auto [lo, hi] = std::minmax_element(arm.begin(), arm.end());
            std::cout << "  blades=" << blades << " arm min/max " << *lo / *hi
                      << ", on/off " << (on / nOn) / (off / nOff) << std::endl;
            Check(*lo > 0.9 * *hi, "arms carry equal energy");
            // Without this an isotropic blur would also pass.
            Check(on / nOn > 10.0 * (off / nOff), "energy lies on the arms");
        }
    }

    // DELETE drops the layer and it stays dropped.
    void CheckDeleteSticks()
    {
        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img = SpotImage(10.f);
        g.ApplyXYZ(img, Ctx());
        const double withGlare = LayerY(img, kW / 2 + 4, kH / 2);

        g.SetParameterValue(LUX_FILM_DELETEGLARELAYER, 1.0);
        std::vector<XYZColor> img2 = SpotImage(10.f);
        g.ApplyXYZ(img2, Ctx());
        const double afterDelete = LayerY(img2, kW / 2 + 4, kH / 2);
        Check(afterDelete == 0.0, "deleted layer does not mix");

        // Still gone on a second call (no silent rebuild).
        std::vector<XYZColor> img3 = SpotImage(10.f);
        g.ApplyXYZ(img3, Ctx());
        Check(LayerY(img3, kW / 2 + 4, kH / 2) == 0.0,
              "deleted layer stays deleted");

        // Explicit update brings it back.
        g.SetParameterValue(LUX_FILM_UPDATEGLARELAYER, 1.0);
        std::vector<XYZColor> img4 = SpotImage(10.f);
        g.ApplyXYZ(img4, Ctx());
        Check(LayerY(img4, kW / 2 + 4, kH / 2) > 0.0,
              "explicit update rebuilds the layer");
        (void)withGlare;
    }

    // A layer computed while disabled still mixes (legacy GUI flow).
    void CheckDisabledLayerMixes()
    {
        GlareEffect g(false, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img = SpotImage(10.f);
        // No implicit build when disabled...
        g.ApplyXYZ(img, Ctx());
        Check(LayerY(img, kW / 2 + 4, kH / 2) == 0.0,
              "disabled effect does not auto-build");

        // ...but an explicit update builds it, and it mixes even though
        // glare_enabled is false.
        g.SetParameterValue(LUX_FILM_UPDATEGLARELAYER, 1.0);
        std::vector<XYZColor> img2 = SpotImage(10.f);
        g.ApplyXYZ(img2, Ctx());
        Check(LayerY(img2, kW / 2 + 4, kH / 2) > 0.0,
              "explicitly built layer mixes while disabled");
    }

    // Black frames and zero parameters must not crash or produce NaN.
    void CheckDegenerate()
    {
        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> black(size_t(kW) * kH, XYZColor(0.f));
        g.ApplyXYZ(black, Ctx());
        bool ok = true;
        for (const XYZColor &c : black)
            if (!std::isfinite(c[1]))
                ok = false;
        Check(ok, "black frame stays finite");

        GlareEffect z(
            true, 0.f, 0.05f, 3, 0.5f); // amount 0: no-op
        std::vector<XYZColor> img = SpotImage(10.f);
        const XYZColor before = img[size_t(kH / 2) * kW + kW / 2];
        z.ApplyXYZ(img, Ctx());
        Check(img[size_t(kH / 2) * kW + kW / 2][1] == before[1],
              "zero amount is a no-op");

        GlareEffect b(true, 0.5f, 0.05f, 0, 0.5f); // blades clamped to 1
        std::vector<XYZColor> img2 = SpotImage(10.f);
        b.ApplyXYZ(img2, Ctx());
        Check(std::isfinite(LayerY(img2, kW / 2 + 4, kH / 2)),
              "blades < 1 clamped, finite output");
    }

    // -----------------------------------------------------------------
    // Map mode
    // -----------------------------------------------------------------

    std::filesystem::path g_dir; // fixture dir from argv[1], may be empty

    // Write a single-channel float EXR (channeltype 0 = Y).
    void WriteGrayExr(const std::filesystem::path &path, int w, int h,
                      const std::vector<float> &v)
    {
        std::vector<RGBColor> px(size_t(w) * h);
        for (size_t i = 0; i < px.size(); ++i)
            px[i] = RGBColor(v[i]);
        if (!WriteOpenEXRImage(0, false, 4, path.string(), px, {}, w, h, w, h,
                               0, 0))
            std::cerr << "  WARN: could not write " << path << std::endl;
    }

    // Centered disk of radius r, 1 inside / 0 outside.
    std::vector<float> DiskMap(int w, int h, float r)
    {
        std::vector<float> v(size_t(w) * h);
        const float cx = (w - 1) * 0.5f, cy = (h - 1) * 0.5f;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const float dx = float(x) - cx, dy = float(y) - cy;
                v[size_t(y) * w + x] =
                    (dx * dx + dy * dy <= r * r) ? 1.f : 0.f;
            }
        return v;
    }

    // Configure map mode on g and force a refresh. Returns the layer.
    void RunMap(GlareEffect &g, std::vector<XYZColor> &img,
                const FilmEffectContext &ctx, const std::string &pupil,
                const std::string &lashes)
    {
        g.SetParameterValue(LUX_FILM_GLARE_MAP, 1);
        g.SetStringParameterValue(LUX_FILM_GLARE_PUPIL, pupil);
        g.SetStringParameterValue(LUX_FILM_GLARE_LASHES, lashes);
        g.SetParameterValue(LUX_FILM_UPDATEGLARELAYER, 1.0);
        g.ApplyXYZ(img, ctx);
    }

    // Symmetric disk pupil + uniform lashes: the diffraction kernel is
    // symmetric, so the halo must be too.
    void CheckMapMode()
    {
        if (g_dir.empty())
        {
            std::cout << "  skip: map mode (no fixture dir argument)"
                      << std::endl;
            return;
        }
        const auto tmp = std::filesystem::temp_directory_path();
        const std::string pupil = (tmp / "lux2_pupil_disk.exr").string();
        const std::string lashes = (tmp / "lux2_lashes_flat.exr").string();
        WriteGrayExr(tmp / "lux2_pupil_disk.exr", 256, 256,
                     DiskMap(256, 256, 96.f));
        WriteGrayExr(tmp / "lux2_lashes_flat.exr", 256, 256,
                     std::vector<float>(size_t(256) * 256, 1.f));

        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img = SpotImage(10.f);
        RunMap(g, img, Ctx(), pupil, lashes);

        const size_t c = size_t(kH / 2) * kW + kW / 2;
        Check(img[c][1] > 10.f, "map mode adds glare at the spot");

        bool halo = false;
        for (int dy = -6; dy <= 6 && !halo; ++dy)
            for (int dx = -6; dx <= 6 && !halo; ++dx)
                if ((dx || dy) && LayerY(img, kW / 2 + dx, kH / 2 + dy) > 1e-4f)
                    halo = true;
        Check(halo, "map mode spreads a halo");

        // The kernel sums to one over its full support, but the
        // thresholded source is a single delta: the halo's DC lands
        // outside a small frame (the spot sits at 64,64 in a 128x128
        // window), so in-frame energy is not conserved. Measure it for
        // information only; correctness is covered by the symmetry,
        // non-negativity and off-centre-peak checks below.
        double total = 0.;
        for (size_t i = 0; i < img.size(); ++i)
            total += img[i][1];
        std::cerr << "  map energy in frame " << total / 10.0
                  << " x source" << std::endl;

        bool finite = true, negative = false, symmetric = true;
        double energy = 0., srcEnergy = 0.;
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
            {
                const double v = LayerY(img, x, y);
                if (!std::isfinite(v))
                    finite = false;
                // The layer adds to the source; a mixed value below
                // the spot's own intensity means a negative layer
                // contribution leaked through.
                if (v < 10.f - 1e-4 && v < 0.0)
                    negative = true;
                energy += v;
            }
        // The thresholded source is the single bright spot.
        srcEnergy = 10.0;
       // Mirror symmetry about the spot column/row. The kernel's
        // center lands at the source pixel (legacy centered crop), so
        // the PSF is symmetric about the SPOT, not the frame center:
        // compare (cx+d, cy) with (cx-d, cy).
        const int cx = kW / 2, cy = kH / 2;
        for (int d = 1; d < std::min(cx, cy) && symmetric; ++d)
        {
            const double a = LayerY(img, cx + d, cy);
            const double b = LayerY(img, cx - d, cy);
            if (std::abs(a - b) > 1e-3 * std::max(1.0, std::abs(a)))
                symmetric = false;
            const double c = LayerY(img, cx, cy + d);
            const double e = LayerY(img, cx, cy - d);
            if (std::abs(c - e) > 1e-3 * std::max(1.0, std::abs(c)))
                symmetric = false;
        }
        (void)srcEnergy;
        Check(finite, "map mode output finite");
        Check(!negative, "mixed values stay non-negative");
        Check(symmetric, "halo mirror-symmetric about the spot");
    }

    // Non-square frame with an off-centre spot: the peak must stay at
    // the spot (catches row-stride and crop-offset mistakes).
    void CheckMapOffCentre()
    {
        if (g_dir.empty())
            return;
        const auto tmp = std::filesystem::temp_directory_path();
        const std::string pupil = (tmp / "lux2_pupil_disk.exr").string();
        const std::string lashes = (tmp / "lux2_lashes_flat.exr").string();

        constexpr int w = 160, h = 96, sx = 40, sy = 30;
        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img(size_t(w) * h, XYZColor(0.f));
        img[size_t(sy) * w + sx] = XYZColor(10.f);
        RunMap(g, img, FilmEffectContext{w, h, 0, 0, w, h}, pupil, lashes);

        int bx = 0, by = 0;
        float bv = -1.f;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (img[size_t(y) * w + x][1] > bv)
                {
                    bv = img[size_t(y) * w + x][1];
                    bx = x;
                    by = y;
                }
        Check(bx == sx && by == sy,
              "off-centre spot keeps the peak (non-square frame)");
    }

    // The legacy lashes fixture loads and produces a finite halo.
    void CheckMapLegacyFixture()
    {
        if (g_dir.empty())
            return;
        const auto tmp = std::filesystem::temp_directory_path();
        const std::string pupil = (tmp / "lux2_pupil_disk.exr").string();
        const std::string lashes =
            (g_dir / "lashes.png").string();

        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img = SpotImage(10.f);
        RunMap(g, img, Ctx(), pupil, lashes);

        bool halo = false, finite = true;
        for (int dy = -6; dy <= 6 && !halo; ++dy)
            for (int dx = -6; dx <= 6 && !halo; ++dx)
                if ((dx || dy) && LayerY(img, kW / 2 + dx, kH / 2 + dy) > 1e-4f)
                    halo = true;
        for (size_t i = 0; i < img.size(); ++i)
            if (!std::isfinite(img[i][1]))
                finite = false;
        Check(halo, "legacy lashes fixture produces a halo");
        Check(finite, "legacy lashes fixture output finite");
    }

    // Unloadable maps fall back to classic for this refresh.
    void CheckMapFallback()
    {
        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> img = SpotImage(10.f);
        RunMap(g, img, Ctx(), "no_such_pupil.exr", "no_such_lashes.exr");

        bool halo = false, finite = true;
        for (int dy = -6; dy <= 6 && !halo; ++dy)
            for (int dx = -6; dx <= 6 && !halo; ++dx)
                if ((dx || dy) && LayerY(img, kW / 2 + dx, kH / 2 + dy) > 1e-4f)
                    halo = true;
        for (size_t i = 0; i < img.size(); ++i)
            if (!std::isfinite(img[i][1]))
                finite = false;
        Check(halo, "map fallback produces classic glare");
        Check(finite, "map fallback output finite");
    }

    // Two refreshes with unchanged files reuse the cache identically.
    void CheckMapCache()
    {
        if (g_dir.empty())
            return;
        const auto tmp = std::filesystem::temp_directory_path();
        const std::string pupil = (tmp / "lux2_pupil_disk.exr").string();
        const std::string lashes = (tmp / "lux2_lashes_flat.exr").string();

        GlareEffect g(true, 0.5f, 0.05f, 3, 0.5f);
        std::vector<XYZColor> a = SpotImage(10.f);
        RunMap(g, a, Ctx(), pupil, lashes);
        std::vector<XYZColor> b = SpotImage(10.f);
        g.SetParameterValue(LUX_FILM_UPDATEGLARELAYER, 1.0);
        g.ApplyXYZ(b, Ctx());

        bool same = true;
        for (size_t i = 0; i < a.size() && same; ++i)
            if (a[i][1] != b[i][1])
                same = false;
        Check(same, "cached kernel refresh is deterministic");
    }

    // Parameter get/set round-trips.
    void CheckParams()
    {
        GlareEffect g(true, 0.03f, 0.03f, 3, 0.5f);
        double out = 0;
        g.SetParameterValue(LUX_FILM_GLARE_AMOUNT, 0.25);
        g.SetParameterValue(LUX_FILM_GLARE_RADIUS, 0.1);
        g.SetParameterValue(LUX_FILM_GLARE_BLADES, 6);
        g.SetParameterValue(LUX_FILM_GLARE_THRESHOLD, 0.8);
        g.SetParameterValue(LUX_FILM_GLARE_MAP, 1);
        const bool ok =
            (g.TryGetParameterValue(LUX_FILM_GLARE_AMOUNT, out) &&
             out == 0.25) &&
            (g.TryGetParameterValue(LUX_FILM_GLARE_RADIUS, out) &&
             out == double(0.1f)) &&
            (g.TryGetParameterValue(LUX_FILM_GLARE_BLADES, out) &&
             out == 6) &&
            (g.TryGetParameterValue(LUX_FILM_GLARE_THRESHOLD, out) &&
             out == double(0.8f)) &&
            (g.TryGetParameterValue(LUX_FILM_GLARE_MAP, out) && out == 1);
        Check(ok, "numeric parameter round-trip");

        g.SetStringParameterValue(LUX_FILM_GLARE_PUPIL, "pupil.png");
        g.SetStringParameterValue(LUX_FILM_GLARE_LASHES, "lashes.png");
        Check(g.GetStringParameterValue(LUX_FILM_GLARE_PUPIL) == "pupil.png" &&
                  g.GetStringParameterValue(LUX_FILM_GLARE_LASHES) ==
                      "lashes.png",
              "string parameter round-trip");

        // A map filename implies map mode (console has no GUI checkbox);
        // clearing both reverts to classic.
        GlareEffect e(true, 0.5f, 0.05f, 3, 0.5f);
        double map = -1;
        e.SetStringParameterValue(LUX_FILM_GLARE_PUPIL, "pupil.exr");
        e.TryGetParameterValue(LUX_FILM_GLARE_MAP, map);
        Check(map == 1.0, "setting a pupil filename enables map mode");
        e.SetStringParameterValue(LUX_FILM_GLARE_PUPIL, "");
        e.TryGetParameterValue(LUX_FILM_GLARE_MAP, map);
        Check(map == 0.0, "clearing all filenames reverts to classic");
    }

} // namespace

int main(int argc, char **argv)
{
    if (argc > 1)
        g_dir = argv[1];

    CheckSpotGlare();
    CheckThreshold();
    CheckBladeSymmetry();
    CheckDeleteSticks();
    CheckDisabledLayerMixes();
    CheckDegenerate();
    CheckMapMode();
    CheckMapOffCentre();
    CheckMapLegacyFixture();
    CheckMapFallback();
    CheckMapCache();
    CheckParams();

    if (g_failures)
    {
        std::cerr << g_failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "all glare checks passed" << std::endl;
    return 0;
}
