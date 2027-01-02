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

#include "core/scene.h"

#include "core/dynload.h"
#include "core/accel/embree2.h"
#include "core/shape.h"
#include "core/bsdf_type.h"
#include "core/texture.h"
#include "lights/area.h"
#include "lights/infinite.h"
#include "materials/matte.h"
#include "materials/null.h"
#include "textures/constant.h"
#include "media/homogeneous.h"
#include "media/regionset.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lux2
{

Scene::Scene() = default;
Scene::~Scene() = default;

namespace
{
// matID and the medium IDs are packed into 16-bit halves of a word.
std::uint32_t
ClampPackedID(std::uint32_t id, const char *what)
{
    if (id > 0xFFFFu)
        {
            LOG(LUX_SEVERE, LUX_LIMIT)
                << what << " id " << id
                << " exceeds the 16-bit packed-record limit (65535); "
                << "clamped -- materials/media may alias";
            return 0xFFFFu;
        }
    return id;
}

// Resolve named textures into three type tables. Composite plugins
// (e.g. "scale") name other textures in their parameters.
struct TextureResolver
{
    const std::map<std::string, TextureDesc> &descs;
    std::map<std::string, std::shared_ptr<ColorTexture>> &colorTexTable;
    std::map<std::string, std::shared_ptr<FloatTexture>> &floatTexTable;
    std::map<std::string, std::shared_ptr<FresnelTexture>> &fresnelTexTable;
    const GeomXformTable *geomXforms; // already Resize'd
    std::set<std::string> done;
    std::set<std::string> resolving;

    void
    resolve(const std::string &name)
    {
        if (name.empty() || done.count(name) != 0u)
            return;
        if (resolving.count(name) != 0u)
            {
                LOG(LUX_ERROR, LUX_SYNTAX)
                    << "Recursive texture reference '" << name << "'";
                return;
            }
        auto dit = descs.find(name);
        if (dit == descs.end())
            return; // dangling ref, the consumer plugin falls back.

        resolving.insert(name);
        const TextureDesc &td = dit->second;

        // Build subtextures first so the factory finds them.
        for (const std::string &ref : td.params.TextureRefs())
            resolve(ref);

        // Wire all three tables.
        PluginContext pctx;
        pctx.params = const_cast<ParamSet *>(&td.params);
        pctx.transform = td.toWorld;
        pctx.geomXforms = geomXforms;
        pctx.colorTextures = &colorTexTable;
        pctx.floatTextures = &floatTexTable;
        pctx.fresnelTextures = &fresnelTexTable;

        auto build = [&](auto &reg, auto &table)
            {
                auto rit = reg.find(td.pluginName);
                if (rit == reg.end())
                    {
                        LOG(LUX_ERROR, LUX_BADHANDLE)
                            << "No '" << td.textureType << "' texture plugin '"
                            << td.pluginName << "'";
                        return;
                    }
                // A factory may decline (e.g. an unreadable file based
                // plugin). Do not store null.
                auto tex = rit->second(pctx);
                if (tex)
                    table[name] = std::move(tex);
            };

        if (td.textureType == "color")
            build(DynamicLoader::registeredColorTextures(), colorTexTable);
        else if (td.textureType == "float")
            build(DynamicLoader::registeredFloatTextures(), floatTexTable);
        else if (td.textureType == "fresnel")
            build(DynamicLoader::registeredFresnelTextures(), fresnelTexTable);
        else
            LOG(LUX_ERROR, LUX_SYNTAX)
                << "Unknown texture type '" << td.textureType << "'";

        resolving.erase(name);
        done.insert(name);
    }
};

} // namespace

void
Scene::Commit(SceneDescription &desc)
{
    summary_ = Summary{};
    desc.meshes.clear();
    desc.protoMeshes.clear();
    desc.materials.clear();
    bsdfTable_.ptrs.clear();

    // Build texture tables from desc.textures.
    std::map<std::string, std::shared_ptr<ColorTexture>> colorTexTable;
    std::map<std::string, std::shared_ptr<FloatTexture>> floatTexTable;
    std::map<std::string, std::shared_ptr<FresnelTexture>> fresnelTexTable;

    // Size the local coordinate table before textures resolve.
    geomXforms_.Resize(desc.shapes.size());

    // Resolve every declared texture (and, recursively, the subtextures
    // each one references) into the type tables.
    TextureResolver resolver{ desc.textures, colorTexTable, floatTexTable,
                              fresnelTexTable, &geomXforms_ };
    for (const auto &kv : desc.textures)
        resolver.resolve(kv.first);

    // Material instantiation.
    auto &matReg = DynamicLoader::registeredMaterials();

    // Named material table. Composition materials (mix, glossycoating)
    // resolve their base materials through this.
    std::map<std::string, std::shared_ptr<Material>> namedMatTable;

    // Forward declared so instantiateMaterial can hand it to (mix,
    // glossycoating).
    std::function<std::shared_ptr<Material>(const std::string &)> resolveNamed;

    // Instantiate a material from its ParamSet.
    auto instantiateMaterial
        = [&](const ParamSet &params) -> std::shared_ptr<Material>
        {
            const std::string type = params.FindOneString("type", "null");
            auto it = matReg.find(type);
            if (it == matReg.end())
                {
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "No material plugin registered as '" << type << "'";
                    return std::make_shared<NullMaterial>();
                }
            PluginContext pctx;
            pctx.params = const_cast<ParamSet *>(&params);
            pctx.colorTextures = &colorTexTable;
            pctx.floatTextures = &floatTexTable;
            pctx.fresnelTextures = &fresnelTexTable;
            pctx.namedMaterials = &namedMatTable;
            pctx.resolveNamedMaterial = resolveNamed;
            auto mat = it->second(pctx);
            if (!mat)
                {
                    LOG(LUX_ERROR, LUX_SYNTAX)
                        << "Material plugin '" << type << "' returned null";
                    return std::make_shared<NullMaterial>();
                }
            return mat;
        };

    // Resolve a named material, instantiating it on first use.
    std::set<std::string> matInFlight;
    resolveNamed = [&](const std::string &name) -> std::shared_ptr<Material>
        {
            auto it = namedMatTable.find(name);
            if (it != namedMatTable.end())
                return it->second;
            auto descIt = desc.namedMaterials.find(name);
            if (descIt == desc.namedMaterials.end())
                {
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "Material references unknown named material '"
                        << name << "'";
                    return std::make_shared<NullMaterial>();
                }
            if (!matInFlight.insert(name).second)
                {
                    LOG(LUX_ERROR, LUX_SYNTAX)
                        << "Cyclic named material reference '" << name << "'";
                    return std::make_shared<NullMaterial>();
                }
            auto mat = instantiateMaterial(descIt->second);
            matInFlight.erase(name);
            namedMatTable[name] = mat;
            return mat;
        };

    // Default to matte for unbound shapes.
    {
        auto defaultMat = std::make_shared<MatteMaterial>(
            std::make_shared<ConstantColorTexture>(
                RGBColorP(FloatP(0.9f), FloatP(0.9f), FloatP(0.9f))),
            std::make_shared<ConstantFloatTexture>(FloatP(0.f)));
        desc.materials.push_back(defaultMat);
        bsdfTable_.ptrs.push_back(defaultMat->GetBSDF(DifferentialGeometryP{}));
    }

    // Instantiate named materials. resolveNamed recursively instantiates
    // dependencies, but every entry is pushed here in map order.
    for (const auto &kv : desc.namedMaterials)
        {
            summary_.namedMaterialCount++;
            auto mat = resolveNamed(kv.first);
            const std::uint32_t id
                = static_cast<std::uint32_t>(desc.materials.size());
            desc.materials.push_back(mat);
            bsdfTable_.ptrs.push_back(mat->GetBSDF(DifferentialGeometryP{}));
        }

    // Deduplicate inlined materials binding key -> material id.
    std::map<std::string, std::uint32_t> matIds;
    // Populate named materials.
    {
        std::uint32_t idx = 1;
        for (const auto &kv : desc.namedMaterials)
            {
                matIds["#" + kv.first] = idx++;
            }
    }

    auto resolveMatID = [&](const MaterialBinding &m) -> std::uint32_t
        {
            if (!m.valid())
                return 0;
            if (m.isNamed)
                {
                    auto it = matIds.find("#" + m.namedRef);
                    if (it != matIds.end())
                        return it->second;
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "Shape references unknown named material '"
                        << m.namedRef << "'";
                    return 0;
                }
            // Deduplicate by plugin name and parameter value.
            const std::string key
                = "!" + m.pluginName + "|" + m.params.DedupKey();
            auto it = matIds.find(key);
            if (it != matIds.end())
                return it->second;
            auto mat = instantiateMaterial(m.params);
            const std::uint32_t id
                = static_cast<std::uint32_t>(desc.materials.size());
            desc.materials.push_back(mat);
            bsdfTable_.ptrs.push_back(mat->GetBSDF(DifferentialGeometryP{}));
            matIds[key] = id;
            return id;
        };

    // -------------------------------------------------------------------
    // Medium Registry
    // -------------------------------------------------------------------
    media_.clear();
    mediumTable_.ptrs.clear();
    auto &medReg = DynamicLoader::registeredMediums();

    // Instantiate a medium from its ParamSet.
    auto instantiateMedium
        = [&](const ParamSet &params, const std::string &fallbackType,
              const Transform &toWorld = Transform()) -> std::shared_ptr<Medium>
        {
            std::string type = params.FindOneString("type", "");
            if (type.empty())
                type = fallbackType;
            auto it = medReg.find(type);
            if (it == medReg.end())
                {
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "No medium plugin registered as '" << type << "'";
                    // Fall back to clear so the id stays valid.
                    it = medReg.find("clear");
                    if (it == medReg.end())
                        return nullptr;
                }
            PluginContext pctx;
            pctx.params = const_cast<ParamSet *>(&params);
            pctx.transform = toWorld;
            // Media may reference named textures (sigma_a/sigma_s chains,
            // densitygrid) and use local 3D coordinates.
            pctx.geomXforms = &geomXforms_;
            pctx.colorTextures = &colorTexTable;
            pctx.floatTextures = &floatTexTable;
            pctx.fresnelTextures = &fresnelTexTable;
            auto med = it->second(pctx);
            if (!med)
                {
                    LOG(LUX_ERROR, LUX_SYNTAX)
                        << "Medium plugin '" << type << "' returned null";
                    return nullptr;
                }
            return med;
        };

    // Clear medium at id 0.
    {
        auto it = medReg.find("clear");
        if (it == medReg.end())
            {
                LOG(LUX_SEVERE, LUX_BUG)
                    << "Clear medium is not registered; volumes will misbehave";
            }
        else
            {
                ParamSet empty;
                PluginContext pctx;
                pctx.params = &empty;
                auto clearMed = it->second(pctx);
                media_.push_back(clearMed);
                mediumTable_.ptrs.push_back(clearMed.get());
            }
    }

    // Named volumes -> ids.
    std::map<std::string, std::uint32_t> medIds;
    for (const auto &kv : desc.namedVolumes)
        {
            auto med = instantiateMedium(kv.second, "");
            const std::uint32_t id = static_cast<std::uint32_t>(media_.size());
            media_.push_back(med);
            mediumTable_.ptrs.push_back(med ? med.get() : nullptr);
            medIds["#" + kv.first] = id;
        }

    // Deduplicate inline media.
    auto resolveMediumID = [&](const MediumBinding &b) -> std::uint32_t
        {
            if (!b.valid())
                return LUX2_MEDIUM_CLEAR; // unbound side, ambient
            if (b.isNamed)
                {
                    auto it = medIds.find("#" + b.namedRef);
                    if (it != medIds.end())
                        return it->second;
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "Shape references unknown named volume '"
                        << b.namedRef << "'";
                    return LUX2_MEDIUM_CLEAR;
                }
            const std::string key
                = "!" + b.pluginName + "|" + b.params.DedupKey();
            auto it = medIds.find(key);
            if (it != medIds.end())
                return it->second;
            auto med = instantiateMedium(b.params, b.pluginName);
            const std::uint32_t id = static_cast<std::uint32_t>(media_.size());
            media_.push_back(med);
            mediumTable_.ptrs.push_back(med ? med.get() : nullptr);
            medIds[key] = id;
            return id;
        };

    // Region volumes become children of the ambient composite at id 0.
    summary_.regionCount = static_cast<int>(desc.volumeRegions.size());
    if (!desc.volumeRegions.empty())
        {
            auto composite = std::make_shared<RegionSetMedium>();
            for (const auto &rd : desc.volumeRegions)
                {
                    auto med
                        = instantiateMedium(rd.params, rd.name, rd.toWorld);
                    auto hom
                        = std::dynamic_pointer_cast<HomogeneousMedium>(med);
                    if (!hom)
                        {
                            LOG(LUX_ERROR, LUX_SYNTAX)
                                << "Region volume '" << rd.name
                                << "' must be homogeneous; skipped";
                            continue;
                        }
                    // Region box.
                    std::uint32_t n0 = 0, n1 = 0;
                    const Point3f *pp0 = rd.params.FindPoint("p0", &n0);
                    const Point3f *pp1 = rd.params.FindPoint("p1", &n1);
                    const Point3f p0
                        = (pp0 && n0 >= 1) ? *pp0 : Point3f(0.f, 0.f, 0.f);
                    const Point3f p1
                        = (pp1 && n1 >= 1) ? *pp1 : Point3f(1.f, 1.f, 1.f);
                    // sigma_t == 0 with Le > 0 gives sigBar == 0, so the
                    // tracked flight gathers no emission.
                    if (hom->SigmaTMaxRGB() == 0.f && hom->LeMaxRGB() > 0.f)
                        LOG(LUX_WARNING, LUX_SYNTAX)
                            << "Region volume '" << rd.name
                            << "' is emissive with zero extinction; its emission "
                            << "is not sampled yet";
                    hom->SetBound(BBox(p0, p1), rd.toWorld);
                    composite->AddChild(hom);
                }
            // Replace the clear medium at id 0 with the composite.
            if (!media_.empty())
                media_[0] = composite;
            else
                media_.push_back(composite);
            if (!mediumTable_.ptrs.empty())
                mediumTable_.ptrs[0] = composite.get();
            else
                mediumTable_.ptrs.push_back(composite.get());
        }
    summary_.mediaCount = static_cast<int>(media_.size());

    auto &shapeRegistry = DynamicLoader::registeredShapes();
    std::uint32_t nextAreaLightID = 0;

    // Area light sources collected during tessellation.
    struct AreaLightRecord
    {
        std::string name;
        const ParamSet *params;
        std::uint32_t groupIndex;
    };
    std::vector<AreaLightRecord> areaLightRecords;

    // Instantiate a shape, tessellate, flip, and stamp matID/lightID/medium IDs.
    auto buildMesh = [&](const ShapeDesc &shape, std::uint32_t lightID)
        -> MeshDesc
    {
        MeshDesc md;
        md.toWorld = shape.toWorld;
        auto it = shapeRegistry.find(shape.name);
        if (it == shapeRegistry.end())
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "No shape plugin registered as '" << shape.name << "'";
                return md;
            }
        PluginContext pctx;
        pctx.params = const_cast<ParamSet *>(&shape.params);
        pctx.transform = shape.toWorld;
        std::shared_ptr<Shape> s = it->second(pctx);
        if (!s)
            {
                LOG(LUX_ERROR, LUX_SYNTAX)
                    << "Shape plugin '" << shape.name << "' failed to create";
                return md;
            }
        const std::uint32_t matID = resolveMatID(shape.material);
        const std::uint32_t medIn = resolveMediumID(shape.interior);
        const std::uint32_t medOut = resolveMediumID(shape.exterior);
        s->Tessellate(Transform(), md.tris);
        if (shape.reverseOrientation ^ shape.toWorld.SwapsHandedness())
            {
                for (auto &td : md.tris)
                    {
                        std::swap(td.v1, td.v2);
                        std::swap(td.n1, td.n2);
                        std::swap(td.uv1, td.uv2);
                        td.n0 = -td.n0;
                        td.n1 = -td.n1;
                        td.n2 = -td.n2;
                    }
            }
        for (auto &td : md.tris)
            {
                // matID/medFront/medBack are packed 16-bit.
                td.matID = ClampPackedID(matID, "material");
                td.lightID = lightID;
                // Legacy half space convention.
                td.mediumFrontID = ClampPackedID(medOut, "medium");
                td.mediumBackID = ClampPackedID(medIn, "medium");
            }
        md.bound = s->WorldBound();
        return md;
    };

    // Static shapes, world space meshes.
    for (const auto &shape : desc.shapes)
        {
            summary_.shapeCount++;
            std::uint32_t lightID = LUX_NO_LIGHT;
            if (shape.isAreaLight)
                {
                    summary_.areaLightShapeCount++;
                    if (shape.areaLightName.empty())
                        LOG(LUX_ERROR, LUX_SYNTAX)
                            << "Area-light shape has no light plugin name";
                    lightID = nextAreaLightID++;
                    areaLightRecords.push_back({ shape.areaLightName,
                                                 &shape.areaLightParams,
                                                 shape.lightGroupIndex });
                }
            MeshDesc md = buildMesh(shape, lightID);
            summary_.triangleCount += static_cast<int>(md.tris.size());
            desc.meshes.push_back(std::move(md));
        }

    // Tessellate once each in prototype space.
    desc.protoMeshes.resize(desc.prototypes.size());
    for (std::size_t p = 0; p < desc.prototypes.size(); ++p)
        {
            desc.protoMeshes[p].reserve(desc.prototypes[p].shapes.size());
            for (const auto &shape : desc.prototypes[p].shapes)
                {
                    MeshDesc md = buildMesh(shape, LUX_NO_LIGHT);
                    summary_.triangleCount += static_cast<int>(md.tris.size());
                    desc.protoMeshes[p].push_back(std::move(md));
                }
        }

    // Size the local texture table for every static or instanced.
    {
        std::size_t placementCount = desc.meshes.size();
        for (const InstanceDesc &inst : desc.instances)
            {
                const std::size_t pp = inst.prototype;
                if (pp < desc.protoMeshes.size())
                    placementCount += desc.protoMeshes[pp].size();
            }
        geomXforms_.Resize(placementCount);
    }
    // Static local texture xforms.
    for (std::size_t mi = 0; mi < desc.meshes.size(); ++mi)
        geomXforms_.Set(mi, desc.meshes[mi].toWorld);

    // Site material override indexed by P.
    std::vector<std::uint32_t> placementMat(
        geomXforms_.Records(), kNoOverride);
    {
        std::uint32_t P = static_cast<std::uint32_t>(desc.meshes.size());
        for (const InstanceDesc &inst : desc.instances)
            {
                const std::size_t pp = inst.prototype;
                const std::size_t n
                    = (pp < desc.protoMeshes.size())
                          ? desc.protoMeshes[pp].size()
                          : 0u;
                const std::uint32_t ovr
                    = inst.material.valid()
                          ? ClampPackedID(resolveMatID(inst.material),
                                          "material")
                          : kNoOverride;
                for (std::size_t j = 0; j < n; ++j)
                    placementMat[P + j] = ovr;
                P += static_cast<std::uint32_t>(n);
            }
    }

    // Build Embree accelerator (static meshes + native instances).
    embree_ = std::make_unique<EmbreeScene>();
    embree_->BuildPlaced(desc.meshes, desc.protoMeshes, desc.instances,
                         geomXforms_, liftXforms_, placementMat);
    worldBound_ = embree_->WorldBound();

    // All media are registered.
    mediumTable_.RebuildNonVacuum();

    // Record whether any material lets shadow rays through.
    hasNull_ = false;
    for (const BSDF *b : bsdfTable_.ptrs)
        {
            if (b && has_flag(b->flags(), BSDFType::Null))
                {
                    hasNull_ = true;
                    break;
                }
        }

    // Bind resolving materials (alpha cutout mixes) to table ids.
    {
        MaterialIdMap ids;
        for (size_t i = 0; i < desc.materials.size(); ++i)
            ids.Insert(desc.materials[i].get(), static_cast<uint32_t>(i));
        for (const BSDF *b : bsdfTable_.ptrs)
            if (b && b->MayResolve())
                const_cast<BSDF *>(b)->BindChildren(ids);
    }

    // Light instantiation.
    auto &lightReg = DynamicLoader::registeredLights();

    // Non-area lights are instantiated directly from their descriptors.
    for (const auto &light : desc.lights)
        {
            summary_.lightCount++;
            if (light.name.empty())
                {
                    LOG(LUX_ERROR, LUX_SYNTAX)
                        << "Light source has no plugin name";
                    continue;
                }
            auto it = lightReg.find(light.name);
            if (it == lightReg.end())
                {
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "No light plugin registered as '" << light.name
                        << "'";
                    continue;
                }
            PluginContext pctx;
            pctx.params = const_cast<ParamSet *>(&light.params);
            pctx.transform = light.toWorld;
            pctx.colorTextures = &colorTexTable;
            pctx.floatTextures = &floatTexTable;
            auto l = it->second(pctx);
            if (l)
                {
                    l->SetGroup(light.lightGroupIndex);
                    lights_.push_back(std::move(l));
                }
        }

    // Instantiate the area light plugin per lightID, bind the
    // triangles tagged with that lightID.
    for (std::size_t i = 0; i < areaLightRecords.size(); ++i)
        {
            const AreaLightRecord &rec = areaLightRecords[i];
            auto it = lightReg.find(rec.name.empty() ? "area" : rec.name);
            if (it == lightReg.end())
                {
                    LOG(LUX_ERROR, LUX_BADHANDLE)
                        << "No area-light plugin registered as '" << rec.name
                        << "'";
                    continue;
                }
            PluginContext pctx;
            pctx.params = const_cast<ParamSet *>(rec.params);
            pctx.colorTextures = &colorTexTable;
            pctx.floatTextures = &floatTexTable;
            auto l = it->second(pctx);
            if (!l)
                {
                    LOG(LUX_ERROR, LUX_SYNTAX) << "Area-light plugin '"
                                               << rec.name << "' returned null";
                    continue;
                }

            // Gather triangles whose lightID matches this area light.
            std::vector<TriangleDesc> tris;
            for (const auto &md : desc.meshes)
                for (const auto &td : md.tris)
                    if (td.lightID == static_cast<std::uint32_t>(i))
                        tris.push_back(td);

            auto area = std::dynamic_pointer_cast<AreaLight>(l);
            if (area)
                area->BindGeometry(tris);
            l->SetGroup(rec.groupIndex);
            // Store in lightID order (i == lightID) for HitP.lightID lookup.
            areaLights_.push_back(l);
            lights_.push_back(std::move(l));
        }

    // Build light group tables.
    lightGroups_ = desc.lightGroups;
    // Place groupless lights in a default group.
    if (!lights_.empty() && lightGroups_.empty())
        lightGroups_.push_back("default");
    const int groupCount = static_cast<int>(lightGroups_.size());
    groupLights_.assign(groupCount, {});
    groupInf_.assign(groupCount, {});

    // Indexed by HitP.lightID (i == lightID).
    lightGroupOfArea_.clear();
    lightGroupOfArea_.reserve(areaLightRecords.size());
    for (const AreaLightRecord &rec : areaLightRecords)
        lightGroupOfArea_.push_back(static_cast<int>(rec.groupIndex));

    // Per-group NEE/env list.
    for (const auto &l : lights_)
        {
            const int g = static_cast<int>(l->group());
            if (g >= 0 && g < groupCount)
                {
                    groupLights_[g].push_back(l.get());
                    groupInf_[g].push_back(l->IsInfinite() ? 1.f : 0.f);
                }
        }

    // Inject the world bounding sphere radius.
    if (worldBound_.IsValid())
        {
            const Vector3f diag = worldBound_.Diagonal();
            const float worldRadius = 0.5f * enoki::norm(diag);
            for (const auto &l : lights_)
                if (l->IsInfinite())
                    if (auto *env = dynamic_cast<InfiniteLight *>(l.get()))
                        env->SetWorldRadius(worldRadius);
        }

    // Sampler/filter/camera.
    {
        auto &samplerReg = DynamicLoader::registeredSamplers();
        std::string sname
            = desc.samplerName.empty() ? "lowdiscrepancy" : desc.samplerName;
        auto it = samplerReg.find(sname);
        if (it == samplerReg.end())
            {
                // Never leave sampler_ null!
                LOG(LUX_WARNING, LUX_NOERROR)
                    << "No sampler plugin registered as '" << sname
                    << "'; using 'lowdiscrepancy' instead";
                sname = "lowdiscrepancy";
                it = samplerReg.find(sname);
            }
        if (it != samplerReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.samplerParams;
                sampler_ = it->second(pctx);
            }
    }

    // Pixel sampler.
    {
        auto &psReg = DynamicLoader::registeredPixelSamplers();
        std::string psname = desc.samplerParams.FindOneString("pixelsampler",
                                                              "lowdiscrepancy");
        if (psname == "vegas")
            {
                // Legacy sampler not ported; fall back gracefully.
                LOG(LUX_WARNING, LUX_NOERROR)
                    << "Pixel sampler 'vegas' is unavailable; using "
                       "'lowdiscrepancy' instead";
                psname = "lowdiscrepancy";
            }
        auto it = psReg.find(psname);
        if (it == psReg.end())
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "No pixel sampler plugin registered as '" << psname
                    << "'; using 'lowdiscrepancy' instead";
                it = psReg.find("lowdiscrepancy");
            }
        if (it != psReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.samplerParams;
                pixelSampler_ = it->second(pctx);
            }
    }

    {
        auto &filterReg = DynamicLoader::registeredFilters();
        const std::string fname
            = desc.filterName.empty() ? "gaussian" : desc.filterName;
        auto it = filterReg.find(fname);
        if (it != filterReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.filterParams;
                filter_ = it->second(pctx);
            }
        else
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "No filter plugin registered as '" << fname << "'";
            }
    }

    {
        auto &cameraReg = DynamicLoader::registeredCameras();
        const std::string cname
            = desc.cameraName.empty() ? "perspective" : desc.cameraName;
        auto it = cameraReg.find(cname);
        if (it != cameraReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.cameraParams;
                pctx.transform = desc.cameraTransform;
                pctx.filmParams = &desc.filmParams;
                camera_ = it->second(pctx);
            }
        else
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "No camera plugin registered as '" << cname << "'";
            }
    }

    // Film.
    {
        auto &filmReg = DynamicLoader::registeredFilms();
        const std::string fname
            = desc.filmName.empty() ? "fleximage" : desc.filmName;
        auto it = filmReg.find(fname);
        if (it != filmReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.filmParams;
                pctx.filter = filter_.get();
                film_ = it->second(pctx);
                // Size the film's buffers and ordered group names.
                film_->SetLightGroupCount(groupCount);
                film_->SetLightGroupNames(desc.lightGroups);
                // Merge a resume .flm now that groups are sized.
                if (!desc.suppressFilmResume)
                    {
                        if (!desc.resumeFlmOverride.empty())
                            film_->ApplyResumeFlmOverride(
                                desc.resumeFlmOverride);
                        else
                            film_->ResumeFromFlmIfNeeded();
                    }
            }
        else
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "No film plugin registered as '" << fname << "'";
            }
    }

    // Derive the halt target from haltspp, light group count, sampler batch.
    if (film_)
        {
            const int grain = sampler_ ? int(sampler_->SampleCount()) : 0;
            const int authored = film_->HaltSpp();
            film_->ConfigureHalt(authored, groupCount, grain);
            if (authored > 0 && grain > 0 && film_->HaltSpp() != authored)
                LOG(LUX_WARNING, LUX_NOERROR)
                    << "haltspp " << authored << " over " << groupCount
                    << " light group(s) with sampler grain " << grain
                    << " does not divide evenly: rendering "
                    << film_->PerGroupHaltSpp() << " spp/group ("
                    << film_->HaltSpp() << " total).";
        }

    // Surface integrator.
    {
        auto &siReg = DynamicLoader::registeredSurfaceIntegrators();
        const std::string iname
            = desc.surfIntName.empty() ? "path" : desc.surfIntName;
        auto it = siReg.find(iname);
        if (it != siReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.surfIntParams;
                surfaceIntegrator_ = it->second(pctx);
            }
        else
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "No surface integrator plugin registered as '" << iname
                    << "'";
            }
        // Warn if the scene has media but integrator does not support.
        if (mediumTable_.HasMedia() && surfaceIntegrator_
            && !surfaceIntegrator_->SupportsMedia())
            {
                LOG(LUX_WARNING, LUX_SYNTAX)
                    << "Scene contains volumes but surface integrator '"
                    << iname
                    << "' does not support media; volumes will be ignored.";
            }
    }

    // Renderer.
    {
        auto &rReg = DynamicLoader::registeredRenderers();
        std::string rname
            = desc.rendererName.empty() ? "sampler" : desc.rendererName;
        auto it = rReg.find(rname);
        if (it == rReg.end())
            {
                LOG(LUX_WARNING, LUX_NOERROR)
                    << "No renderer plugin registered as '" << rname
                    << "'; falling back to 'sampler'.";
                rname = "sampler";
                it = rReg.find(rname);
            }
        if (it != rReg.end())
            {
                PluginContext pctx;
                pctx.params = &desc.rendererParams;
                renderer_ = it->second(pctx);
            }
        else
            {
                LOG(LUX_ERROR, LUX_BADHANDLE)
                    << "Renderer registry has no 'sampler' fallback.";
            }
    }

    // Keep the materials alive.
    materials_ = desc.materials;

    // Resolve autofocus now that geometry is committed.
    if (camera_ && embree_)
        camera_->AutoFocus(embree_.get());

    // Resolve the medium enclosing each path origin.
    if (embree_ && mediumTable_.HasMedia())
        {
            Point3f op;
            if (camera_ && camera_->OriginPoint(&op))
                cameraMedium_ = embree_->MediumIDAt(op);
            for (const auto &l : lights_)
                {
                    if (l->IsInfinite() || !l->OriginPoint(&op))
                        continue;
                    const std::uint32_t med = embree_->MediumIDAt(op);
                    if (med != LUX2_MEDIUM_CLEAR)
                        lightMedium_[l.get()] = med;
                }
        }

    committed_ = true;
}

} // namespace lux2
