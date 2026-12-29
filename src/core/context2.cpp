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
#include "core/numa/bind.h"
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
    void Context2::Init()
    {
        m_state = LUX2_STATE_OPTIONS_BLOCK;
        m_desc = SceneDescription();
        m_xform = TransformStack();
        m_gs.clear();
        m_gs.emplace_back();
        m_shapeNo = 0;
        m_aborted.store(false);
        m_terminated.store(false);
    }

    void Context2::Cleanup()
    {
        // Stop rendering. Abort the coordinator first so its render thread
        // unblocks before we join it.
        m_aborted.store(true);
        m_terminated.store(true);
        if (m_session)
            m_session->Abort();
        else if (m_scene)
            m_scene->GetRenderer().Terminate();
        JoinRenderThread();

        // Destroy the statistics object.
        m_stats.reset();
        m_registry.Clear();
        m_session.reset();
        m_scene.reset();
        m_gs.clear();
        m_desc = SceneDescription();
        m_state = LUX2_STATE_UNINITIALIZED;
    }

    bool Context2::RequireWorld(const char *what)
    {
        if (m_state != LUX2_STATE_WORLD_BLOCK)
        {
            LOG(LUX_ERROR, LUX_NOTPRIMS) << what << " must be called between WorldBegin and WorldEnd";
            return false;
        }
        return true;
    }

    bool Context2::RequireOptions(const char *what)
    {
        if (m_state != LUX2_STATE_OPTIONS_BLOCK)
        {
            LOG(LUX_ERROR, LUX_NOTOPTIONS) << what << " must be called before WorldBegin";
            return false;
        }
        return true;
    }

    bool Context2::RequireInitialized(const char *what)
    {
        if (m_state == LUX2_STATE_UNINITIALIZED || m_state == LUX2_STATE_PARSE_FAIL)
        {
            LOG(LUX_ERROR, LUX_NOTSTARTED) << what << " called on an uninitialized context";
            return false;
        }
        return true;
    }

    // ---------------------------------------------------------------------------
    // Options block statements
    // ---------------------------------------------------------------------------
    void Context2::Renderer(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("Renderer"))
            return;
        m_desc.rendererName = name;
        m_desc.rendererParams = params;
    }

    void Context2::Sampler(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("Sampler"))
            return;
        m_desc.samplerName = name;
        m_desc.samplerParams = params;
    }

    void Context2::Accelerator(const std::string &name, const ParamSet &params)
    {
        // We always use Embree.
        (void)name;
        (void)params;
    }

    void Context2::Film(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("Film"))
            return;
        m_desc.filmName = name;
        m_desc.filmParams = params;
    }

    void Context2::PixelFilter(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("PixelFilter"))
            return;
        m_desc.filterName = name;
        m_desc.filterParams = params;
    }

    void Context2::Camera(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("Camera"))
            return;
        m_desc.cameraName = name;
        m_desc.cameraParams = params;
        m_desc.cameraTransform = m_xform.current();
    }

    void Context2::SurfaceIntegrator(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("SurfaceIntegrator"))
            return;
        m_desc.surfIntName = name;
        m_desc.surfIntParams = params;
    }

    void Context2::VolumeIntegrator(const std::string &name, const ParamSet &params)
    {
        if (!RequireOptions("VolumeIntegrator"))
            return;
        m_desc.volIntName = name;
        m_desc.volIntParams = params;
    }

    // ---------------------------------------------------------------------------
    // World block statements
    // ---------------------------------------------------------------------------
    void Context2::Material(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("Material"))
            return;
        MaterialBinding b;
        b.isNamed = false;
        b.pluginName = name;
        b.params = params;
        gs().material = b;
    }

    void Context2::MakeNamedMaterial(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("MakeNamedMaterial"))
            return;
        if (gs().namedMaterials.find(name) == gs().namedMaterials.end() &&
            m_desc.namedMaterials.find(name) == m_desc.namedMaterials.end())
        {
            // First definition in this scope.
            m_desc.namedMaterials[name] = params;
        }
        else
        {
            LOG(LUX_WARNING, LUX_NOERROR) << "Named material '" << name << "' being redefined";
        }
        gs().namedMaterials[name] = params;
    }

    void Context2::NamedMaterial(const std::string &name)
    {
        if (!RequireWorld("NamedMaterial"))
            return;
        if (gs().namedMaterials.find(name) == gs().namedMaterials.end() &&
            m_desc.namedMaterials.find(name) == m_desc.namedMaterials.end())
        {
            LOG(LUX_ERROR, LUX_BADHANDLE) << "Named material '" << name << "' unknown";
            return;
        }
        MaterialBinding b;
        b.isNamed = true;
        b.namedRef = name;
        gs().material = b;
    }

    void Context2::Texture(const std::string &texName, const std::string &texType,
                           const std::string &pluginName, const ParamSet &params)
    {
        if (!RequireWorld("Texture"))
            return;
        TextureDesc d{texType, pluginName, params, m_xform.current()};
        m_desc.textures[texName] = d;
        if (texType == "float")
            gs().floatTextures[texName] = d;
        else if (texType == "color")
            gs().colorTextures[texName] = d;
        else if (texType == "fresnel")
            gs().fresnelTextures[texName] = d;
        else
            LOG(LUX_ERROR, LUX_SYNTAX) << "Unknown texture type '" << texType << "'";
    }

    void Context2::LightSource(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("LightSource"))
            return;
        LightDesc d;
        d.name = name;
        d.params = params;
        d.toWorld = m_xform.current();
        // Undefined lights placed in default.
        d.lightGroupIndex = ResolveLightGroup();
        d.lightGroup = gs().currentLightGroup;
        m_desc.lights.push_back(d);
    }

    void Context2::AreaLightSource(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("AreaLightSource"))
            return;
        gs().areaLightActive = true;
        gs().areaLightName = name;
        gs().areaLightParams = params;
    }

    void Context2::LightGroup(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("LightGroup"))
            return;
        (void)params;
        // Register the light group.
        bool found = false;
        for (const std::string &g : m_desc.lightGroups)
        {
            if (g == name)
            {
                found = true;
                break;
            }
        }
        if (!found)
            m_desc.lightGroups.push_back(name);
        gs().currentLightGroup = name;
    }

    std::uint32_t Context2::ResolveLightGroup()
    {
        // Unassigned lights placed in default.
        if (gs().currentLightGroup.empty())
            gs().currentLightGroup = "default";

        for (;;)
        {
            std::vector<std::string> &groups = m_desc.lightGroups;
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

    void Context2::Shape(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("Shape"))
            return;
        ShapeDesc d;
        d.name = name;
        d.params = params;
        d.toWorld = m_xform.current();
        d.reverseOrientation = gs().reverseOrientation;
        d.material = gs().material;
        // Mesh bound volume bindings.
        d.interior = gs().interior;
        d.exterior = gs().exterior;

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
        m_desc.shapes.push_back(std::move(d));
        ++m_shapeNo;
    }

    // ---------------------------------------------------------------------------
    // Attribute / transform state
    // ---------------------------------------------------------------------------
    void Context2::AttributeBegin()
    {
        if (!RequireWorld("AttributeBegin"))
            return;
        m_gs.push_back(gs());
    }

    void Context2::AttributeEnd()
    {
        if (!RequireWorld("AttributeEnd"))
            return;
        if (m_gs.size() > 1)
            m_gs.pop_back();
        else
            LOG(LUX_ERROR, LUX_NESTING) << "AttributeEnd without matching AttributeBegin";
    }

    void Context2::TransformBegin()
    {
        if (!RequireWorld("TransformBegin"))
            return;
        m_xform.push();
    }

    void Context2::TransformEnd()
    {
        if (!RequireWorld("TransformEnd"))
            return;
        m_xform.pop();
    }

    void Context2::Translate(float dx, float dy, float dz)
    {
        if (!RequireInitialized("Translate"))
            return;
        m_xform.postMultiply(Transform::translate(Vector3f(dx, dy, dz)));
    }

    void Context2::Rotate(float angle, float ax, float ay, float az)
    {
        if (!RequireInitialized("Rotate"))
            return;
        m_xform.postMultiply(Transform::rotate(Vector3f(ax, ay, az), angle));
    }

    void Context2::Scale(float sx, float sy, float sz)
    {
        if (!RequireInitialized("Scale"))
            return;
        m_xform.postMultiply(Transform::scale(Vector3f(sx, sy, sz)));
    }

    void Context2::Transform(const float m[16])
    {
        if (!RequireInitialized("Transform"))
            return;
        m_xform.set(Transform::from_column_major(m));
    }

    void Context2::ConcatTransform(const float m[16])
    {
        if (!RequireInitialized("ConcatTransform"))
            return;
        m_xform.postMultiply(Transform::from_column_major(m));
    }

    void Context2::Identity()
    {
        if (!RequireInitialized("Identity"))
            return;
        m_xform.identity();
    }

    void Context2::LookAt(float ex, float ey, float ez, float lx, float ly, float lz,
                          float ux, float uy, float uz)
    {
        if (!RequireInitialized("LookAt"))
            return;
        m_xform.postMultiply(Transform::look_at(
            Point3f(ex, ey, ez), Point3f(lx, ly, lz), Vector3f(ux, uy, uz)));
    }

    void Context2::CoordinateSystem(const std::string &name)
    {
        if (!RequireInitialized("CoordinateSystem"))
            return;
        m_xform.nameCoordinateSystem(name);
    }

    void Context2::CoordSysTransform(const std::string &name)
    {
        if (!RequireInitialized("CoordSysTransform"))
            return;
        if (!m_xform.useCoordinateSystem(name))
            LOG(LUX_ERROR, LUX_BADHANDLE) << "Named coordinate system '" << name << "' unknown";
    }

    void Context2::ReverseOrientation()
    {
        if (!RequireWorld("ReverseOrientation"))
            return;
        gs().reverseOrientation = !gs().reverseOrientation;
    }

    // ---------------------------------------------------------------------------
    // World lifecycle
    // ---------------------------------------------------------------------------
    void Context2::WorldBegin()
    {
        if (!RequireOptions("WorldBegin"))
            return;
        m_state = LUX2_STATE_WORLD_BLOCK;
        m_xform = TransformStack();
        m_gs.clear();
        m_gs.emplace_back();
        m_shapeNo = 0;
    }

    void Context2::WorldEnd()
    {
        if (!RequireWorld("WorldEnd"))
            return;
        m_state = LUX2_STATE_OPTIONS_BLOCK;

        // Build from the parsed description.
        m_aborted.store(false);
        m_terminated.store(false);
        m_renderRound = 0; // first render is round 0

        // Propagate any resume film override to the committed film.
        m_desc.resumeFlmOverride = m_resumeFlmOverride;

        // Build a coordinator with a master film. Rendering happens in spawned workers.
        if (m_nodeCount > 1)
        {
            const unsigned int total = RenderThreadPool::Get().Count();
            const unsigned int perNode =
                total > 0 ? total / m_nodeCount : 0;
            // A fixed base seed makes --nodes N match --nodes 1; otherwise
            // pick one so all workers share it.
            uint64_t seed = m_baseSeed;
            if (!m_hasBaseSeed)
                seed = static_cast<uint64_t>(
                    std::chrono::steady_clock::now()
                        .time_since_epoch()
                        .count());
            const int pinMode =
                static_cast<int>(RenderThreadPool::Get().GetPinMode());
            m_session = std::make_unique<NodeSession>(
                m_desc, m_sceneFile, m_nodeCount, perNode, pinMode, seed);
            // Build the master film so statistics and the APIs
            // have a film before rendering starts.
            if (!m_session->Prepare())
            {
                m_session.reset();
                return;
            }
            m_stats = std::make_unique<RenderStatistics>(
                *m_session->GetFilm(), RenderThreadPool::Get().Count(),
                m_session->WholeFrame(),
                double(m_session->PhotonsPerPass()));
            m_registry.Insert(m_stats.get());
            m_registry.Insert(m_stats->formattedLong.get());
            m_registry.Insert(m_stats->formattedShort.get());
            m_session->SetStats(m_stats.get());
            if (ShouldStartRenderingAfterParse())
                StartRendering();
            return;
        }

        m_scene = std::make_unique<Scene>();
        m_scene->Commit(m_desc);

        // Set a fixed seed for animations, debugging.
        if (m_hasBaseSeed)
            m_scene->GetSampler().SetBaseSeed(m_baseSeed);
        else if (m_debugMode || !m_randomMode)
            m_scene->GetSampler().SetBaseSeed(1001);

        // Statistics reference the committed film.
        if (m_scene->IsCommitted())
        {
            class SurfaceIntegrator &si = m_scene->GetSurfaceIntegrator();
            m_stats = std::make_unique<RenderStatistics>(
                m_scene->GetFilm(), RenderThreadPool::Get().Count(),
                si.WholeFrame(), double(si.PhotonsPerPass()));
            m_registry.Insert(m_stats.get());
            m_registry.Insert(m_stats->formattedLong.get());
            m_registry.Insert(m_stats->formattedShort.get());
        }

        if (ShouldStartRenderingAfterParse())
            StartRendering();
    }

    void Context2::ParseEnd()
    {
        m_state = LUX2_STATE_OPTIONS_BLOCK;
    }

    // ---------------------------------------------------------------------------
    // Render orchestration
    // ---------------------------------------------------------------------------
    void Context2::StartRendering()
    {
        if (m_session)
        {
            std::lock_guard<std::mutex> lock(m_threadMutex);
            if (m_renderThread.joinable())
                return;
            m_aborted.store(false);
            m_terminated.store(false);
            m_renderThread =
                std::thread([this] { m_session->Run(); });
            return;
        }
        if (!m_scene || !m_scene->IsCommitted())
            return;
        std::lock_guard<std::mutex> lock(m_threadMutex);
        if (m_renderThread.joinable())
            return; // already running
        m_aborted.store(false);
        m_terminated.store(false);
        m_renderThread = std::thread([this]
                                     { RenderThreadMain(); });
    }

    void Context2::RenderThreadMain()
    {
        class Renderer &renderer = m_scene->GetRenderer();
        class Film &film = m_scene->GetFilm();

        if (m_stats)
            m_stats->Reset();

        // A render worker writes no files and runs no display timer.
        std::optional<DisplayTimer> timer;
        if (!m_workerMode)
        {
            timer.emplace(film, m_stats.get());
            timer->Start();
        }
        if (m_stats)
            m_stats->Start();

        // Light-group wrapper.
        RunGroupPasses(renderer, *m_scene, m_scene->GetSurfaceIntegrator(),
                       &m_aborted, m_renderRound, m_randomMode);
        ++m_renderRound;

        if (m_stats)
            m_stats->Stop();
        if (timer)
            timer->Stop();

        // Skip file output when aborted or in a worker.
        if (!m_aborted.load() && !m_workerMode)
            film.WriteImage(ImageType(IMAGE_FINAL | IMAGE_FILE_ALL | IMAGE_FRAMEBUFFER));
    }

    void Context2::JoinRenderThread()
    {
        std::lock_guard<std::mutex> lock(m_threadMutex);
        if (m_renderThread.joinable())
            m_renderThread.join();
    }

    void Context2::Pause()
    {
        if (m_session)
            m_session->Pause();
        else if (m_scene)
            m_scene->GetRenderer().Pause();
        // Exclude paused time.
        if (m_stats)
            m_stats->Stop();
    }

    void Context2::Resume()
    {
        if (m_session)
            m_session->Resume();
        else if (m_scene)
            m_scene->GetRenderer().Resume();
        if (m_stats)
            m_stats->Start();
    }

    void Context2::Exit()
    {
        m_terminated.store(true);
        if (m_session)
            m_session->Abort();
        else if (m_scene)
            m_scene->GetRenderer().Terminate();
    }

    void Context2::Abort()
    {
        m_aborted.store(true);
        Exit();
    }

    void Context2::Wait()
    {
        JoinRenderThread();
    }

    bool Context2::IsRendering() const
    {
        if (m_session)
            return m_session->IsRendering();
        return m_scene && m_scene->GetRenderer().IsRendering();
    }

    // ---------------------------------------------------------------------------
    // Framebuffer forwarding
    // ---------------------------------------------------------------------------
    void Context2::UpdateFramebuffer()
    {
        if (m_session)
            m_session->UpdateFramebuffer();
        else if (m_scene)
            m_scene->GetFilm().UpdateFrameBuffer();
    }

    unsigned char *Context2::Framebuffer()
    {
        if (m_session)
            return m_session->Framebuffer();
        return m_scene ? m_scene->GetFilm().GetFrameBuffer() : nullptr;
    }

    float *Context2::FloatFramebuffer()
    {
        if (m_session)
            return m_session->FloatFramebuffer();
        return m_scene ? m_scene->GetFilm().GetFloatFrameBuffer() : nullptr;
    }

    float *Context2::AlphaBuffer()
    {
        if (m_session)
            return m_session->AlphaBuffer();
        return m_scene ? m_scene->GetFilm().GetAlphaBuffer() : nullptr;
    }

    float *Context2::ZBuffer()
    {
        lux2::Film *film = GetActiveFilm();
        return film ? film->GetZBuffer() : nullptr;
    }

    // ---------------------------------------------------------------------------
    // Volumes
    // ---------------------------------------------------------------------------
    void Context2::Volume(const std::string &name, const ParamSet &params)
    {
        if (!RequireWorld("Volume"))
            return;
        // Region volume.
        MediumDesc d;
        d.name = name;
        d.params = params;
        d.toWorld = m_xform.current();
        m_desc.volumeRegions.push_back(std::move(d));
    }

    void Context2::MakeNamedVolume(const std::string &id, const std::string &name,
                                   const ParamSet &params)
    {
        if (!RequireWorld("MakeNamedVolume"))
            return;
        // The grammar passes the plugin name as a separate argument.
        if (gs().namedVolumes.find(id) == gs().namedVolumes.end() &&
            m_desc.namedVolumes.find(id) == m_desc.namedVolumes.end())
        {
            ParamSet stored = params;
            const std::string type = name;
            stored.AddString("type", &type, 1);
            m_desc.namedVolumes[id] = std::move(stored);
        }
        else
        {
            LOG(LUX_WARNING, LUX_NOERROR) << "Named volume '" << id << "' being redefined";
        }
        ParamSet gsStored = params;
        const std::string type = name;
        gsStored.AddString("type", &type, 1);
        gs().namedVolumes[id] = std::move(gsStored);
    }

    void Context2::Exterior(const std::string &name)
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

    void Context2::Interior(const std::string &name)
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

    void Context2::PortalShape(const std::string &name, const ParamSet &params)
    {
        (void)name;
        (void)params;
        LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " PortalShape";
    }

    void Context2::MotionBegin(unsigned int n, const float *times)
    {
        (void)n;
        (void)times;
        LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " MotionBegin";
    }

    void Context2::MotionEnd()
    {
        LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " MotionEnd";
    }

    void Context2::ObjectBegin(const std::string &name)
    {
        (void)name;
        LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " ObjectBegin";
    }

    void Context2::ObjectEnd()
    {
        LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " ObjectEnd";
    }

    void Context2::ObjectInstance(const std::string &name)
    {
        (void)name;
        LOG(LUX_WARNING, LUX_UNIMPLEMENT) << LUX2_UNSUPPORTED_TAG << " ObjectInstance";
    }

} // namespace lux2
