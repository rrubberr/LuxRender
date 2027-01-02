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

#ifndef LUX2_SCENE_H
#define LUX2_SCENE_H

#include "core/camera.h"
#include "core/film.h"
#include "core/filter.h"
#include "core/light.h"
#include "core/shape.h"
#include "core/integrator.h"
#include "core/renderer.h"
#include "core/sampler.h"
#include "core/pixelsampler.h"
#include "core/material.h"
#include "core/medium.h"
#include "core/mediumptr_table.h"
#include "core/paramset.h"
#include "core/graphicsstate.h"
#include "core/bsdfptr_table.h"
#include "core/geom_xform.h"

#include "core/math/bbox.h"
#include "core/math/transform.h"

#include <cstdint>
#include <vector>
#include <map>
#include <string>
#include <memory>

namespace lux2
{

class EmbreeScene;

// -----------------------------------------------------------------------
// Parse-time descriptors
// -----------------------------------------------------------------------

// Plugin name, parameters, the object-to-world
// transform in effect, and material/area-light bindings.
struct ShapeDesc
{
    std::string name;  // shape plugin name
    ParamSet params;   // shape parameters
    Transform toWorld; // object-to-world at declaration time

    // Graphics state ReverseOrientation flag.
    bool reverseOrientation = false;

    // Material binding.
    MaterialBinding material;

    // Interior/exterior medium bindings.
    MediumBinding interior;
    MediumBinding exterior;

    // Area light bound to this shape.
    bool isAreaLight = false;
    std::string areaLightName; // light plugin name.
    ParamSet areaLightParams;
    // Lightgroup name and index.
    std::string lightGroup;
    std::uint32_t lightGroupIndex = 0;
};

// A non-area light source as recorded at parse time.
struct LightDesc
{
    std::string name; // light plugin name
    ParamSet params;
    Transform toWorld;
    // Lightgroup name and index.
    std::string lightGroup;
    std::uint32_t lightGroupIndex = 0;
};

// A region volume.
struct MediumDesc
{
    std::string name; // medium plugin name
    ParamSet params;
    Transform toWorld; // region-to-world at declaration time
};

// A prototype recorded between ObjectBegin/ObjectEnd.
struct PrototypeDesc
{
    std::vector<ShapeDesc> shapes;
};

// An ObjectInstance site referencing a prototype.
struct InstanceDesc
{
    std::size_t prototype = 0; // index into SceneDescription::prototypes
    Transform toWorld;         // site CTM
    MaterialBinding material;  // may be invalid so keep prototype materials
};

// -----------------------------------------------------------------------
// Commit-output descriptors
// -----------------------------------------------------------------------

// A tessellated, world-space mesh produced from a ShapeDesc.
struct MeshDesc
{
    std::vector<TriangleDesc> tris; // world space triangles
    BBox bound;                     // world space bound
    // Object-to-world in effect at the shape's declaration.
    Transform toWorld;
};

// -----------------------------------------------------------------------
// SceneDescription
// -----------------------------------------------------------------------

// The scene builder.
struct SceneDescription
{
    // Plugin names and their parameters.
    std::string rendererName;
    ParamSet rendererParams;
    std::string samplerName;
    ParamSet samplerParams;

    std::string filmName;
    ParamSet filmParams;
    // Resumes from this .flm path.
    std::string resumeFlmOverride;
    // When true, Scene::Commit must NOT merge a resume .flm.
    bool suppressFilmResume = false;
    std::string filterName;
    ParamSet filterParams;
    std::string cameraName;
    ParamSet cameraParams;
    std::string surfIntName;
    ParamSet surfIntParams;
    std::string volIntName;
    ParamSet volIntParams;

    // Parse records.
    std::vector<ShapeDesc> shapes;
    std::vector<LightDesc> lights;
    std::vector<MediumDesc> volumeRegions;

    // ObjectBegin/ObjectEnd prototypes and ObjectInstance sites.
    std::vector<PrototypeDesc> prototypes;
    std::map<std::string, std::size_t> prototypeByName; // latest definition
    std::vector<InstanceDesc> instances;

    // Ordered lightgroup names.
    std::vector<std::string> lightGroups;

    // Named materials name -> parameters.
    std::map<std::string, ParamSet> namedMaterials;

    // Named volumes id -> parameters.
    std::map<std::string, ParamSet> namedVolumes;

    // Textures declared in the world block name -> descriptor.
    std::map<std::string, TextureDesc> textures;

    // Tessellated meshes and resolved materials.
    std::vector<MeshDesc> meshes;
    // Commit output for prototypes.
    std::vector<std::vector<MeshDesc>> protoMeshes;
    std::vector<std::shared_ptr<Material>> materials;

    // Resolved media.
    std::vector<std::shared_ptr<Medium>> media;

    // Camera world transform.
    Transform cameraTransform;
};

// -----------------------------------------------------------------------
// Scene
// -----------------------------------------------------------------------

// Built from a SceneDescription at WorldEnd.
class Scene
{
  public:
    Scene();
    ~Scene();

    // Build the Embree scene. Called at WorldEnd.
    void Commit(SceneDescription &desc);

    const Camera &
    GetCamera() const
    {
        return *camera_;
    }
    Film &
    GetFilm() const
    {
        return *film_;
    }
    SurfaceIntegrator &
    GetSurfaceIntegrator()
    {
        return *surfaceIntegrator_;
    }
    VolumeIntegrator &
    GetVolumeIntegrator()
    {
        return *volumeIntegrator_;
    }
    Renderer &
    GetRenderer()
    {
        return *renderer_;
    }
    Sampler &
    GetSampler() const
    {
        return *sampler_;
    }
    PixelSampler &
    GetPixelSampler() const
    {
        return *pixelSampler_;
    }
    Filter &
    GetFilter() const
    {
        return *filter_;
    }

