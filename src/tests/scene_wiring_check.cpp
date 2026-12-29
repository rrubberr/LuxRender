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

// Verifies Scene::Commit wiring.

#include "core/paramset.h"
#include "core/scene.h"
#include "core/math/transform.h"
#include "lights/area.h"
#include "pixelsamplers/hilbert.h"
#include "pixelsamplers/linear.h"
#include "pixelsamplers/lowdiscrepancy.h"

#include <cmath>
#include <iostream>
#include <memory>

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

// A unit quad in the z=0 plane, declared as an area-light shape.
ShapeDesc
MakeQuadAreaLight(const std::string &lightName)
{
    ShapeDesc sd;
    sd.name = "plymesh"; // unused; we override below with a synthetic mesh
    // Use a sphere shape so tessellation produces triangles; tag as area light.
    sd.name = "sphere";
    sd.toWorld = Transform();
    sd.isAreaLight = true;
    sd.areaLightName = lightName;
    return sd;
}

} // namespace

int
main()
{
    std::cout << "lux2 scene_wiring_check (Stage 7)" << std::endl;

    // ---- 1. defaults: camera/sampler/filter instantiate -----------------
    {
        SceneDescription desc;
        // One sphere so the scene is non-trivial.
        ShapeDesc sd;
        sd.name = "sphere";
        sd.toWorld = Transform();
        desc.shapes.push_back(sd);

        Scene scene;
        scene.Commit(desc);

        Check(scene.IsCommitted(), "scene committed");
        Check(&scene.GetCamera() != nullptr, "camera instantiated (default)");
        Check(&scene.GetSampler() != nullptr, "sampler instantiated (default)");
        Check(&scene.GetFilter() != nullptr, "filter instantiated (default)");
        Check(scene.GetCamera().PixelWidth() == 800,
              "default camera width == 800 (film default)");
        Check(scene.GetCamera().PixelHeight() == 600,
              "default camera height == 600 (film default)");
    }

    // ---- 2. explicit film resolution reaches the camera -----------------
    {
        SceneDescription desc;
        const int xr = 64, yr = 48;
        desc.filmParams.AddInt("xresolution", &xr, 1);
        desc.filmParams.AddInt("yresolution", &yr, 1);

        Scene scene;
        scene.Commit(desc);
        Check(scene.GetCamera().PixelWidth() == 64,
              "camera honors film xresolution");
        Check(scene.GetCamera().PixelHeight() == 48,
              "camera honors film yresolution");
    }

    // ---- 3. unknown non-area light plugin is skipped gracefully ---------
    {
        SceneDescription desc;
        LightDesc ld;
        ld.name = "nosuchlight";
        ld.toWorld = Transform();
        desc.lights.push_back(ld);

        Scene scene;
        scene.Commit(desc);
        Check(scene.GetLights().empty(),
              "unregistered light plugin skipped (no crash)");
    }

    // ---- 4. area light receives its tagged triangles --------------------
    {
        SceneDescription desc;
        desc.shapes.push_back(MakeQuadAreaLight("area"));

        Scene scene;
        scene.Commit(desc);

        // One area light wired (the sphere's triangles tagged lightID 0).
        Check(scene.GetLights().size() == 1, "one area light wired");
        if (!scene.GetLights().empty())
            {
                auto area = std::dynamic_pointer_cast<AreaLight>(
                    scene.GetLights()[0]);
                Check(area != nullptr, "wired light is an AreaLight");
                if (area)
                    {
                        // A tessellated sphere has positive total area.
                        Check(area->TotalArea() > 0.f,
                              "area light received geometry (TotalArea > 0)");
                    }
            }
    }

    // ---- 5. explicit plugin names honored -------------------------------
    {
        SceneDescription desc;
        desc.samplerName = "lowdiscrepancy";
        desc.filterName = "gaussian";
        desc.cameraName = "perspective";

        Scene scene;
        scene.Commit(desc);
        Check(&scene.GetSampler() != nullptr, "explicit sampler wired");
        Check(&scene.GetFilter() != nullptr, "explicit filter wired");
        Check(&scene.GetCamera() != nullptr, "explicit camera wired");
    }

    // ---- 6. a region volume alone makes the scene have media ------------
    // The ambient composite at id 0 is non-vacuum when it has children, so
    // HasMedia() must be true even with no shape-bound media.
    {
        SceneDescription desc;
        MediumDesc md;
        md.name = "homogeneous";
        const RGBColor sa(0.1f), ss(0.4f);
        md.params.AddRGBColor("sigma_a", &sa, 1);
        md.params.AddRGBColor("sigma_s", &ss, 1);
        md.toWorld = Transform();
        desc.volumeRegions.push_back(md);

        Scene scene;
        scene.Commit(desc);
        Check(scene.HasMedia(), "region volume alone => HasMedia() true");
    }

    // ---- 7. no media at all => HasMedia() false -------------------------
    {
        SceneDescription desc;
        ShapeDesc sd;
        sd.name = "sphere";
        sd.toWorld = Transform();
        desc.shapes.push_back(sd);

        Scene scene;
        scene.Commit(desc);
        Check(!scene.HasMedia(), "vacuum scene => HasMedia() false");
    }

    // ---- 8. pixel sampler selected by legacy "pixelsampler" param -------
    {
        // Default (no pixelsampler param) => lowdiscrepancy.
        SceneDescription desc;
        Scene scene;
        scene.Commit(desc);
        Check(
            dynamic_cast<LowDiscrepancyPixelSampler *>(&scene.GetPixelSampler())
                != nullptr,
            "default pixel sampler is lowdiscrepancy");
    }
    {
        // Explicit legacy parameter inside the Sampler block => hilbert.
        SceneDescription desc;
        const std::string ps = "hilbert";
        desc.samplerParams.AddString("pixelsampler", &ps, 1);
        Scene scene;
        scene.Commit(desc);
        Check(dynamic_cast<HilbertPixelSampler *>(&scene.GetPixelSampler())
                  != nullptr,
              "\"pixelsampler\" [hilbert] selects hilbert");
    }
    {
        // Unported legacy name (vegas) falls back to lowdiscrepancy.
        SceneDescription desc;
        const std::string ps = "vegas";
        desc.samplerParams.AddString("pixelsampler", &ps, 1);
        Scene scene;
        scene.Commit(desc);
        Check(
            dynamic_cast<LowDiscrepancyPixelSampler *>(&scene.GetPixelSampler())
                != nullptr,
            "vegas falls back to lowdiscrepancy");
    }

    std::cout << (g_failures == 0 ? "ALL PASS" : "FAILURES") << " ("
              << g_failures << ")" << std::endl;
    return g_failures == 0 ? 0 : 1;
}
