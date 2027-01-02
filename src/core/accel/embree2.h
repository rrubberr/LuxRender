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

#ifndef LUX2_EMBREE2_H
#define LUX2_EMBREE2_H

#include "core/math/ray.h"
#include "core/math/geometry.h"
#include "core/math/bbox.h"
#include "core/math/vecp.h"
#include "core/memory/huge_alloc.h"
#include "core/geom_xform.h"

#include <embree4/rtcore.h>

#include <cstdint>
#include <vector>

namespace lux2
{

struct SceneDescription;
struct MeshDesc;
struct InstanceDesc;

// "No site material override".
constexpr std::uint32_t kNoOverride = 0xFFFFFFFFu;

// Packed triangle shading record.
constexpr std::uint32_t TRI_WORDS = 32;
constexpr std::uint32_t kTri_v0 = 0;   // +0..2  x,y,z
constexpr std::uint32_t kTri_v1 = 3;   // +0..2
constexpr std::uint32_t kTri_v2 = 6;   // +0..2
constexpr std::uint32_t kTri_n0 = 9;   // +0..2
constexpr std::uint32_t kTri_n1 = 12;  // +0..2
constexpr std::uint32_t kTri_n2 = 15;  // +0..2
constexpr std::uint32_t kTri_uv0 = 18; // +0..1 u,v
constexpr std::uint32_t kTri_uv1 = 20; // +0..1
constexpr std::uint32_t kTri_uv2 = 22; // +0..1
constexpr std::uint32_t kTri_matID = 24;
constexpr std::uint32_t kTri_lightID = 25;
constexpr std::uint32_t kTri_medFront = 26;
constexpr std::uint32_t kTri_medBack = 27;
// Words 28..31 reserved.

// Traversal hint. Coherent = camera primaries and environment light
// importance samples. Incoherent = diffuse secondaries, shadow rays.
enum class Coherent : bool
{
    No = false,
    Yes = true
};

// The Embree device/scene and tables.
class EmbreeScene
{
  public:
    EmbreeScene() = default;
    ~EmbreeScene();

    EmbreeScene(const EmbreeScene &) = delete;
    EmbreeScene &operator=(const EmbreeScene &) = delete;

    // Build device + scene + tables from tessellated meshes in desc.
    void Build(SceneDescription &desc);

    // Build directly from a vector of worldspace meshes (no instances).
    void BuildFromMeshes(const std::vector<MeshDesc> &meshes);

    // Build with Embree instances.
    void BuildPlaced(const std::vector<MeshDesc> &meshes,
                     const std::vector<std::vector<MeshDesc>> &protoMeshes,
                     const std::vector<InstanceDesc> &instances,
                     GeomXformTable &geomXforms, GeomXformTable &liftXforms,
                     std::vector<std::uint32_t> &geomToBaseOut);

    // Packet intersect.
    void Intersect(RayP &ray, HitP &hit, Coherent hint = Coherent::No) const;

    // Packet occlusion test.
    MaskP Occluded(const RayP &ray, MaskP active,
                   Coherent hint = Coherent::No) const;

    // Fill from the tables. ShadeHit uses the transposed record load. isInst
    // marks lanes that hit an instance and need a prototype->world lift.
    void ShadeHit(HitP &hit, MaskP isInst = MaskP(false)) const;
    void ShadeHit_gather(HitP &hit, MaskP isInst = MaskP(false)) const;

    // Medium id containing the world point.
    std::uint32_t MediumIDAt(const Point3f &p) const;

    BBox
    WorldBound() const
    {
        return bound_;
    }
    size_t
    TriangleCount() const
    {
        return triCount_;
    }

  private:
    static RTCDevice AcquireDevice();

    RTCDevice device_ = nullptr; // borrowed
    RTCScene scene_ = nullptr;   // owned

    size_t triCount_ = 0;
    BBox bound_;

    // Global triangle index -> triRecords[g * TRI_WORDS + word].
    HugeVector<std::uint32_t> triRecords;
    std::vector<std::uint32_t> geomToBase; // placement index P -> base index

    // Instancing.
    std::uint32_t staticMeshCount_ = 0;
    bool hasInstances_ = false;
    std::vector<RTCScene> childScenes_;         // one per prototype
    std::vector<InstanceDesc> instances_;
    std::vector<std::uint32_t> instBase_;       // site i -> placement base
    std::vector<std::uint32_t> placementMat_;   // P -> site matID or kNoOverride
    // Prototype-space -> world lift for instanced hits (slot P+1).
    GeomXformTable liftXforms_;

    // Collapse Embree's (geomID, instID[0]) into the placement index P.
    void CollapseToPlacement(UInt32P &geomID, MaskP &isInst) const;
};

} // namespace lux2

#endif // LUX2_EMBREE2_H