    const std::vector<std::shared_ptr<Light>> &
    GetLights() const
    {
        return lights_;
    }

    // Area lights indexed by lightID.
    const Light *
    GetAreaLight(std::uint32_t id) const
    {
        if (id == LUX_NO_LIGHT
            || id >= static_cast<std::uint32_t>(areaLights_.size()))
            return nullptr;
        return areaLights_[id].get();
    }
    int
    AreaLightCount() const
    {
        return static_cast<int>(areaLights_.size());
    }

    // Lightgroup names in order.
    int
    LightGroupCount() const
    {
        return static_cast<int>(lightGroups_.size());
    }
    const std::string &
    LightGroupName(int i) const
    {
        return lightGroups_[i];
    }

    // Group index of the area light with the given lightID, or -1 if the
    // id is out of range.
    int
    AreaLightGroup(std::uint32_t lightID) const
    {
        if (lightID == LUX_NO_LIGHT
            || lightID >= static_cast<std::uint32_t>(lightGroupOfArea_.size()))
            return -1;
        return lightGroupOfArea_[lightID];
    }

    // All lightsbelonging to group g.
    const std::vector<const Light *> &
    GroupLights(int g) const
    {
        static const std::vector<const Light *> kEmpty;
        if (g < 0 || g >= static_cast<int>(groupLights_.size()))
            return kEmpty;
        return groupLights_[g];
    }
    const std::vector<float> &
    GroupLightInf(int g) const
    {
        static const std::vector<float> kEmpty;
        if (g < 0 || g >= static_cast<int>(groupInf_.size()))
            return kEmpty;
        return groupInf_[g];
    }

    // True if group g has any light.
    bool
    GroupHasLights(int g) const
    {
        return !GroupLights(g).empty();
    }

    // Active group for sequential rendering.
    void
    SetActiveGroup(int g) const
    {
        activeGroup_ = g;
    }
    int
    GetActiveGroup() const
    {
        return activeGroup_;
    }

    BBox
    WorldBound() const
    {
        return worldBound_;
    }

    // The Embree accelerator built at Commit.
    const EmbreeScene *
    GetEmbree() const
    {
        return embree_.get();
    }

    // BSDF pointer table.
    const BsdfPtrTable &
    GetBsdfTable() const
    {
        return bsdfTable_;
    }

    // Medium pointer table (id 0 = clear).
    const MediumPtrTable &
    GetMediumTable() const
    {
        return mediumTable_;
    }

    // Geometry object space transform table.
    const GeomXformTable &
    GetGeomXforms() const
    {
        return geomXforms_;
    }

    // True if any non-clear medium is registered. Gates the integrator
    // sample stride and media branches so geometry-only scenes stay exact.
    bool
    HasMedia() const
    {
        return mediumTable_.HasMedia();
    }

    // True if any material is Null.
    bool
    HasNull() const
    {
        return hasNull_;
    }

    // Medium enclosing the camera origin.
    std::uint32_t
    CameraMediumID() const
    {
        return cameraMedium_;
    }

    // Medium enclosing a light's emission point.
    std::uint32_t
    LightMediumID(const Light *l) const
    {
        auto it = lightMedium_.find(l);
        return it == lightMedium_.end() ? LUX2_MEDIUM_CLEAR : it->second;
    }

    // True after a successful Commit.
    bool
    IsCommitted() const
    {
        return committed_;
    }

    // Tally produced by Commit.
    struct Summary
    {
        int shapeCount = 0;
        int areaLightShapeCount = 0;
        int lightCount = 0;
        int namedMaterialCount = 0;
        int triangleCount = 0; // total tessellated triangles
        int mediaCount = 0;    // registered media (incl. clear at id 0)
        int regionCount = 0;   // region volumes recorded
    };
    const Summary &
    GetSummary() const
    {
        return summary_;
    }

  private:
    std::shared_ptr<Camera> camera_;
    std::shared_ptr<Film> film_;
    std::shared_ptr<SurfaceIntegrator> surfaceIntegrator_;
    std::shared_ptr<VolumeIntegrator> volumeIntegrator_;
    std::shared_ptr<Renderer> renderer_;
    std::shared_ptr<Sampler> sampler_;
    std::shared_ptr<PixelSampler> pixelSampler_;
    std::shared_ptr<Filter> filter_;
    std::vector<std::shared_ptr<Light>> lights_;
    std::vector<std::shared_ptr<Light>> areaLights_; // indexed by lightID
    std::vector<std::shared_ptr<Material>> materials_;
    std::vector<std::shared_ptr<Medium>> media_;
    MediumPtrTable mediumTable_;

    // Transforms for local texture coordinates.
    GeomXformTable geomXforms_;
    // Prototype->world lift for instanced hits.
    GeomXformTable liftXforms_;

    // Lightgroup tables.
    std::vector<std::string> lightGroups_; // use order
    std::vector<int> lightGroupOfArea_;    // parallel to areaLights_
    std::vector<std::vector<const Light *>> groupLights_; // NEE list
    std::vector<std::vector<float>> groupInf_; // infinite flag per entry
    mutable int activeGroup_ = 0;
    // Origin media resolved at commit (geometric point-location).
    std::uint32_t cameraMedium_ = LUX2_MEDIUM_CLEAR;
    std::map<const Light *, std::uint32_t> lightMedium_;
    bool hasNull_ = false;
    BBox worldBound_;
    Summary summary_;
    bool committed_ = false;
    std::unique_ptr<EmbreeScene> embree_;
    BsdfPtrTable bsdfTable_;
};

} // namespace lux2

#endif // LUX2_SCENE_H
