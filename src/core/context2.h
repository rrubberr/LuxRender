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

#ifndef LUX2_CONTEXT2_H
#define LUX2_CONTEXT2_H

#include "core/graphicsstate.h"
#include "core/numa/coordinator.h"
#include "core/paramset.h"
#include "core/queryableregistry.h"
#include "core/renderstats.h"
#include "core/scene.h"
#include "core/math/transform_stack.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lux2
{

// Parser state machine).
enum ContextState
{
    LUX2_STATE_UNINITIALIZED = 0,
    LUX2_STATE_OPTIONS_BLOCK = 1, // before WorldBegin
    LUX2_STATE_WORLD_BLOCK = 2,   // between WorldBegin and WorldEnd
    LUX2_STATE_PARSE_FAIL = 3
};

class Context2
{
  public:
    Context2() { Init(); }
    ~Context2() { Cleanup(); }

    // Active context get/set.
    static Context2 *
    GetActive()
    {
        return s_active;
    }
    static void
    SetActive(Context2 *c)
    {
        s_active = c;
    }

    // The committed scene, or nullptr before WorldEnd / after Cleanup.
    static Scene *
    GetCurrentScene()
    {
        Context2 *c = s_active;
        return c ? c->scene_.get() : nullptr;
    }

    void Init();
    void Cleanup();

    int
    State() const
    {
        return state_;
    }
    SceneDescription &
    Description()
    {
        return desc_;
    }
    const SceneDescription &
    Description() const
    {
        return desc_;
    }

    // Queryable attribute registry for the C-API. Objects register
    // themselves on creation and unregister on destruction.
    QueryableRegistry &
    Registry()
    {
        return registry_;
    }
    const QueryableRegistry &
    Registry() const
    {
        return registry_;
    }

    // Render statistics, created when a scene commits. Null until then.
    RenderStatistics *
    Stats()
    {
        return stats_.get();
    }

    // The committed scene.
    Scene *
    GetScene()
    {
        return scene_.get();
    }
    bool
    IsCommitted() const
    {
        return scene_ && scene_->IsCommitted();
    }

    // The film the C-API's framebuffer and lightgroup calls operate on is
    // the master film in multinode, otherwise the committed scene's film.
    Film *
    GetActiveFilm()
    {
        if (session_)
            return session_->GetFilm();
        return (scene_ && scene_->IsCommitted()) ? &scene_->GetFilm() : nullptr;
    }

    // True when this context drives a multinode coordinator.
    bool
    HasSession() const
    {
        return session_ != nullptr;
    }

    // Multinode rendering.
    void
    SetNodeCount(unsigned int n)
    {
        nodeCount_ = n;
    }
    unsigned int
    GetNodeCount() const
    {
        return nodeCount_;
    }

    // Fix the base seed used at WorldEnd for both single and multinode
    // renders. Must be set before luxParse().
    void
    SetBaseSeed(uint64_t s)
    {
        baseSeed_ = s;
        hasBaseSeed_ = true;
    }

    // The scene file being parsed; workers load the same file.
    void
    SetSceneFile(const std::string &f)
    {
        sceneFile_ = f;
    }
    const std::string &
    SceneFilePath() const
    {
        return sceneFile_;
    }

    // Resume film override.
    void
    SetResumeFlmOverride(const std::string &f)
    {
        resumeFlmOverride_ = f;
    }
    const std::string &
    ResumeFlmOverride() const
    {
        return resumeFlmOverride_;
    }

    // Set by a NUMA worker before parse to skip the resume merge.
    void
    SetSuppressFilmResume(bool s)
    {
        suppressFilmResume_ = s;
    }
    bool
    SuppressFilmResume() const
    {
        return suppressFilmResume_;
    }

    // Reproducibility flags.
    void
    EnableDebugMode()
    {
        debugMode_ = true;
    }
    void
    DisableRandomMode()
    {
        randomMode_ = false;
    }
    bool
    DebugMode() const
    {
        return debugMode_;
    }
    bool
    RandomMode() const
    {
        return randomMode_;
    }

    // Render control.
    void Pause();
    void Resume();
    void Exit();
    void Abort();

    // Start the render thread and suppress node file
    // output and display timers.
    void
    StartWorkerRender()
    {
        workerMode_ = true;
        StartRendering();
    }
    // Block until render thread finishes.
    void Wait();
    bool IsRendering() const;
    bool
    IsAborted() const
    {
        return aborted_.load();
    }

    // Framebuffer access.
    void UpdateFramebuffer();
    unsigned char *Framebuffer();
    float *FloatFramebuffer();
    float *AlphaBuffer();
    float *ZBuffer();

    // Options block statements.
    void Renderer(const std::string &name, const ParamSet &params);
    void Sampler(const std::string &name, const ParamSet &params);
    void Accelerator(const std::string &name, const ParamSet &params);
    void Film(const std::string &name, const ParamSet &params);
    void PixelFilter(const std::string &name, const ParamSet &params);
    void Camera(const std::string &name, const ParamSet &params);
    void SurfaceIntegrator(const std::string &name, const ParamSet &params);
    void VolumeIntegrator(const std::string &name, const ParamSet &params);

    // World block statements.
    void Material(const std::string &name, const ParamSet &params);
    void MakeNamedMaterial(const std::string &name, const ParamSet &params);
    void NamedMaterial(const std::string &name);
    void Texture(const std::string &texName, const std::string &texType,
                 const std::string &pluginName, const ParamSet &params);
    void LightSource(const std::string &name, const ParamSet &params);
    void AreaLightSource(const std::string &name, const ParamSet &params);
    void LightGroup(const std::string &name, const ParamSet &params);
    void Shape(const std::string &name, const ParamSet &params);

    // Attribute / transform state.
    void AttributeBegin();
    void AttributeEnd();
    void TransformBegin();
    void TransformEnd();
    void Translate(float dx, float dy, float dz);
    void Rotate(float angle, float ax, float ay, float az);
    void Scale(float sx, float sy, float sz);
    void Transform(const float m[16]);
    void ConcatTransform(const float m[16]);
    void Identity();
    void LookAt(float ex, float ey, float ez, float lx, float ly, float lz,
                float ux, float uy, float uz);
    void CoordinateSystem(const std::string &name);
    void CoordSysTransform(const std::string &name);
    void ReverseOrientation();

    // World lifecycle.
    void WorldBegin();
    void WorldEnd();
    void ParseEnd();

    // Parse control.
    void
    Free()
    {
        Cleanup();
    }
    void
    MarkParseFail()
    {
        state_ = LUX2_STATE_PARSE_FAIL;
    }
    void
    StartRenderingAfterParse(bool start)
    {
        startRenderingAfterParse_ = start;
    }
    bool
    ShouldStartRenderingAfterParse() const
    {
        return startRenderingAfterParse_;
    }

    // Unsupported.
    void Volume(const std::string &name, const ParamSet &params);
    void MakeNamedVolume(const std::string &id, const std::string &name,
                         const ParamSet &params);
    void Exterior(const std::string &name);
    void Interior(const std::string &name);
    void PortalShape(const std::string &name, const ParamSet &params);
    void MotionBegin(unsigned int n, const float *times);
    void MotionEnd();
    void ObjectBegin(const std::string &name);
    void ObjectEnd();
    void ObjectInstance(const std::string &name);

  private:
    // Guard helpers.
    bool RequireWorld(const char *what);
    bool RequireOptions(const char *what);
    bool RequireInitialized(const char *what);

    // Resolve the active light group to an index into
    // desc_.lightGroups.
    std::uint32_t ResolveLightGroup();

    // Spawn the render thread.
    void StartRendering();
    // Statistics, display timer, write.
    void RenderThreadMain();
    // Join the render thread if it is running.
    void JoinRenderThread();

    static Context2 *s_active;

    int state_ = LUX2_STATE_UNINITIALIZED;
    SceneDescription desc_;
    TransformStack xform_;

    // Graphics state stack.
    std::vector<GraphicsState> gs_;
    GraphicsState &
    gs()
    {
        return gs_.back();
    }

    unsigned int shapeNo_ = 0; // anonymous shape counter
    bool startRenderingAfterParse_ = true;

    // Prototype capture state.
    bool inPrototype_ = false;
    std::size_t protoIndex_ = 0;

    // Reproducibility (legacy parity): debugMode or !randomMode pins the
    // base seed. randomMode also selects decorrelated group passes.
    bool debugMode_ = false;
    bool randomMode_ = true;
    // Progressive round counter, advanced once per render invocation.
    int renderRound_ = 0;

    QueryableRegistry registry_;
    // Created when a scene commits.
    std::unique_ptr<RenderStatistics> stats_;

    // Scene committed at WorldEnd.
    std::unique_ptr<Scene> scene_;
    // Multinode coordinator.
    unsigned int nodeCount_ = 1;
    std::string sceneFile_;
    // Non empty forces the committed film to resume from this .flm path.
    std::string resumeFlmOverride_;
    // When true the committed film must not merge a resume .flm.
    bool suppressFilmResume_ = false;
    uint64_t baseSeed_ = 0;
    bool hasBaseSeed_ = false;
    std::unique_ptr<NodeSession> session_;
    // Suppresses file output and display timer in a render worker.
    bool workerMode_ = false;
    // Runs the renderer when auto start is enabled.
    std::thread renderThread_;
    // Guards join().
    std::mutex threadMutex_;
    std::atomic<bool> aborted_{ false };
    std::atomic<bool> terminated_{ false };
};

} // namespace lux2

#endif // LUX2_CONTEXT2_H
