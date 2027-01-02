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

#include "core/context2.h"

#include "core/displaytimer.h"
#include "core/film.h"
#include "core/sampler.h"
#include "core/threadpool.h"
#include "renderers/grouppass.h"

#include <chrono>
#include <optional>

namespace lux2
{

Context2 *Context2::s_active = nullptr;

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
void
Context2::Init()
{
    state_ = LUX2_STATE_OPTIONS_BLOCK;
    desc_ = SceneDescription();
    xform_ = TransformStack();
    gs_.clear();
    gs_.emplace_back();
    shapeNo_ = 0;
    inPrototype_ = false;
    protoIndex_ = 0;
    aborted_.store(false);
    terminated_.store(false);
}

void
Context2::Cleanup()
{
    // Stop rendering. Abort the coordinator first so its render thread
    // unblocks before we join it.
    aborted_.store(true);
    terminated_.store(true);
    if (session_)
        session_->Abort();
    else if (scene_)
        scene_->GetRenderer().Terminate();
    JoinRenderThread();

    // Destroy the statistics object.
    stats_.reset();
    registry_.Clear();
    session_.reset();
    scene_.reset();
    gs_.clear();
    desc_ = SceneDescription();
    state_ = LUX2_STATE_UNINITIALIZED;
}

bool
Context2::RequireWorld(const char *what)
{
    if (state_ != LUX2_STATE_WORLD_BLOCK)
        {
            LOG(LUX_ERROR, LUX_NOTPRIMS)
                << what << " must be called between WorldBegin and WorldEnd";
            return false;
        }
    return true;
}

bool
Context2::RequireOptions(const char *what)
{
    if (state_ != LUX2_STATE_OPTIONS_BLOCK)
        {
            LOG(LUX_ERROR, LUX_NOTOPTIONS)
                << what << " must be called before WorldBegin";
            return false;
        }
    return true;
}

bool
Context2::RequireInitialized(const char *what)
{
    if (state_ == LUX2_STATE_UNINITIALIZED || state_ == LUX2_STATE_PARSE_FAIL)
        {
            LOG(LUX_ERROR, LUX_NOTSTARTED)
                << what << " called on an uninitialized context";
            return false;
        }
    return true;
}

// ---------------------------------------------------------------------------
// Options block statements
// ---------------------------------------------------------------------------
void
Context2::Renderer(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("Renderer"))
        return;
    desc_.rendererName = name;
    desc_.rendererParams = params;
}

void
Context2::Sampler(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("Sampler"))
        return;
    desc_.samplerName = name;
    desc_.samplerParams = params;
}

void
Context2::Accelerator(const std::string &name, const ParamSet &params)
{
    // We always use Embree.
    (void)name;
    (void)params;
}

void
Context2::Film(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("Film"))
        return;
    desc_.filmName = name;
    desc_.filmParams = params;
}

void
Context2::PixelFilter(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("PixelFilter"))
        return;
    desc_.filterName = name;
    desc_.filterParams = params;
}

void
Context2::Camera(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("Camera"))
        return;
    desc_.cameraName = name;
    desc_.cameraParams = params;
    desc_.cameraTransform = xform_.current();
}

void
Context2::SurfaceIntegrator(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("SurfaceIntegrator"))
        return;
    desc_.surfIntName = name;
    desc_.surfIntParams = params;
}

void
Context2::VolumeIntegrator(const std::string &name, const ParamSet &params)
{
    if (!RequireOptions("VolumeIntegrator"))
        return;
    desc_.volIntName = name;
    desc_.volIntParams = params;
}

// ---------------------------------------------------------------------------
// World block statements
// ---------------------------------------------------------------------------
void
Context2::Material(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("Material"))
        return;
    MaterialBinding b;
    b.isNamed = false;
    b.pluginName = name;
    b.params = params;
    gs().material = b;
}

