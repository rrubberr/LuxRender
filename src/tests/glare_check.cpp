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

// GlareEffect classic mode: thresholding, blade symmetry, layer
// lifecycle (update/delete), and parameter round-trips.

#include "film/glare.h"

#include <algorithm>
#include <cmath>
#include <iostream>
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
    }

} // namespace

int main()
{
    CheckSpotGlare();
    CheckThreshold();
    CheckBladeSymmetry();
    CheckDeleteSticks();
    CheckDisabledLayerMixes();
    CheckDegenerate();
    CheckParams();

    if (g_failures)
    {
        std::cerr << g_failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "all glare checks passed" << std::endl;
    return 0;
}
