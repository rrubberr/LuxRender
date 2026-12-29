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

// Verifies the perspective camera.

#include "cameras/environment.h"
#include "cameras/orthographic.h"
#include "cameras/perspective.h"
#include "core/math/ray.h"
#include "core/math/transform.h"
#include "core/math/vecp.h"

#include <cmath>
#include <iostream>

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

// Build an identity-transform camera, fov 90, square 100x100 film.
PerspectiveCamera
MakeCamera()
{
    const float screen[4] = { -1.f, 1.f, -1.f, 1.f };
    return PerspectiveCamera(Transform(), screen, 1e-3f, 1e30f, 0.f, 100, 100,
                             90.f);
}

} // namespace

int
main()
{
    std::cout << "lux2 camera_check (Stage 4)" << std::endl;

    PerspectiveCamera cam = MakeCamera();

    Check(cam.PixelWidth() == 100, "PixelWidth == 100");
    Check(cam.PixelHeight() == 100, "PixelHeight == 100");

    // ---- 1. center pixel -> +Z ------------------------------------------
    {
        RayP ray;
        FloatP weight;
        cam.GenerateRay(FloatP(50.f), FloatP(50.f), FloatP(0.f), &ray, &weight);
        // dir should be (0,0,1).
        bool ok = std::abs(float(ray.d.x()[0])) < 1e-5f
                  && std::abs(float(ray.d.y()[0])) < 1e-5f
                  && std::abs(float(ray.d.z()[0]) - 1.f) < 1e-5f;
        Check(ok, "center pixel ray points along +Z");
        // origin at camera (0,0,0).
        bool originOk = std::abs(float(ray.o.x()[0])) < 1e-5f
                        && std::abs(float(ray.o.z()[0])) < 1e-5f;
        Check(originOk, "ray origin at camera position");
    }

    // ---- 2. corner divergence, symmetric --------------------------------
    {
        RayP tl, br;
        FloatP w;
        cam.GenerateRay(FloatP(0.f), FloatP(0.f), FloatP(0.f), &tl, &w);
        cam.GenerateRay(FloatP(100.f), FloatP(100.f), FloatP(0.f), &br, &w);
        // top-left (y=0 -> screenY=+1) has +y dir; bottom-right has -y.
        const bool tlUp = float(tl.d.y()[0]) > 1e-3f;
        const bool brDown = float(br.d.y()[0]) < -1e-3f;
        Check(tlUp && brDown, "corners diverge vertically");
        // symmetric magnitudes.
        const bool sym
            = std::abs(float(tl.d.y()[0]) + float(br.d.y()[0])) < 1e-4f;
        Check(sym, "vertical divergence symmetric");
        // all forward (+Z).
        const bool fwd = float(tl.d.z()[0]) > 0.f && float(br.d.z()[0]) > 0.f;
        Check(fwd, "corner rays point forward (+Z)");
    }

    // ---- 3. SampleRay matches GenerateRay at center ---------------------
    {
        RayP g, s;
        FloatP gw, spdf, sw;
        cam.GenerateRay(FloatP(50.f), FloatP(50.f), FloatP(0.f), &g, &gw);
        cam.SampleRay(FloatP(0.5f), FloatP(0.5f), FloatP(0.f), &s, &spdf, &sw);
        const bool same
            = std::abs(float(s.d.z()[0]) - float(g.d.z()[0])) < 1e-5f
              && std::abs(float(s.d.x()[0]) - float(g.d.x()[0])) < 1e-5f;
        Check(same, "SampleRay(center) matches GenerateRay(center)");
    }

    // ---- 4. Pdf ---------------------------------------------------------
    {
        // Apixel: tanHalf=tan(45)=1; xPixW=2*1*2*0.5/100=0.02; Apixel=0.0004.
        const float expectedCenter = 1.f / 0.0004f; // cos=1 at center
        RayP center;
        FloatP w;
        cam.GenerateRay(FloatP(50.f), FloatP(50.f), FloatP(0.f), &center, &w);
        const float pdfC = float(cam.Pdf(center)[0]);
        Check(std::abs(pdfC - expectedCenter) < 1.f, "Pdf(center) == 1/Apixel");

        // Backwards ray -> 0.
        RayP back;
        back.d = Vector3fP(FloatP(0.f), FloatP(0.f), FloatP(-1.f));
        const float pdfB = float(cam.Pdf(back)[0]);
        Check(pdfB == 0.f, "Pdf(backwards ray) == 0");
    }

    // ---- Orthographic camera --------------------------------------------
    std::cout << "\nlux2 ortho camera_check" << std::endl;
    {
        const float screen[4] = { -1.f, 1.f, -1.f, 1.f };
        OrthoCamera oc(Transform(), screen, 1e-3f, 1e30f, 0.f, 100, 100);

        Check(oc.PixelWidth() == 100 && oc.PixelHeight() == 100,
              "ortho resolution 100x100");
        Check(oc.SampleDimensionCount() == 0, "ortho has no lens dims");

        // Parallel rays: two different pixels share the +Z direction.
        RayP a, b;
        FloatP w;
        oc.GenerateRay(FloatP(25.f), FloatP(25.f), FloatP(0.f), &a, &w);
        oc.GenerateRay(FloatP(75.f), FloatP(75.f), FloatP(0.f), &b, &w);
        const bool parallel
            = std::abs(float(a.d.x()[0]) - float(b.d.x()[0])) < 1e-6f
              && std::abs(a.d.z()[0] - b.d.z()[0]) < 1e-6f;
        Check(parallel, "ortho rays are parallel");
        const bool fwd = float(a.d.z()[0]) > 0.999f;
        Check(fwd, "ortho ray points along +Z");

        // Origins differ laterally and sit on the z==0 film plane.
        const bool originDiffers
            = std::abs(float(a.o.x()[0]) - float(b.o.x()[0])) > 1e-3f;
        Check(originDiffers, "ortho origins vary across the film");
        Check(std::abs(float(a.o.z()[0])) < 1e-5f,
              "ortho origin on z==0 plane");

        // Pdf == 1/apixel for an axial ray inside the window.
        // apixel = (2/100)*(2/100) = 4e-4 -> pdf = 2500.
        const float pdfA = float(oc.Pdf(a)[0]);
        Check(std::abs(pdfA - 2500.f) < 1.f, "ortho Pdf == 1/apixel");

        // A non-axial ray has zero density.
        RayP skew;
        skew.o = a.o;
        skew.d = Vector3fP(FloatP(0.7f), FloatP(0.f), FloatP(0.7f));
        Check(float(oc.Pdf(skew)[0]) == 0.f,
              "ortho Pdf == 0 for non-axial ray");

        // Project round-trips the film coordinates of an axial connection.
        FloatP px(0.f), py(0.f), We(0.f), cosCam(0.f);
        const MaskP ok
            = oc.Project(a.d, &px, &py, &We, &cosCam, MaskP(true), a.o);
        Check(bool(ok[0]), "ortho Project accepts axial connection");
        // Recovered pixel coords match the generated (25.5-ish) sample.
        const bool pxOk = std::abs(float(px[0]) - 25.f) < 1.5f;
        Check(pxOk, "ortho Project recovers film x");
    }

    // ---- Environment camera ---------------------------------------------
    std::cout << "\nlux2 environment camera_check" << std::endl;
    {
        EnvironmentCamera ec(Transform(), 1e-3f, 1e30f, 0.f, 100, 100);

        Check(ec.PixelWidth() == 100 && ec.PixelHeight() == 100,
              "env resolution 100x100");
        Check(ec.SampleDimensionCount() == 0, "env has no lens dims");

        Point3f origin;
        Check(ec.OriginPoint(&origin) && std::abs(origin.x()) < 1e-5f
                  && std::abs(origin.z()) < 1e-5f,
              "env origin at camera position");

        // Top row (y=0) -> +Y pole; bottom row (y=yRes) -> -Y pole.
        RayP top, bot, mid;
        FloatP w;
        ec.GenerateRay(FloatP(50.f), FloatP(0.f), FloatP(0.f), &top, &w);
        ec.GenerateRay(FloatP(50.f), FloatP(100.f), FloatP(0.f), &bot, &w);
        Check(top.d.y()[0] > 0.999f, "env top row points +Y");
        Check(bot.d.y()[0] < -0.999f, "env bottom row points -Y");

        // All rays share the single origin.
        ec.GenerateRay(FloatP(10.f), FloatP(70.f), FloatP(0.f), &mid, &w);
        const bool sameOrigin
            = std::abs(float(mid.o.x()[0]) - float(top.o.x()[0])) < 1e-5f
              && std::abs(float(mid.o.z()[0]) - float(top.o.z()[0])) < 1e-5f;
        Check(sameOrigin, "env rays share one origin");

        // Pdf == 1/(2*pi^2*sin(theta)). At y=50 -> theta=pi/2 -> sin=1.
        RayP eq;
        ec.GenerateRay(FloatP(50.f), FloatP(50.f), FloatP(0.f), &eq, &w);
        const float expPdf
            = 1.f / (2.f * 3.14159265358979f * 3.14159265358979f * 1.f);
        Check(std::abs(float(ec.Pdf(eq)[0]) - expPdf) < 1e-4f,
              "env Pdf == 1/(2*pi^2*sin(theta)) at equator");

        // Project round-trips an interior pixel's film coordinates.
        RayP g;
        ec.GenerateRay(FloatP(25.f), FloatP(30.f), FloatP(0.f), &g, &w);
        FloatP px(0.f), py(0.f), We(0.f), cosCam(0.f);
        const MaskP ok
            = ec.Project(g.d, &px, &py, &We, &cosCam, MaskP(true), g.o);
        Check(bool(ok[0]), "env Project accepts interior direction");
        const bool rtX = std::abs(float(px[0]) - 25.f) < 1.5f;
        const bool rtY = std::abs(float(py[0]) - 30.f) < 1.5f;
        Check(rtX && rtY, "env Project round-trips film coords");
    }

    std::cout << (g_failures == 0 ? "ALL PASSED" : "FAILURES") << " ("
              << g_failures << ")" << std::endl;
    return g_failures == 0 ? 0 : 1;
}