void
Context2::MakeNamedMaterial(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("MakeNamedMaterial"))
        return;
    if (gs().namedMaterials.find(name) == gs().namedMaterials.end()
        && desc_.namedMaterials.find(name) == desc_.namedMaterials.end())
        {
            // First definition in this scope.
            desc_.namedMaterials[name] = params;
        }
    else
        {
            LOG(LUX_WARNING, LUX_NOERROR)
                << "Named material '" << name << "' being redefined";
        }
    gs().namedMaterials[name] = params;
}

void
Context2::NamedMaterial(const std::string &name)
{
    if (!RequireWorld("NamedMaterial"))
        return;
    if (gs().namedMaterials.find(name) == gs().namedMaterials.end()
        && desc_.namedMaterials.find(name) == desc_.namedMaterials.end())
        {
            LOG(LUX_ERROR, LUX_BADHANDLE)
                << "Named material '" << name << "' unknown";
            return;
        }
    MaterialBinding b;
    b.isNamed = true;
    b.namedRef = name;
    gs().material = b;
}

void
Context2::Texture(const std::string &texName, const std::string &texType,
                  const std::string &pluginName, const ParamSet &params)
{
    if (!RequireWorld("Texture"))
        return;
    TextureDesc d{ texType, pluginName, params, xform_.current() };
    desc_.textures[texName] = d;
    if (texType == "float")
        gs().floatTextures[texName] = d;
    else if (texType == "color")
        gs().colorTextures[texName] = d;
    else if (texType == "fresnel")
        gs().fresnelTextures[texName] = d;
    else
        LOG(LUX_ERROR, LUX_SYNTAX)
            << "Unknown texture type '" << texType << "'";
}

void
Context2::LightSource(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("LightSource"))
        return;
    if (inPrototype_)
        {
            LOG(LUX_WARNING, LUX_UNIMPLEMENT)
                << "LightSource inside ObjectBegin is not instanced; skipped";
            return;
        }
    LightDesc d;
    d.name = name;
    d.params = params;
    d.toWorld = xform_.current();
    // Undefined lights placed in default.
    d.lightGroupIndex = ResolveLightGroup();
    d.lightGroup = gs().currentLightGroup;
    desc_.lights.push_back(d);
}

void
Context2::AreaLightSource(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("AreaLightSource"))
        return;
    gs().areaLightActive = true;
    gs().areaLightName = name;
    gs().areaLightParams = params;
}

void
Context2::LightGroup(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("LightGroup"))
        return;
    (void)params;
    // Register the light group.
    bool found = false;
    for (const std::string &g : desc_.lightGroups)
        {
            if (g == name)
                {
                    found = true;
                    break;
                }
        }
    if (!found)
        desc_.lightGroups.push_back(name);
    gs().currentLightGroup = name;
}

std::uint32_t
Context2::ResolveLightGroup()
{
    // Unassigned lights placed in default.
    if (gs().currentLightGroup.empty())
        gs().currentLightGroup = "default";

    for (;;)
        {
            std::vector<std::string> &groups = desc_.lightGroups;
            for (std::size_t i = 0; i < groups.size(); ++i)
                {
                    if (gs().currentLightGroup == groups[i])
                        return static_cast<std::uint32_t>(i);
                }

            if (gs().currentLightGroup == "default")
                {
                    groups.push_back("default");
                    return static_cast<std::uint32_t>(groups.size() - 1);
                }

            LOG(LUX_ERROR, LUX_BADFILE)
                << "Undefined lightgroup '" << gs().currentLightGroup
                << "', using 'default' instead";
            // Retry resolves or creates default.
            gs().currentLightGroup = "default";
        }
}

