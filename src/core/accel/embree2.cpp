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

#include "core/accel/embree2.h"
#include "core/scene.h"
#include "core/shape.h"
#include "core/math/math.h"
#include "core/math/simd_transpose.h"
#include "core/error.h"

#include <cstring>
#include <limits>
#include <tuple>

namespace lux2
{

// The transposed ShadeHit kernel addresses record fields by word index.
static_assert(TRI_WORDS == 32u, "triangle record is 32 words");
static_assert(kTri_v0 == 0u && kTri_v1 == 3u && kTri_v2 == 6u,
              "record order: v0,v1,v2");
static_assert(kTri_n0 == 9u && kTri_n1 == 12u && kTri_n2 == 15u,
              "record order: n0,n1,n2");
static_assert(kTri_uv0 == 18u && kTri_uv1 == 20u && kTri_uv2 == 22u,
              "record order: uv0,uv1,uv2");
static_assert(kTri_matID == 24u && kTri_lightID == 25u && kTri_medFront == 26u
                  && kTri_medBack == 27u,
              "record order: ids");

// ---------------------------------------------------------------------------
// RTCDevice
// ---------------------------------------------------------------------------

RTCDevice
EmbreeScene::AcquireDevice()
{
    static RTCDevice dev = []
        {
#ifdef LUX_USE_HUGEPAGES
            // Ask Embree explicitly for hugepages.
            RTCDevice d = rtcNewDevice("hugepages=1");
#else
            RTCDevice d = rtcNewDevice("");
#endif
            rtcSetDeviceErrorFunction(
                d,
                [](void *, RTCError code, const char *str)
                    {
                        LOG(LUX_SEVERE, LUX_BUG)
                            << "Embree error " << (int)code << ": " << str;
                    },
                nullptr);
            return d;
        }();
    return dev;
}

EmbreeScene::~EmbreeScene()
{
    if (scene_)
        rtcReleaseScene(scene_);
    // Child scenes are retained by the instances, but we also hold a
    // reference from rtcNewScene/rtcAttachGeometry; release ours.
    for (RTCScene c : childScenes_)
        if (c)
            rtcReleaseScene(c);
    // Device intentionally not released.
}

// ---------------------------------------------------------------------------
// Scene Build
// ---------------------------------------------------------------------------

namespace
{
// Append mesh's triangle shading records.
void
AppendMeshRecords(HugeVector<std::uint32_t> &recs, const MeshDesc &m,
                  std::uint32_t base)
{
    for (size_t i = 0; i < m.tris.size(); ++i)
        {
            const TriangleDesc &td = m.tris[i];
            uint32_t *rec = recs.data() + size_t(base + i) * TRI_WORDS;
            auto putF = [&](uint32_t w, float v)
                { std::memcpy(rec + w, &v, sizeof(v)); };
            auto putU = [&](uint32_t w, uint32_t v) { rec[w] = v; };
            putF(kTri_v0 + 0, td.v0.x());
            putF(kTri_v0 + 1, td.v0.y());
            putF(kTri_v0 + 2, td.v0.z());
            putF(kTri_v1 + 0, td.v1.x());
            putF(kTri_v1 + 1, td.v1.y());
            putF(kTri_v1 + 2, td.v1.z());
            putF(kTri_v2 + 0, td.v2.x());
            putF(kTri_v2 + 1, td.v2.y());
            putF(kTri_v2 + 2, td.v2.z());
            putF(kTri_n0 + 0, td.n0.x());
            putF(kTri_n0 + 1, td.n0.y());
            putF(kTri_n0 + 2, td.n0.z());
            putF(kTri_n1 + 0, td.n1.x());
            putF(kTri_n1 + 1, td.n1.y());
            putF(kTri_n1 + 2, td.n1.z());
            putF(kTri_n2 + 0, td.n2.x());
            putF(kTri_n2 + 1, td.n2.y());
            putF(kTri_n2 + 2, td.n2.z());
            putF(kTri_uv0 + 0, td.uv0.u);
            putF(kTri_uv0 + 1, td.uv0.v);
            putF(kTri_uv1 + 0, td.uv1.u);
            putF(kTri_uv1 + 1, td.uv1.v);
            putF(kTri_uv2 + 0, td.uv2.u);
            putF(kTri_uv2 + 1, td.uv2.v);
            putU(kTri_matID, td.matID);
            putU(kTri_lightID, uint32_t(td.lightID));
            putU(kTri_medFront, td.mediumFrontID);
            putU(kTri_medBack, td.mediumBackID);
        }
}

// Create a triangle geometry from a mesh and attach it to `scene` at
// `geomID`. Empty meshes are skipped. Returns true when attached.
bool
AttachTriangleMesh(RTCDevice device, RTCScene scene, const MeshDesc &m,
                   unsigned geomID)
{
    const size_t n = m.tris.size();
    if (n == 0)
        return false;

    RTCGeometry geom = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
    // Triangle i references verts[3i..3i+2], so the vertex buffer holds 3n vertices.
    float *verts = static_cast<float *>(rtcSetNewGeometryBuffer(
        geom, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, 3 * sizeof(float),
        3 * n));
    unsigned *tris = static_cast<unsigned *>(rtcSetNewGeometryBuffer(
        geom, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3,
        3 * sizeof(unsigned), n));
    for (size_t i = 0; i < n; ++i)
        {
            const TriangleDesc &td = m.tris[i];
            float *v = verts + 9 * i;
            v[0] = td.v0.x();
            v[1] = td.v0.y();
            v[2] = td.v0.z();
            v[3] = td.v1.x();
            v[4] = td.v1.y();
            v[5] = td.v1.z();
            v[6] = td.v2.x();
            v[7] = td.v2.y();
            v[8] = td.v2.z();
            tris[3 * i + 0] = static_cast<unsigned>(3 * i + 0);
            tris[3 * i + 1] = static_cast<unsigned>(3 * i + 1);
            tris[3 * i + 2] = static_cast<unsigned>(3 * i + 2);
        }
    rtcSetGeometryMask(geom, m.tris[0].groupMask);
    rtcSetGeometryBuildQuality(geom, RTC_BUILD_QUALITY_HIGH);
    rtcCommitGeometry(geom);
    rtcAttachGeometryByID(scene, geom, geomID);
    rtcReleaseGeometry(geom); // scene retains it
    return true;
}
} // namespace

void
EmbreeScene::Build(SceneDescription &desc)
{
    BuildFromMeshes(desc.meshes);
}

void
EmbreeScene::BuildFromMeshes(const std::vector<MeshDesc> &meshes)
{
    // No prototypes or instances!
    GeomXformTable geomXforms, liftXforms;
    BuildPlaced(meshes, {}, {}, geomXforms, liftXforms, geomToBase);
}

void
EmbreeScene::BuildPlaced(const std::vector<MeshDesc> &meshes,
                         const std::vector<std::vector<MeshDesc>> &protoMeshes,
                         const std::vector<InstanceDesc> &instances,
                         GeomXformTable &geomXforms, GeomXformTable &liftXforms,
                         std::vector<std::uint32_t> &geomToBaseOut)
{
    // Release any prior scene/children so rebuilds do not leak.
    if (scene_)
        {
            rtcReleaseScene(scene_);
            scene_ = nullptr;
        }
    for (RTCScene c : childScenes_)
        if (c)
            rtcReleaseScene(c);
    childScenes_.clear();
    bound_ = BBox();

    device_ = AcquireDevice();
    scene_ = rtcNewScene(device_);

    staticMeshCount_ = static_cast<std::uint32_t>(meshes.size());
    instances_ = instances;
    hasInstances_ = !instances_.empty();

    // One slot per static mesh, plus one per (site, prototype shape).
    std::size_t placementCount = meshes.size();
    for (const InstanceDesc &inst : instances_)
        {
            const std::size_t p = inst.prototype;
            const std::size_t n
                = (p < protoMeshes.size()) ? protoMeshes[p].size() : 0u;
            placementCount += n;
        }

    // All static meshes, then each prototype's shapes once.
    triCount_ = 0;
    for (const MeshDesc &m : meshes)
        triCount_ += m.tris.size();
    for (const auto &proto : protoMeshes)
        for (const MeshDesc &m : proto)
            triCount_ += m.tris.size();
    triRecords.assign(size_t(triCount_) * TRI_WORDS, 0u);

    // Build the placement table locally.
    std::vector<std::uint32_t> &g2b = geomToBase;
    g2b.assign(placementCount, 0u);
    placementMat_.assign(placementCount, kNoOverride);
    instBase_.assign(instances_.size(), 0u);

    std::uint32_t base = 0;

    // Record base and Embree geometry at geomID == mesh index.
    for (size_t mi = 0; mi < meshes.size(); ++mi)
        {
            const MeshDesc &m = meshes[mi];
            g2b[mi] = base;
            if (!m.tris.empty())
                {
                    AppendMeshRecords(triRecords, m, base);
                    bound_ = Union(bound_, m.bound);
                    AttachTriangleMesh(device_, scene_, m,
                                       static_cast<unsigned>(mi));
                    base += static_cast<std::uint32_t>(m.tris.size());
                }
        }

    // Shared records written in prototype space.
    std::vector<std::uint32_t> protoBase(protoMeshes.size(), 0u);
    std::vector<std::size_t> protoShapeCount(protoMeshes.size(), 0u);
    for (std::size_t p = 0; p < protoMeshes.size(); ++p)
        {
            protoBase[p] = base;
            protoShapeCount[p] = protoMeshes[p].size();
            for (const MeshDesc &m : protoMeshes[p])
                {
                    if (!m.tris.empty())
                        {
                            AppendMeshRecords(triRecords, m, base);
                            base += static_cast<std::uint32_t>(m.tris.size());
                        }
                }
        }

    // Child scene per prototype shape j attached with ID j.
    childScenes_.assign(protoMeshes.size(), nullptr);
    for (std::size_t p = 0; p < protoMeshes.size(); ++p)
        {
            RTCScene child = rtcNewScene(device_);
            for (std::size_t j = 0; j < protoMeshes[p].size(); ++j)
                AttachTriangleMesh(device_, child, protoMeshes[p][j],
                                   static_cast<unsigned>(j));
            rtcCommitScene(child);
            childScenes_[p] = child;
        }

    // One Embree instance per site at top-level ID S + i.
    std::uint32_t P = staticMeshCount_;
    for (std::size_t i = 0; i < instances_.size(); ++i)
        {
            const InstanceDesc &inst = instances_[i];
            const std::size_t p = inst.prototype;
            const std::size_t n
                = (p < protoShapeCount.size()) ? protoShapeCount[p] : 0u;
            instBase_[i] = P;
            for (std::size_t j = 0; j < n; ++j)
                g2b[P + j]
                    = protoBase[p]
                      + [&]
                        {
                            std::uint32_t off = 0;
                            for (std::size_t k = 0; k < j; ++k)
                                off += static_cast<std::uint32_t>(
                                    protoMeshes[p][k].tris.size());
                            return off;
                        }();
            P += static_cast<std::uint32_t>(n);

            RTCScene child = (p < childScenes_.size()) ? childScenes_[p]
                                                        : nullptr;
            if (!child)
                continue;
            RTCGeometry g = rtcNewGeometry(device_, RTC_GEOMETRY_TYPE_INSTANCE);
            rtcSetGeometryInstancedScene(g, child);
            rtcSetGeometryTransform(g, 0, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR,
                                    &inst.toWorld.matrix);
            rtcSetGeometryMask(g, 0xFFFFFFFFu);
            rtcCommitGeometry(g);
            rtcAttachGeometryByID(scene_, g,
                                  staticMeshCount_ + static_cast<unsigned>(i));
            rtcReleaseGeometry(g);
        }

    rtcCommitScene(scene_);

    // With instances, union in the committed scene bounds.
    if (hasInstances_ && triCount_ > 0)
        {
            RTCBounds b;
            rtcGetSceneBounds(scene_, &b);
            bound_ = Union(bound_,
                           BBox(Point3f(b.lower_x, b.lower_y, b.lower_z),
                                Point3f(b.upper_x, b.upper_y, b.upper_z)));
        }

    // Fill the placement tables owned by Scene (local-texture xforms) and
    // EmbreeScene (hit lift).
    geomXforms.Resize(placementCount);
    liftXforms.Resize(placementCount);
    for (size_t mi = 0; mi < meshes.size(); ++mi)
        {
            geomXforms.Set(mi, Transform());
            liftXforms.Set(mi, Transform());
        }
    P = staticMeshCount_;
    for (std::size_t i = 0; i < instances_.size(); ++i)
        {
            const InstanceDesc &inst = instances_[i];
            const std::size_t p = inst.prototype;
            const std::size_t n
                = (p < protoMeshes.size()) ? protoMeshes[p].size() : 0u;
            for (std::size_t j = 0; j < n; ++j)
                {
                    // Local texture xform site * declaration CTM.
                    const Transform &shapeToWorld
                        = protoMeshes[p][j].toWorld;
                    geomXforms.Set(P + j, inst.toWorld * shapeToWorld);
                    liftXforms.Set(P + j, inst.toWorld);
                }
            P += static_cast<std::uint32_t>(n);
        }
    liftXforms_ = std::move(liftXforms);
    geomToBaseOut = g2b;
}

// ---------------------------------------------------------------------------
// Packet staging helpers
// ---------------------------------------------------------------------------

namespace
{

void
IntersectPacket(const RTCScene scene, RayP &ray, HitP &hit, Coherent hint,
                std::uint32_t S, const std::vector<std::uint32_t> &instBase,
                bool hasInstances, UInt32P *outGeomID = nullptr,
                MaskP *outIsInst = nullptr)
{
    alignas(64) int valid[PACKET_WIDTH];
    enoki::store(valid, enoki::select(ray.alive, Int32P(-1), Int32P(0)));

    RTCRayQueryContext ctx;
    rtcInitRayQueryContext(&ctx);
    RTCIntersectArguments args;
    rtcInitIntersectArguments(&args);
    args.context = &ctx;
    args.flags = (hint == Coherent::Yes) ? RTC_RAY_QUERY_FLAG_COHERENT
                                         : RTC_RAY_QUERY_FLAG_INCOHERENT;

#if defined(__AVX512F__)
    using RH = RTCRayHit16;
#else
    using RH = RTCRayHit8;
#endif
    RH rh{}; // miss lanes get well-defined Ng/u/v
    enoki::store(rh.ray.org_x, ray.o.x());
    enoki::store(rh.ray.org_y, ray.o.y());
    enoki::store(rh.ray.org_z, ray.o.z());
    enoki::store(rh.ray.tnear, ray.mint);
    enoki::store(rh.ray.dir_x, ray.d.x());
    enoki::store(rh.ray.dir_y, ray.d.y());
    enoki::store(rh.ray.dir_z, ray.d.z());
    enoki::store(rh.ray.time, ray.time);
    enoki::store(rh.ray.tfar, ray.maxt);
    enoki::store(rh.ray.mask, ray.mask);
    enoki::store(rh.ray.id, UInt32P(0));
    enoki::store(rh.ray.flags, UInt32P(0));
    for (size_t l = 0; l < PACKET_WIDTH; ++l)
        {
            rh.hit.geomID[l] = RTC_INVALID_GEOMETRY_ID;
            // Without priming, RH{} leaves miss lanes at instID == 0, which
            // would alias instance site 0.
            rh.hit.instID[0][l] = RTC_INVALID_GEOMETRY_ID;
        }

#if defined(__AVX512F__)
    rtcIntersect16(valid, scene, &rh, &args);
#else
    rtcIntersect8(valid, scene, &rh, &args);
#endif

    FloatP t;
    UInt32P geomID, primID;
    FloatP b1, b2;
    Normal3fP ngeo;
    t = enoki::load<FloatP>(rh.ray.tfar);
    geomID = enoki::load<UInt32P>(rh.hit.geomID);
    primID = enoki::load<UInt32P>(rh.hit.primID);
    b1 = enoki::load<FloatP>(rh.hit.u);
    b2 = enoki::load<FloatP>(rh.hit.v);
    ngeo = Normal3fP(enoki::load<FloatP>(rh.hit.Ng_x),
                     enoki::load<FloatP>(rh.hit.Ng_y),
                     enoki::load<FloatP>(rh.hit.Ng_z));

    // Miss lanes have Ng==0.
    const FloatP ng2 = fmadd(ngeo.x(), ngeo.x(),
                             fmadd(ngeo.y(), ngeo.y(), ngeo.z() * ngeo.z()));
    const FloatP ngInv = select(ng2 > FloatP(0.f), rsqrt(ng2), FloatP(0.f));
    ngeo = Normal3fP(ngeo.x() * ngInv, ngeo.y() * ngInv, ngeo.z() * ngInv);

    // Hit via the primed geomID.
    hit.hit = ray.alive && neq(geomID, UInt32P(RTC_INVALID_GEOMETRY_ID));
    const FloatP newT = select(hit.hit, t, ray.maxt);
    // Dead lanes are left untouched.
    hit.t = select(ray.alive, newT, hit.t);
    hit.primID = primID;
    hit.b1 = b1;
    hit.b2 = b2;
    hit.ngeo = ngeo;
    ray.maxt = select(ray.alive, newT, ray.maxt);

    // Collapse (instID[0], child geomID) into the placement index.
    MaskP isInst(false);
    UInt32P collapsed = geomID;
    if (hasInstances)
        {
            const UInt32P instID = enoki::load<UInt32P>(rh.hit.instID[0]);
            isInst = hit.hit && neq(instID, UInt32P(RTC_INVALID_GEOMETRY_ID));
            const UInt32P base = enoki::gather<UInt32P>(
                instBase.data(),
                enoki::reinterpret_array<Int32P>(instID - UInt32P(S)), isInst);
            collapsed = select(isInst, base + geomID, geomID);
        }
    hit.geomID = collapsed;
    if (outGeomID)
        *outGeomID = collapsed;
    if (outIsInst)
        *outIsInst = isInst;
}

MaskP
OccludedPacket(const RTCScene scene, const RayP &ray, MaskP active,
               Coherent hint)
{
    alignas(64) int valid[PACKET_WIDTH];
    enoki::store(valid, enoki::select(active, Int32P(-1), Int32P(0)));

    RTCRayQueryContext ctx;
    rtcInitRayQueryContext(&ctx);
    RTCOccludedArguments args;
    rtcInitOccludedArguments(&args);
    args.context = &ctx;
    args.flags = (hint == Coherent::Yes) ? RTC_RAY_QUERY_FLAG_COHERENT
                                         : RTC_RAY_QUERY_FLAG_INCOHERENT;

#if defined(__AVX512F__)
    using R = RTCRay16;
#else
    using R = RTCRay8;
#endif
    R r;
    enoki::store(r.org_x, ray.o.x());
    enoki::store(r.org_y, ray.o.y());
    enoki::store(r.org_z, ray.o.z());
    enoki::store(r.tnear, ray.mint);
    enoki::store(r.dir_x, ray.d.x());
    enoki::store(r.dir_y, ray.d.y());
    enoki::store(r.dir_z, ray.d.z());
    enoki::store(r.time, ray.time);
    enoki::store(r.tfar, ray.maxt);
    enoki::store(r.mask, ray.mask);
    enoki::store(r.id, UInt32P(0));
    enoki::store(r.flags, UInt32P(0));

#if defined(__AVX512F__)
    rtcOccluded16(valid, scene, &r, &args);
#else
    rtcOccluded8(valid, scene, &r, &args);
#endif

    // Occluded where tfar changed from maxt.
    return active && neq(enoki::load<FloatP>(r.tfar), ray.maxt);
}

} // namespace

// ---------------------------------------------------------------------------
// Intersect
// ---------------------------------------------------------------------------

void
EmbreeScene::Intersect(RayP &ray, HitP &hit, Coherent hint) const
{
    if (!scene_ || none(ray.alive))
        return;

    UInt32P collapsed;
    MaskP isInst(false);
    IntersectPacket(scene_, ray, hit, hint, staticMeshCount_, instBase_,
                    hasInstances_, &collapsed, &isInst);
    ShadeHit(hit, isInst);
}

// ---------------------------------------------------------------------------
// Occluded
// ---------------------------------------------------------------------------

MaskP
EmbreeScene::Occluded(const RayP &ray, MaskP active, Coherent hint) const
{
    if (!scene_ || none(active))
        return MaskP(false);

    return OccludedPacket(scene_, ray, active, hint);
}

// ---------------------------------------------------------------------------
// ShadeHit
// ---------------------------------------------------------------------------

namespace
{
// Shading math shared by the transposed and gather load path.
// Interpolate and (for instanced lanes) lift a hit to world space.
template <typename GetF, typename GetU>
void
ShadeFromFields(HitP &hit, GetF F, GetU U, MaskP isInst,
                const GeomXformTable &lift,
                const std::vector<std::uint32_t> &placementMat)
{
    const FloatP b0 = FloatP(1.f) - hit.b1 - hit.b2;

    // Position: p = b0*v0 + b1*v1 + b2*v2.
    const FloatP v0x_ = F(kTri_v0 + 0), v0y_ = F(kTri_v0 + 1),
                 v0z_ = F(kTri_v0 + 2);
    const FloatP v1x_ = F(kTri_v1 + 0), v1y_ = F(kTri_v1 + 1),
                 v1z_ = F(kTri_v1 + 2);
    const FloatP v2x_ = F(kTri_v2 + 0), v2y_ = F(kTri_v2 + 1),
                 v2z_ = F(kTri_v2 + 2);
    Point3fP p(fmadd(b0, v0x_, fmadd(hit.b1, v1x_, hit.b2 * v2x_)),
               fmadd(b0, v0y_, fmadd(hit.b1, v1y_, hit.b2 * v2y_)),
               fmadd(b0, v0z_, fmadd(hit.b1, v1z_, hit.b2 * v2z_)));

    // Interpolated vertex normal (pre-lift).
    const FloatP n0x_ = F(kTri_n0 + 0), n0y_ = F(kTri_n0 + 1),
                 n0z_ = F(kTri_n0 + 2);
    const FloatP n1x_ = F(kTri_n1 + 0), n1y_ = F(kTri_n1 + 1),
                 n1z_ = F(kTri_n1 + 2);
    const FloatP n2x_ = F(kTri_n2 + 0), n2y_ = F(kTri_n2 + 1),
                 n2z_ = F(kTri_n2 + 2);
    Normal3fP n(fmadd(b0, n0x_, fmadd(hit.b1, n1x_, hit.b2 * n2x_)),
                fmadd(b0, n0y_, fmadd(hit.b1, n1y_, hit.b2 * n2y_)),
                fmadd(b0, n0z_, fmadd(hit.b1, n1z_, hit.b2 * n2z_)));

    // UV interpolation (invariant under the affine lift).
    const FloatP u0_ = F(kTri_uv0 + 0), v0_ = F(kTri_uv0 + 1);
    const FloatP u1_ = F(kTri_uv1 + 0), v1_ = F(kTri_uv1 + 1);
    const FloatP u2_ = F(kTri_uv2 + 0), v2_ = F(kTri_uv2 + 1);
    hit.uv = Point2fP(fmadd(b0, u0_, fmadd(hit.b1, u1_, hit.b2 * u2_)),
                      fmadd(b0, v0_, fmadd(hit.b1, v1_, hit.b2 * v2_)));

    // UV gradient solve for the shading frame (pre-lift).
    const Vector3fP dp1(v0x_ - v2x_, v0y_ - v2y_, v0z_ - v2z_);
    const Vector3fP dp2(v1x_ - v2x_, v1y_ - v2y_, v1z_ - v2z_);
    const FloatP du1 = u0_ - u2_, du2 = u1_ - u2_;
    const FloatP dv1 = v0_ - v2_, dv2 = v1_ - v2_;
    const FloatP det = du1 * dv2 - dv1 * du2;
    const MaskP nonDet = neq(det, FloatP(0.f));
    const FloatP invdet = select(nonDet, FloatP(1.f) / det, FloatP(0.f));
    Vector3fP dpdu = (dp1 * dv2 - dp2 * dv1) * invdet;
    Vector3fP dpdv = (dp2 * du1 - dp1 * du2) * invdet;

    // Order matters: ngeo first, then p, n, dpdu/dpdv.
    if (any(isInst))
        {
            const UInt32P slot = hit.geomID + UInt32P(1u);
            hit.ngeo = lift.LiftNormal(slot, hit.ngeo, isInst);
            {
                const Normal3fP &ng = hit.ngeo;
                const FloatP l
                    = rsqrt(fmadd(ng.x(), ng.x(),
                                  fmadd(ng.y(), ng.y(), ng.z() * ng.z())));
                hit.ngeo = Normal3fP(ng.x() * l, ng.y() * l, ng.z() * l);
            }
            p = lift.LiftPoint(slot, p, isInst);
            n = lift.LiftNormal(slot, n, isInst);
            dpdu = lift.LiftVector(slot, dpdu, isInst);
            dpdv = lift.LiftVector(slot, dpdv, isInst);
        }
    hit.p = p;

    // Normalize the (lifted) interpolated normal.
    const FloatP sn2 = squared_norm(n);
    const Normal3fP nhat(n * rsqrt(sn2));
    hit.sh_n = select(sn2 > FloatP(0.f), nhat, hit.ngeo);

    // Degenerate-UV fallback built from the world geometric normal.
    const auto fallback
        = coordinate_system(Vector3fP(hit.ngeo.x(), hit.ngeo.y(),
                                      hit.ngeo.z()));
    enoki::masked(dpdu, !nonDet) = fallback.first;
    enoki::masked(dpdv, !nonDet) = fallback.second;
    hit.dp_du = dpdu;
    hit.dp_dv = dpdv;

    // BSDF anisotropy frame on the interpolated shading normal where
    // sn = normalize(dpdu projected off n), tn = cross(n, sn).
    const Vector3fP nvec(hit.sh_n.x(), hit.sh_n.y(), hit.sh_n.z());
    const Vector3fP proj = dpdu - nvec * dot(dpdu, nvec);
    const FloatP proj2 = dot(proj, proj);
    const auto nBasis = coordinate_system(nvec);
    Vector3fP sn
        = select(proj2 > EPS_RAY * EPS_RAY,
                 proj * rsqrt(max(proj2, FloatP(EPS_DENOM))), nBasis.first);
    hit.dp_ds = sn;
    hit.dp_dt = enoki::cross(nvec, sn);

    hit.matID = U(kTri_matID);
    hit.lightID = U(kTri_lightID);
    hit.mediumFrontID = U(kTri_medFront);
    hit.mediumBackID = U(kTri_medBack);

    // Site material override per-placement.
    if (any(isInst) && !placementMat.empty())
        {
            const UInt32P ovr
                = enoki::gather<UInt32P>(placementMat.data(),
                                         enoki::reinterpret_array<Int32P>(
                                             hit.geomID),
                                         isInst);
            enoki::masked(hit.matID, isInst && neq(ovr, UInt32P(kNoOverride)))
                = ovr;
        }
}
} // namespace

void
EmbreeScene::ShadeHit(HitP &hit, MaskP isInst) const
{
    const MaskP active = hit.hit;
    if (none(active))
        return;

    // Global triangle index per lane.
    const Int32P gidx
        = enoki::gather<Int32P>(geomToBase.data(),
                                enoki::reinterpret_array<Int32P>(hit.geomID),
                                active)
          + enoki::reinterpret_array<Int32P>(hit.primID);

#if defined(__AVX512F__) || defined(__AVX2__)
    // Lane record indices.
    alignas(64) std::uint32_t recA[SimdLanes];
    enoki::store_unaligned(
        recA, enoki::select(active, enoki::reinterpret_array<UInt32P>(gidx),
                            UInt32P(0u)));
    const unsigned laneBits = LaneBits(active);
    alignas(64) SimdVec f[TRI_WORDS];
    LoadRecords<TRI_WORDS>(f, triRecords.data(), recA, laneBits);
    ShadeFromFields(
        hit, [&](std::uint32_t w) { return FloatP(f[w]); },
        [&](std::uint32_t w) { return UInt32P(RecBits(f[w])); }, isInst,
        liftXforms_, placementMat_);
#else
    ShadeHit_gather(hit, isInst);
#endif
}

// The expensive scatter/gather version for reference.
void
EmbreeScene::ShadeHit_gather(HitP &hit, MaskP isInst) const
{
    const MaskP active = hit.hit;
    if (none(active))
        return;

    const Int32P gidx
        = enoki::gather<Int32P>(geomToBase.data(),
                                enoki::reinterpret_array<Int32P>(hit.geomID),
                                active)
          + enoki::reinterpret_array<Int32P>(hit.primID);
    const Int32P base = gidx * Int32P(TRI_WORDS);

    ShadeFromFields(
        hit,
        [&](std::uint32_t w)
            {
                return enoki::gather<FloatP>(
                    reinterpret_cast<const float *>(triRecords.data()),
                    base + Int32P(w), active);
            },
        [&](std::uint32_t w)
            {
                return enoki::gather<UInt32P>(triRecords.data(),
                                              base + Int32P(w), active);
            },
        isInst, liftXforms_, placementMat_);
}

namespace
{
// Resolve the medium on the origin side of the first interface
// crossed by a ray from p along unit dir.
bool
CastMedium(const RTCScene scene, const Point3f &p, const Vector3f &dir,
           const std::vector<std::uint32_t> &base, const std::uint32_t *recs,
           std::uint32_t S, const std::vector<std::uint32_t> &instBase,
           bool hasInstances, const GeomXformTable &lift, std::uint32_t *out)
{
    float tcur = 0.f;
    for (int hop = 0; hop < 16; ++hop)
        {
            RTCRayHit rh{};
            rh.ray.org_x = p.x();
            rh.ray.org_y = p.y();
            rh.ray.org_z = p.z();
            rh.ray.dir_x = dir.x();
            rh.ray.dir_y = dir.y();
            rh.ray.dir_z = dir.z();
            rh.ray.tnear = tcur + EPS_RAY;
            rh.ray.tfar = INF_F;
            rh.ray.time = 0.f;
            rh.ray.mask = 0xFFFFFFFFu;
            rh.ray.flags = 0;
            rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            rh.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;

            RTCIntersectArguments args;
            rtcInitIntersectArguments(&args);
            args.flags = RTC_RAY_QUERY_FLAG_INCOHERENT;
            rtcIntersect1(scene, &rh, &args);

            if (rh.hit.geomID == RTC_INVALID_GEOMETRY_ID)
                return false; // escaped: no boundary this direction

            // Collapse to the placement index P.
            std::uint32_t P = rh.hit.geomID;
            bool isInst = false;
            if (hasInstances && rh.hit.instID[0] != RTC_INVALID_GEOMETRY_ID)
                {
                    P = instBase[rh.hit.instID[0] - S] + rh.hit.geomID;
                    isInst = true;
                }

            const std::size_t g = base[P] + rh.hit.primID;
            const std::uint32_t *rec = recs + g * TRI_WORDS;
            const std::uint32_t f = rec[kTri_medFront], b = rec[kTri_medBack];
            if (f == b)
                {
                    // Non-boundary triangle (emitter, wall).
                    tcur = rh.ray.tfar;
                    continue;
                }

            // Embree returns Ng in object space for instanced hits.
            float ngx = rh.hit.Ng_x, ngy = rh.hit.Ng_y, ngz = rh.hit.Ng_z;
            if (isInst)
                {
                    const Normal3fP nl = lift.LiftNormal(
                        UInt32P(P + 1u),
                        Normal3fP(Normal3f(ngx, ngy, ngz)), MaskP(true));
                    ngx = nl.x()[0];
                    ngy = nl.y()[0];
                    ngz = nl.z()[0];
                }
            const float dnd
                = dir.x() * ngx + dir.y() * ngy + dir.z() * ngz;
            // dot(d, ng) > 0: ray leaves through the back side, so p sits
            // on the back half space.
            *out = (dnd > 0.f) ? b : f;
            return true;
        }
    std::cerr << "[lux2 MediumIDAt] boundary skip limit reached at (" << p.x()
              << ", " << p.y() << ", " << p.z() << "); treating as outside\n";
    return false;
}
} // namespace

std::uint32_t
EmbreeScene::MediumIDAt(const Point3f &p) const
{
    if (!scene_)
        return LUX2_MEDIUM_CLEAR;

    const Vector3f dirs[6]
        = { Vector3f(1.f, 0.f, 0.f), Vector3f(-1.f, 0.f, 0.f),
            Vector3f(0.f, 1.f, 0.f), Vector3f(0.f, -1.f, 0.f),
            Vector3f(0.f, 0.f, 1.f), Vector3f(0.f, 0.f, -1.f) };

    std::uint32_t vote[2] = { LUX2_MEDIUM_CLEAR, LUX2_MEDIUM_CLEAR };
    int votes[2] = { 0, 0 };
    for (int i = 0; i < 6; ++i)
        {
            std::uint32_t med = LUX2_MEDIUM_CLEAR;
            if (!CastMedium(scene_, p, dirs[i], geomToBase, triRecords.data(),
                            staticMeshCount_, instBase_, hasInstances_,
                            liftXforms_, &med))
                med = LUX2_MEDIUM_CLEAR;

            if (votes[0] == 0 || med == vote[0])
                {
                    vote[0] = med;
                    votes[0]++;
                }
            else if (votes[1] == 0 || med == vote[1])
                {
                    vote[1] = med;
                    votes[1]++;
                }
            // A third distinct id is impossible for a point.
        }

    const std::uint32_t win = (votes[0] >= votes[1]) ? vote[0] : vote[1];
    if (vote[0] != vote[1] && votes[0] == votes[1])
        {
            std::cerr << "[lux2 MediumIDAt] split medium vote at (" << p.x()
                      << ", " << p.y() << ", " << p.z()
                      << ") - leaky or overlapping volume boundary\n";
        }
    return win;
}

} // namespace lux2
