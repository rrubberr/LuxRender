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

#ifndef LUX2_FILM_FLEXIMAGE_H
#define LUX2_FILM_FLEXIMAGE_H

#include "core/film.h"
#include "core/filter.h"
#include "core/color/colorsystem.h"
#include "core/memory/huge_alloc.h"

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace lux2
{

struct PluginContext;
class ToneMap;
class CameraResponse;
class FilmEffect;

// C++17 replacement for std::atomic<double>::fetch_add (C++20).
inline void
AtomicFetchAdd(std::atomic<double> &dst, double v)
{
    double cur = dst.load(std::memory_order_relaxed);
    while (!dst.compare_exchange_weak(cur, cur + v, std::memory_order_relaxed))
        {
        }
}

// PReconstruction filtering happens at output.
class FlexImageFilm : public Film
{
  public:
    // Tonemap kernel ids.
    enum TonemapKernel
    {
        TMK_REINHARD = 0,
        TMK_LINEAR = 1,
        TMK_CONTRAST = 2,
        TMK_MAXWHITE = 3,
        TMK_AUTOLINEAR = 4,
        TMK_FALSECOLORS = 5
    };

    FlexImageFilm(int xres, int yres, const Filter *filter, const float crop[4],
                  const std::string &filename, bool premultiplyAlpha);

    // Defined out of line.
    ~FlexImageFilm() override;

    int
    XRes() const override
    {
        return xres_;
    }
    int
    YRes() const override
    {
        return yres_;
    }

    // Zero the accumulation buffers and sample count.
    void Clear() override;

    // Crop window in pixels.
    int
    XStart() const override
    {
        return xStart_;
    }
    int
    YStart() const override
    {
        return yStart_;
    }
    int
    XCount() const override
    {
        return xCount_;
    }
    int
    YCount() const override
    {
        return yCount_;
    }

    // Accumulation at the generating pixel.
    void Splat(const FloatP &x, const FloatP &y, const SWCSpectrumP &L,
               const SpectrumWavelengthsP &sw, const FloatP &alpha,
               const FloatP &weight, const FloatP &zDepth) override;

    // Light splats add into the light buffer.
    void SplatLight(const FloatP &x, const FloatP &y, const SWCSpectrumP &L,
                    const SpectrumWavelengthsP &sw, MaskP active) override;

    // Replace the indirect estimate of the active group.
    void SetIndirectXYZ(const float *xyz3PerPixel) override;

    void Merge(Film *other) override;

    // Average samples per pixel == total committed / crop pixel count.
    double
    SampleCount() const override
    {
        const double n = totalCommitted_.load(std::memory_order_relaxed);
        const size_t nPix = size_t(xCount_) * size_t(yCount_);
        return nPix ? n / double(nPix) : 0.0;
    }

    // Workers add a pixel's batch once that pixel finishes.
    void
    AddSampleCount(double n) override
    {
        AtomicFetchAdd(totalCommitted_, n);
        AtomicFetchAdd(Active().samples, n);
    }

    // Committed spp for one light group.
    double
    GroupSampleCount(int g) const override
    {
        if (g < 0 || g >= int(groups_.size()))
            return 0.0;
        const size_t nPix = size_t(xCount_) * size_t(yCount_);
        return nPix
                   ? groups_[g].samples.load(std::memory_order_relaxed)
                         / double(nPix)
                   : 0.0;
    }

    bool WriteImage(ImageType type) override;

    // Ondemand EXR write for the C API (luxSaveEXR).
    bool SaveEXR(const std::string &name, bool useHalfFloat,
                 bool includeZBuffer, int compressionType,
                 bool tonemapped) override;

    // Film (.flm) read/write.
    bool WriteFilmToFile(const std::string &filename) override;
    bool LoadResumeFilm(const std::string &filename) override;
    double MergeFilmFromStream(std::istream &stream) override;
    unsigned char *WriteFilmToBuffer(unsigned int &size) override;
    void ResumeFromFlmIfNeeded() override;
    void ApplyResumeFlmOverride(const std::string &path) override;

    // Live parameter access.
    void SetParameterValue(luxComponentParameters param, double value,
                           unsigned int index) override;
    double GetParameterValue(luxComponentParameters param,
                             unsigned int index) const override;
    double GetDefaultParameterValue(luxComponentParameters param,
                                    unsigned int index) const override;
    void SetStringParameterValue(luxComponentParameters param,
                                 const std::string &value,
                                 unsigned int index) override;
    std::string GetStringParameterValue(luxComponentParameters param,
                                        unsigned int index) const override;
    std::string
    GetDefaultStringParameterValue(luxComponentParameters param,
                                   unsigned int index) const override;

    // Normalized pixel access.
    void GetPixelNormalized(int x, int y, float xyz[3], float *alpha) const;

    // Display framebuffer.
    void UpdateFrameBuffer() override;
    unsigned char *GetFrameBuffer() override;
    float *GetFloatFrameBuffer() override;
    float *GetAlphaBuffer() override;

    // Depth buffer
    float *GetZBuffer() override;

    // Turn on depth accumulation after construction.
    void EnableZBuffer();

    // Accumulation buffers of the active group.
    const HugeVector<float> &
    BufX() const
    {
        return Active().bX;
    }
    const HugeVector<float> &
    BufY() const
    {
        return Active().bY;
    }
    const HugeVector<float> &
    BufZ() const
    {
        return Active().bZ;
    }
    const HugeVector<float> &
    BufAlpha() const
    {
        return Active().bAlpha;
    }
    const HugeVector<float> &
    BufWeight() const
    {
        return Active().bW;
    }

    // Light accumulator of the active set for one pixel channel.
    float
    LightAt(size_t pix, int comp) const
    {
        const BufferSet &b = Active();
        if (b.lXYZ.empty())
            return 0.f;
        return b.lXYZ[pix * BufferSet::kStride + comp];
    }

    // Lightgroup accumulation.
    void SetLightGroupCount(int n) override;
    int
    GroupCount() const
    {
        return int(groups_.size());
    }

    // Active lightgroup.
    void
    SetActiveGroup(int g) override
    {
        activeGroup_ = (g >= 0 && g < int(groups_.size())) ? g : 0;
    }
    int
    ActiveGroup() const
    {
        return activeGroup_;
    }

    // Composite modifiers.
    void
    SetGroupEnable(int g, bool on)
    {
        if (g >= 0 && g < int(gmod_.size()))
            gmod_[g].enable = on;
    }
    void
    SetGroupGlobalScale(int g, float s)
    {
        if (g >= 0 && g < int(gmod_.size()))
            gmod_[g].globalScale = s;
    }
    void
    SetGroupTemperature(int g, float t)
    {
        if (g >= 0 && g < int(gmod_.size()))
            gmod_[g].temperature = t;
    }
    void
    SetGroupRGBScale(int g, const RGBColor &s)
    {
        if (g >= 0 && g < int(gmod_.size()))
            gmod_[g].rgbScale = s;
    }

    // Group modifiers.
    bool
    GetGroupEnable(int g) const
    {
        return (g >= 0 && g < int(gmod_.size())) ? gmod_[g].enable : true;
    }
    float
    GetGroupScale(int g) const
    {
        return (g >= 0 && g < int(gmod_.size())) ? gmod_[g].globalScale : 1.f;
    }
    RGBColor
    GetGroupRGBScale(int g) const
    {
        return (g >= 0 && g < int(gmod_.size())) ? gmod_[g].rgbScale
                                                 : RGBColor(1.f);
    }
    float
    GetGroupTemperature(int g) const
    {
        return (g >= 0 && g < int(gmod_.size())) ? gmod_[g].temperature : 0.f;
    }
    std::string
    GetGroupName(int g) const
    {
        return (g >= 0 && g < int(groupNames_.size())) ? groupNames_[g]
                                                       : std::string();
    }
    void
    SetGroupName(int g, const std::string &name)
    {
        if (g >= int(groupNames_.size()))
            groupNames_.resize(size_t(g) + 1);
        if (g >= 0)
            groupNames_[size_t(g)] = name;
    }

    // True when group g is enabled with unit scale/temperature/rgbScale.
    bool
    GroupConvertIsIdentity(int g) const override
    {
        if (g < 0 || g >= int(gmod_.size()))
            return true;
        const GroupModifier &m = gmod_[g];
        return m.enable && m.globalScale == 1.f && m.temperature == 0.f
               && m.rgbScale[0] == 1.f && m.rgbScale[1] == 1.f
               && m.rgbScale[2] == 1.f;
    }

    // Group names.
    void
    SetLightGroupNames(const std::vector<std::string> &names) override
    {
        groupNames_ = names;
    }
    void
    SetBakeGroupState(bool on) override
    {
        bakeGroupState_ = on;
    }

    // Output configuration.
    const std::string &
    FileName() const
    {
        return filename_;
    }
    void
    SetFileName(const std::string &f) override
    {
        filename_ = f;
    }
    bool
    WriteEXR() const
    {
        return writeEXR_;
    }
    bool
    WriteEXRHalf() const
    {
        return writeEXRHalf_;
    }
    bool
    WriteEXRApplyImaging() const
    {
        return writeEXRApplyImaging_;
    }
    bool
    WritePNG() const
    {
        return writePNG_;
    }
    bool
    WritePNG16() const
    {
        return writePNG16_;
    }
    bool
    PremultiplyAlpha() const
    {
        return premultiplyAlpha_;
    }
    int
    WriteInterval() const override
    {
        return writeInterval_;
    }
    int
    FlmWriteInterval() const override
    {
        return flmWriteInterval_;
    }
    int
    DisplayInterval() const override
    {
        return displayInterval_;
    }
    int
    HaltSpp() const override
    {
        return haltspp_;
    }
    int
    HaltTime() const override
    {
        return halttime_;
    }
    // Runtime override (luxSetHaltSamplesPerPixel).
    void
    SetHaltSpp(int spp) override
    {
        ConfigureHalt(spp, int(groups_.size()), sppGrain_);
    }
    int
    PerGroupHaltSpp() const override
    {
        // Fall back to the total when ConfigureHalt has not run (tests).
        return perGroupHaltSpp_ >= 0 ? perGroupHaltSpp_ : haltspp_;
    }
    void ConfigureHalt(int authoredHaltspp, int groupCount,
                       int grain) override;
    void
    SetRenderDeadline(double epochSeconds) override
    {
        renderDeadline_ = epochSeconds;
    }
    double
    RenderDeadline() const override
    {
        return renderDeadline_;
    }

    // Tonemap/colorspace state.
    int
    TonemapKernelValue() const
    {
        return tonemapKernel_;
    }
    float
    Gamma() const
    {
        return gamma_;
    }
    float
    LinearSensitivity() const
    {
        return linearSensitivity_;
    }
    float
    LinearExposure() const
    {
        return linearExposure_;
    }
    float
    LinearFStop() const
    {
        return linearFStop_;
    }
    float
    LinearGamma() const
    {
        return linearGamma_;
    }
    float
    ReinhardPreScale() const
    {
        return reinhardPreScale_;
    }
    float
    ReinhardPostScale() const
    {
        return reinhardPostScale_;
    }
    float
    ReinhardBurn() const
    {
        return reinhardBurn_;
    }
    float
    ContrastYwa() const
    {
        return contrastYwa_;
    }
    const float *
    ColorspaceRed() const
    {
        return csRed_;
    }
    const float *
    ColorspaceGreen() const
    {
        return csGreen_;
    }
    const float *
    ColorspaceBlue() const
    {
        return csBlue_;
    }
    const float *
    ColorspaceWhite() const
    {
        return csWhite_;
    }

    // One completed pass for the active group's indirect estimate. Used
    // to weight average iRGB when combining node snapshots.
    void
    NotePassComplete() override
    {
        ++Active().iPasses;
    }

    // Raw snapshot/combine for multi-node (NUMA) rendering.
    size_t SnapshotBytes() const;
    void ExportSnapshot(std::byte *dst) const;
    void CombineSnapshots(const std::vector<const std::byte *> &nodes);

    // Snapshot the current (resumed) buffers.
    void CaptureResumeBase();

    static std::shared_ptr<Film> CreateFilm(const PluginContext &ctx);

  private:
    // Allocate display buffers.
    void CreateFrameBuffer();

    // Allocate the Z accumulators to the crop area.
    void AllocateZ();

    // Normalized depth plane for EXR output (crop-sized).
    void BuildZPlane(std::vector<float> &z) const;

    // RGBA EXR appends a Z channel when the depth buffer is enabled.
    bool WriteEXRRGBA(const std::string &out, bool useHalfFloat,
                      int compressionType, const std::vector<RGBColor> &rgb,
                      const std::vector<float> &alpha) const;

    // ToneMap built from current parameters.
    std::unique_ptr<ToneMap> BuildToneMap() const;

    // One accumulation set per lightgroup.
    struct BufferSet
    {
        // Interleaved light tracing accumulator.
        static constexpr size_t kStride = 4;
        enum
        {
            LX = 0,
            LY = 1,
            LZ = 2
        };

        HugeVector<float> bX, bY, bZ, bAlpha, bW;
        // Light tracing accumulators (interleaved, size = 4 * npix).
        HugeVector<float> lXYZ;
        // Indirect radiance estimate.
        HugeVector<float> iRGB;
        static constexpr size_t kIndStride = 3;
        // Preserved indirect estimate from a resumed .flm.
        HugeVector<float> iPrior;
        // Weight of iPrior.
        double iPriorWeight = 0.0;
        // Passes contributing to this set's iRGB estimate (snapshot
        // combine weight). Not a per-pixel buffer.
        uint64_t iPasses = 0;
        // Total samples committed to THIS group.
        std::atomic<double> samples{ 0.0 };

        // std::atomic is neither copyable nor movable!
        BufferSet() = default;
        BufferSet(const BufferSet &o)
            : bX(o.bX), bY(o.bY), bZ(o.bZ), bAlpha(o.bAlpha), bW(o.bW),
              lXYZ(o.lXYZ), iRGB(o.iRGB), iPrior(o.iPrior),
              iPriorWeight(o.iPriorWeight), iPasses(o.iPasses),
              samples(o.samples.load(std::memory_order_relaxed))
        {
        }
        BufferSet &
        operator=(const BufferSet &o)
        {
            if (this != &o)
                {
                    bX = o.bX;
                    bY = o.bY;
                    bZ = o.bZ;
                    bAlpha = o.bAlpha;
                    bW = o.bW;
                    lXYZ = o.lXYZ;
                    iRGB = o.iRGB;
                    iPrior = o.iPrior;
                    iPriorWeight = o.iPriorWeight;
                    iPasses = o.iPasses;
                    samples.store(o.samples.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
                }
            return *this;
        }
    };

    // Composite modifiers.
    struct GroupModifier
    {
        float globalScale = 1.f;
        float temperature = 0.f; // 0 disables blackbody adaptation
        RGBColor rgbScale = RGBColor(1.f);
        bool enable = true;
    };

    BufferSet &
    Active()
    {
        return groups_[activeGroup_];
    }
    const BufferSet &
    Active() const
    {
        return groups_[activeGroup_];
    }

    // Size groups_/gmod_ to groupCount (>=1) and zero every set to the
    // current crop area.
    void AllocateSets(int groupCount);

    // Bradford convert for a group.
    ColorAdaptator ComputeConvert(const ColorSystem &cs, const XYZColor &white,
                                  const GroupModifier &m) const;

    // Color setup shared.
    struct SnapshotColor
    {
        ColorSystem cs;
        XYZColor white;
        std::vector<ColorAdaptator> converts;
    };
    SnapshotColor MakeSnapshotColor() const;

    // Composite one pixel. Light splats are normalized by each group's
    // committed sample count.
    XYZColor CompositePixel(const std::vector<BufferSet> &sets,
                            const SnapshotColor &sc, size_t idx,
                            float &alpha) const;

    // Copy the buffers of every set.
    void SnapshotAccum(std::vector<BufferSet> &out) const;

    // Separably convolve a crop-sized scalar grid with the
    // pixel integrated filter g. gx/gy are precomputed.
    void FilterGrid(const std::vector<float> &in, const std::vector<float> &gx,
                    const std::vector<float> &gy,
                    std::vector<float> &out) const;

    // Normalize, tonemap, and convert to display RGB.
    bool BuildDisplayImage(std::vector<RGBColor> &rgb,
                           std::vector<float> &alpha, bool applyTonemap,
                           const std::vector<BufferSet> &sets) const;

    // Multichannel linear EXR with beauty.
    bool WriteGroupEXR(const std::vector<BufferSet> &sets) const;

    // Serialize the current accumulation into an FLM stream (gzip).
    bool WriteFilmDataToStream(std::ostream &os) const;

    // (Re)parse the camera response file.
    void RebuildCameraResponse();

    // Registered post-processing effects.
    mutable std::vector<std::unique_ptr<FilmEffect>> effects_;

    int xres_, yres_;
    int xStart_, xCount_, yStart_, yCount_;

    // Crop window sized accumulation buffer per lightgroup.
    std::vector<BufferSet> groups_;
    std::vector<GroupModifier> gmod_;

    // Resumed base captured by the master (multinode).
    double resumeBaseTotal_ = 0.0;
    std::vector<BufferSet> resumeBase_;
    // Written by GroupRenderPass between joined passes.
    int activeGroup_ = 0;
    // Group names for multichannel EXR AOV prefixes.
    std::vector<std::string> groupNames_;
    // Bake GUI convert into exported AOVs.
    bool bakeGroupState_ = false;

    // Total eye samples committed across the frame.
    std::atomic<double> totalCommitted_{ 0.0 };

    // Mutex Merge() into a shared master film.
    mutable std::mutex mergeMutex_;

    // Serialize WriteImage() for display timer and render thread.
    mutable std::mutex writeMutex_;

    // Display buffers.
    std::vector<unsigned char> frameBuffer_;
    std::vector<float> floatFrameBuffer_;
    std::vector<float> alphaBuffer_;

    // Z-buffer state.
    HugeVector<float> zV_, zW_; // sum of depths, sample count
    std::vector<float> zFlat_;  // GetZBuffer() scratch
    bool writeEXRZBuf_ = false;
    int zbufNormalization_ = 0; // 0 none, 1 camera_start_end (stub), 2 minmax

    const Filter *filter_; // owned by the Scene
    bool premultiplyAlpha_;
    std::string filename_;

    // Output configuration.
    bool writeEXR_ = false;
    bool writeEXRHalf_ = true;
    bool writeEXRApplyImaging_ = true;
    bool writePNG_ = true;
    bool writePNG16_ = false;
    int writeInterval_ = 60;
    int flmWriteInterval_ = 60;
    // Resume film state (parsed from write_resume_flm/restart_resume_flm).
    bool writeResumeFlm_ = false;
    bool restartResumeFlm_ = false;
    int displayInterval_ = 12;
    int haltspp_ = -1;
    int halttime_ = -1;
    // Derived halt state.
    int perGroupHaltSpp_ = -1;
    int sppGrain_ = 0;
    double renderDeadline_ = 0.0;

    // Tonemap/colorspace state and defaults.
    int tonemapKernel_ = TMK_AUTOLINEAR;
    int dTonemapKernel_ = TMK_AUTOLINEAR;
    float reinhardPreScale_ = 1.f, dReinhardPreScale_ = 1.f;
    float reinhardPostScale_ = 1.f, dReinhardPostScale_ = 1.f;
    float reinhardBurn_ = 6.f, dReinhardBurn_ = 6.f;
    float contrastYwa_ = 1.f, dContrastYwa_ = 1.f;
    float linearSensitivity_ = 50.f, dLinearSensitivity_ = 50.f;
    float linearExposure_ = 1.f, dLinearExposure_ = 1.f;
    float linearFStop_ = 2.8f, dLinearFStop_ = 2.8f;
    float linearGamma_ = 1.f, dLinearGamma_ = 1.f;
    // Display gamma for the viewport and PNG.
    float gamma_ = 2.2f, dGamma_ = 2.2f;
    // LDR clamp 0=lum, 1=hue, 2=cut, 3=darken.
    int ldrClampMethod_ = 2, dLdrClampMethod_ = 2;
    mutable bool tonemapWarned_ = false;
    // SMPTE primaries + white point.
    float csRed_[2] = { 0.63f, 0.34f };
    float csGreen_[2] = { 0.31f, 0.595f };
    float csBlue_[2] = { 0.155f, 0.07f };
    float csWhite_[2] = { 0.314275f, 0.329411f };
    float dCsRed_[2] = { 0.63f, 0.34f };
    float dCsGreen_[2] = { 0.31f, 0.595f };
    float dCsBlue_[2] = { 0.155f, 0.07f };
    float dCsWhite_[2] = { 0.314275f, 0.329411f };

    // Effect defaults.
    bool dBloomEnabled_ = false;
    bool dVignettingEnabled_ = false;
    bool dAberrationEnabled_ = false;
    float dBloomRadius_ = 0.07f;
    float dBloomWeight_ = 0.25f;
    float dVignettingScale_ = 0.4f;
    float dAberrationAmount_ = 0.005f;
    bool dGlareEnabled_ = false;
    float dGlareAmount_ = 0.03f;
    float dGlareRadius_ = 0.03f;
    int dGlareBlades_ = 3;
    float dGlareThreshold_ = 0.5f;
    std::string d_glarePupilFile, d_glareLashesFile;
    bool dBM3DEnabled_ = false;
    float dBM3DStrength_ = 1.f;

    // Camera response function state and defaults.
    bool cameraResponseEnabled_ = false;
    bool d_cameraResponseEnabled = false;
    std::string cameraResponseFile_;
    std::string d_cameraResponseFile;
    // BuildDisplayImage only reads the cache.
    std::shared_ptr<CameraResponse> cameraResponse_;
    mutable std::mutex crfMutex_;
};

} // namespace lux2

#endif // LUX2_FILM_FLEXIMAGE_H