void
Context2::Shape(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("Shape"))
        return;
    ShapeDesc d;
    d.name = name;
    d.params = params;
    d.toWorld = xform_.current();
    d.reverseOrientation = gs().reverseOrientation;
    d.material = gs().material;
    // Mesh bound volume bindings.
    d.interior = gs().interior;
    d.exterior = gs().exterior;

    if (inPrototype_ && gs().areaLightActive)
        {
            // TODO: Area lights inside a prototype.
            LOG(LUX_WARNING, LUX_UNIMPLEMENT)
                << "AreaLightSource inside ObjectBegin is not instanced; "
                   "shape kept as plain geometry";
            gs().areaLightActive = false;
        }
    if (gs().areaLightActive)
        {
            d.isAreaLight = true;
            d.areaLightName = gs().areaLightName;
            d.areaLightParams = gs().areaLightParams;
            d.lightGroupIndex = ResolveLightGroup();
            d.lightGroup = gs().currentLightGroup;
            // An area light applies to exactly one following shape.
            gs().areaLightActive = false;
        }
    if (inPrototype_)
        desc_.prototypes[protoIndex_].shapes.push_back(std::move(d));
    else
        desc_.shapes.push_back(std::move(d));
    ++shapeNo_;
}

// ---------------------------------------------------------------------------
// Attribute / transform state
// ---------------------------------------------------------------------------
void
Context2::AttributeBegin()
{
    if (!RequireWorld("AttributeBegin"))
        return;
    gs_.push_back(gs());
    // Keep xform_ paired with gs_.
    xform_.push();
}

void
Context2::AttributeEnd()
{
    if (!RequireWorld("AttributeEnd"))
        return;
    if (gs_.size() > 1)
        {
            gs_.pop_back();
            // Pop the transform pushed by the matching AttributeBegin.
            xform_.pop();
        }
    else
        LOG(LUX_ERROR, LUX_NESTING)
            << "AttributeEnd without matching AttributeBegin";
}

void
Context2::TransformBegin()
{
    if (!RequireWorld("TransformBegin"))
        return;
    xform_.push();
}

void
Context2::TransformEnd()
{
    if (!RequireWorld("TransformEnd"))
        return;
    xform_.pop();
}

void
Context2::Translate(float dx, float dy, float dz)
{
    if (!RequireInitialized("Translate"))
        return;
    xform_.postMultiply(Transform::translate(Vector3f(dx, dy, dz)));
}

void
Context2::Rotate(float angle, float ax, float ay, float az)
{
    if (!RequireInitialized("Rotate"))
        return;
    xform_.postMultiply(Transform::rotate(Vector3f(ax, ay, az), angle));
}

void
Context2::Scale(float sx, float sy, float sz)
{
    if (!RequireInitialized("Scale"))
        return;
    xform_.postMultiply(Transform::scale(Vector3f(sx, sy, sz)));
}

void
Context2::Transform(const float m[16])
{
    if (!RequireInitialized("Transform"))
        return;
    xform_.set(Transform::from_column_major(m));
}

void
Context2::ConcatTransform(const float m[16])
{
    if (!RequireInitialized("ConcatTransform"))
        return;
    xform_.postMultiply(Transform::from_column_major(m));
}

void
Context2::Identity()
{
    if (!RequireInitialized("Identity"))
        return;
    xform_.identity();
}

void
Context2::LookAt(float ex, float ey, float ez, float lx, float ly, float lz,
                 float ux, float uy, float uz)
{
    if (!RequireInitialized("LookAt"))
        return;
    xform_.postMultiply(Transform::look_at(
        Point3f(ex, ey, ez), Point3f(lx, ly, lz), Vector3f(ux, uy, uz)));
}

void
Context2::CoordinateSystem(const std::string &name)
{
    if (!RequireInitialized("CoordinateSystem"))
        return;
    xform_.nameCoordinateSystem(name);
}

void
Context2::CoordSysTransform(const std::string &name)
{
    if (!RequireInitialized("CoordSysTransform"))
        return;
    if (!xform_.useCoordinateSystem(name))
        LOG(LUX_ERROR, LUX_BADHANDLE)
            << "Named coordinate system '" << name << "' unknown";
}

void
Context2::ReverseOrientation()
{
    if (!RequireWorld("ReverseOrientation"))
        return;
    gs().reverseOrientation = !gs().reverseOrientation;
}

// ---------------------------------------------------------------------------
// World lifecycle
// ---------------------------------------------------------------------------
void
Context2::WorldBegin()
{
    if (!RequireOptions("WorldBegin"))
        return;
    state_ = LUX2_STATE_WORLD_BLOCK;
    xform_ = TransformStack();
    gs_.clear();
    gs_.emplace_back();
    shapeNo_ = 0;
    inPrototype_ = false;
    protoIndex_ = 0;
}

void
Context2::WorldEnd()
{
    if (!RequireWorld("WorldEnd"))
        return;
    if (inPrototype_)
        {
            LOG(LUX_WARNING, LUX_NESTING)
                << "WorldEnd reached inside ObjectBegin; closing prototype";
            inPrototype_ = false;
            AttributeEnd();
        }
    state_ = LUX2_STATE_OPTIONS_BLOCK;

    // Build from the parsed description.
    aborted_.store(false);
    terminated_.store(false);
    renderRound_ = 0; // first render is round 0

    // Propagate any resume film override to the committed film.
    desc_.resumeFlmOverride = resumeFlmOverride_;
    // A NUMA worker must not merge the resume .flm; only the master does.
    desc_.suppressFilmResume = suppressFilmResume_;

    // Build a coordinator with a master film. Rendering happens in spawned
    // workers.
    if (nodeCount_ > 1)
        {
            const unsigned int total = RenderThreadPool::Get().Count();
            const unsigned int perNode = total > 0 ? total / nodeCount_ : 0;
            // A fixed base seed makes --nodes N match --nodes 1; otherwise
            // pick one so all workers share it.
            uint64_t seed = baseSeed_;
            if (!hasBaseSeed_)
                seed = static_cast<uint64_t>(std::chrono::steady_clock::now()
                                                 .time_since_epoch()
                                                 .count());
            const int pinMode
                = static_cast<int>(RenderThreadPool::Get().GetPinMode());
            session_ = std::make_unique<NodeSession>(
                desc_, sceneFile_, nodeCount_, perNode, pinMode, seed);
            // Build the master film so statistics and the APIs
            // have a film before rendering starts.
            if (!session_->Prepare())
                {
                    session_.reset();
                    return;
                }
            stats_ = std::make_unique<RenderStatistics>(
                *session_->GetFilm(), RenderThreadPool::Get().Count(),
                session_->WholeFrame(), double(session_->PhotonsPerPass()));
            registry_.Insert(stats_.get());
            registry_.Insert(stats_->formattedLong.get());
            registry_.Insert(stats_->formattedShort.get());
            session_->SetStats(stats_.get());
            if (ShouldStartRenderingAfterParse())
                StartRendering();
            return;
        }

    scene_ = std::make_unique<Scene>();
    scene_->Commit(desc_);

    // Set a fixed seed for animations, debugging.
    if (hasBaseSeed_)
        scene_->GetSampler().SetBaseSeed(baseSeed_);
    else if (debugMode_ || !randomMode_)
        scene_->GetSampler().SetBaseSeed(1001);

    // Statistics reference the committed film.
    if (scene_->IsCommitted())
        {
            class SurfaceIntegrator &si = scene_->GetSurfaceIntegrator();
            stats_ = std::make_unique<RenderStatistics>(
                scene_->GetFilm(), RenderThreadPool::Get().Count(),
                si.WholeFrame(), double(si.PhotonsPerPass()));
            registry_.Insert(stats_.get());
            registry_.Insert(stats_->formattedLong.get());
            registry_.Insert(stats_->formattedShort.get());
        }

    if (ShouldStartRenderingAfterParse())
        StartRendering();
}

void
Context2::ParseEnd()
{
    state_ = LUX2_STATE_OPTIONS_BLOCK;
}

// ---------------------------------------------------------------------------
// Render orchestration
// ---------------------------------------------------------------------------
void
Context2::StartRendering()
{
    if (session_)
        {
            std::lock_guard<std::mutex> lock(threadMutex_);
            if (renderThread_.joinable())
                return;
            aborted_.store(false);
            terminated_.store(false);
            renderThread_ = std::thread([this] { session_->Run(); });
            return;
        }
    if (!scene_ || !scene_->IsCommitted())
        return;
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (renderThread_.joinable())
        return; // already running
    aborted_.store(false);
    terminated_.store(false);
    renderThread_ = std::thread([this] { RenderThreadMain(); });
}

void
Context2::RenderThreadMain()
{
    class Renderer &renderer = scene_->GetRenderer();
    class Film &film = scene_->GetFilm();

    if (stats_)
        stats_->Reset();

    // A render worker writes no files and runs no display timer.
    std::optional<DisplayTimer> timer;
    if (!workerMode_)
        {
            timer.emplace(film, stats_.get());
            timer->Start();
        }
    if (stats_)
        stats_->Start();

    // Light-group wrapper.
    RunGroupPasses(renderer, *scene_, scene_->GetSurfaceIntegrator(), &aborted_,
                   renderRound_, randomMode_);
    ++renderRound_;

    if (stats_)
        stats_->Stop();
    if (timer)
        timer->Stop();

    // Skip file output when aborted or in a worker.
    if (!aborted_.load() && !workerMode_)
        film.WriteImage(
            ImageType(IMAGE_FINAL | IMAGE_FILE_ALL | IMAGE_FRAMEBUFFER));
}

void
Context2::JoinRenderThread()
{
    std::lock_guard<std::mutex> lock(threadMutex_);
    if (renderThread_.joinable())
        renderThread_.join();
}

void
Context2::Pause()
{
    if (session_)
        session_->Pause();
    else if (scene_)
        scene_->GetRenderer().Pause();
    // Exclude paused time.
    if (stats_)
        stats_->Stop();
}

void
Context2::Resume()
{
    if (session_)
        session_->Resume();
    else if (scene_)
        scene_->GetRenderer().Resume();
    if (stats_)
        stats_->Start();
}

void
Context2::Exit()
{
    terminated_.store(true);
    if (session_)
        session_->Abort();
    else if (scene_)
        scene_->GetRenderer().Terminate();
}

void
Context2::Abort()
{
    aborted_.store(true);
    Exit();
}

void
Context2::Wait()
{
    JoinRenderThread();
}

bool
Context2::IsRendering() const
{
    if (session_)
        return session_->IsRendering();
    return scene_ && scene_->GetRenderer().IsRendering();
}

// ---------------------------------------------------------------------------
// Framebuffer forwarding
// ---------------------------------------------------------------------------
void
Context2::UpdateFramebuffer()
{
    if (session_)
        session_->UpdateFramebuffer();
    else if (scene_)
        scene_->GetFilm().UpdateFrameBuffer();
}

unsigned char *
Context2::Framebuffer()
{
    if (session_)
        return session_->Framebuffer();
    return scene_ ? scene_->GetFilm().GetFrameBuffer() : nullptr;
}

float *
Context2::FloatFramebuffer()
{
    if (session_)
        return session_->FloatFramebuffer();
    return scene_ ? scene_->GetFilm().GetFloatFrameBuffer() : nullptr;
}

float *
Context2::AlphaBuffer()
{
    if (session_)
        return session_->AlphaBuffer();
    return scene_ ? scene_->GetFilm().GetAlphaBuffer() : nullptr;
}

float *
Context2::ZBuffer()
{
    lux2::Film *film = GetActiveFilm();
    return film ? film->GetZBuffer() : nullptr;
}

// ---------------------------------------------------------------------------
// Volumes
// ---------------------------------------------------------------------------
void
Context2::Volume(const std::string &name, const ParamSet &params)
{
    if (!RequireWorld("Volume"))
        return;
    // Region volume.
    MediumDesc d;
    d.name = name;
    d.params = params;
    d.toWorld = xform_.current();
    desc_.volumeRegions.push_back(std::move(d));
}

void
Context2::MakeNamedVolume(const std::string &id, const std::string &name,
                          const ParamSet &params)
{
    if (!RequireWorld("MakeNamedVolume"))
        return;
    // The grammar passes the plugin name as a separate argument.
    if (gs().namedVolumes.find(id) == gs().namedVolumes.end()
        && desc_.namedVolumes.find(id) == desc_.namedVolumes.end())
        {
            ParamSet stored = params;
            const std::string type = name;
            stored.AddString("type", &type, 1);
            desc_.namedVolumes[id] = std::move(stored);
        }
    else
        {
            LOG(LUX_WARNING, LUX_NOERROR)
                << "Named volume '" << id << "' being redefined";
        }
    ParamSet gsStored = params;
    const std::string type = name;
    gsStored.AddString("type", &type, 1);
    gs().namedVolumes[id] = std::move(gsStored);
}

void
Context2::Exterior(const std::string &name)
{
    if (!RequireWorld("Exterior"))
        return;
    // Reference a named volume for the exterior region.
    MediumBinding b;
    if (!name.empty())
        {
            b.isNamed = true;
            b.namedRef = name;
        }
    gs().exterior = b;
}

void
Context2::Interior(const std::string &name)
{
    if (!RequireWorld("Interior"))
        return;
    MediumBinding b;
    if (!name.empty())
        {
            b.isNamed = true;
            b.namedRef = name;
        }
    gs().interior = b;
}

void
Context2::PortalShape(const std::string &name, const ParamSet &params)
{
    (void)name;
    (void)params;
    LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " PortalShape";
}

void
Context2::MotionBegin(unsigned int n, const float *times)
{
    (void)n;
    (void)times;
    LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " MotionBegin";
}

void
Context2::MotionEnd()
{
    LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " MotionEnd";
}

void
Context2::ObjectBegin(const std::string &name)
{
    if (!RequireWorld("ObjectBegin"))
        return;
    if (inPrototype_)
        {
            LOG(LUX_ERROR, LUX_NESTING)
                << "ObjectBegin called inside of instance definition";
            return;
        }
    // AttributeBegin scopes both the graphics state and the CTM.
    AttributeBegin();
    desc_.prototypes.emplace_back();
    protoIndex_ = desc_.prototypes.size() - 1;
    // A redefinition appends a new prototype and remaps the name, so earlier
    // instances keep the geometry they referenced.
    desc_.prototypeByName[name] = protoIndex_;
    inPrototype_ = true;
}

void
Context2::ObjectEnd()
{
    if (!RequireWorld("ObjectEnd"))
        return;
    if (!inPrototype_)
        {
            LOG(LUX_ERROR, LUX_NESTING)
                << "ObjectEnd called outside of instance definition";
            return;
        }
    inPrototype_ = false;
    AttributeEnd();
}

void
Context2::ObjectInstance(const std::string &name)
{
    if (!RequireWorld("ObjectInstance"))
        return;
    if (inPrototype_)
        {
            LOG(LUX_WARNING, LUX_UNIMPLEMENT)
                << "Nested ObjectInstance ('" << name
                << "') inside a prototype is unsupported; skipped";
            return;
        }
    auto it = desc_.prototypeByName.find(name);
    if (it == desc_.prototypeByName.end())
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "Unable to find instance named '" << name << "'";
            return;
        }
    if (gs().interior.valid() || gs().exterior.valid())
        LOG(LUX_WARNING, LUX_UNIMPLEMENT)
            << "Interior/Exterior on ObjectInstance '" << name
            << "' is ignored; the prototype's media are kept";
    InstanceDesc inst;
    inst.prototype = it->second;
    inst.toWorld = xform_.current();
    inst.material = gs().material;
    desc_.instances.push_back(std::move(inst));
}

} // namespace lux2
