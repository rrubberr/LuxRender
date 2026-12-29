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

#include <algorithm>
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
    inline void AtomicFetchAdd(std::atomic<double> &dst, double v)
    {
        double cur = dst.load(std::memory_order_relaxed);
        while (!dst.compare_exchange_weak(cur, cur + v,
                                          std::memory_order_relaxed))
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

        FlexImageFilm(int xres, int yres, const Filter *filter,
                      const float crop[4], const std::string &filename,
                      bool premultiplyAlpha);

        // Defined out of line.
        ~FlexImageFilm() override;

        int XRes() const override { return m_xres; }
        int YRes() const override { return m_yres; }

        // Zero the accumulation buffers and sample count.
        void Clear() override;

        // Crop window in pixels.
        int XStart() const override { return m_xStart; }
        int YStart() const override { return m_yStart; }
        int XCount() const override { return m_xCount; }
        int YCount() const override { return m_yCount; }

        // Accumulation at the generating pixel.
        void Splat(const FloatP &x, const FloatP &y, const SWCSpectrumP &L,
                   const SpectrumWavelengthsP &sw, const FloatP &alpha,
                   const FloatP &weight, const FloatP &zDepth) override;

        // Light splats add into the light buffer.
        void SplatLight(const FloatP &x, const FloatP &y,
                        const SWCSpectrumP &L,
                        const SpectrumWavelengthsP &sw,
                        MaskP active) override;

        // Replace the indirect estimate of the active group.
        void SetIndirectXYZ(const float *xyz3PerPixel) override;

        void Merge(Film *other) override;

        // Average samples per pixel == total committed / crop pixel count.
        double SampleCount() const override
        {
            const double n =
                m_totalCommitted.load(std::memory_order_relaxed);
            const size_t nPix = size_t(m_xCount) * size_t(m_yCount);
            return nPix ? n / double(nPix) : 0.0;
        }

        // Workers add a pixel's batch once that pixel finishes.
        void AddSampleCount(double n) override
        {
            AtomicFetchAdd(m_totalCommitted, n);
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
        std::string GetStringParameterValue(
            luxComponentParameters param, unsigned int index) const override;
        std::string GetDefaultStringParameterValue(
            luxComponentParameters param, unsigned int index) const override;

        // Normalized pixel access.
        void GetPixelNormalized(int x, int y, float xyz[3],
                                float *alpha) const;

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
        const HugeVector<float> &BufX() const { return Active().bX; }
        const HugeVector<float> &BufY() const { return Active().bY; }
        const HugeVector<float> &BufZ() const { return Active().bZ; }
        const HugeVector<float> &BufAlpha() const { return Active().bAlpha; }
        const HugeVector<float> &BufWeight() const { return Active().bW; }

        // Light accumulator of the active set for one pixel channel.
        float LightAt(size_t pix, int comp) const
        {
            const BufferSet &b = Active();
            if (b.lXYZ.empty())
                return 0.f;
            return b.lXYZ[pix * BufferSet::kStride + comp];
        }

        // Lightgroup accumulation.
        void SetLightGroupCount(int n) override;
        int GroupCount() const { return int(m_groups.size()); }

        // Active lightgroup.
        void SetActiveGroup(int g) override
        {
            m_activeGroup = (g >= 0 && g < int(m_groups.size())) ? g : 0;
        }
        int ActiveGroup() const { return m_activeGroup; }

        // Composite modifiers.
        void SetGroupEnable(int g, bool on)
        {
            if (g >= 0 && g < int(m_gmod.size()))
                m_gmod[g].enable = on;
        }
        void SetGroupGlobalScale(int g, float s)
        {
            if (g >= 0 && g < int(m_gmod.size()))
                m_gmod[g].globalScale = s;
        }
        void SetGroupTemperature(int g, float t)
        {
            if (g >= 0 && g < int(m_gmod.size()))
                m_gmod[g].temperature = t;
        }
        void SetGroupRGBScale(int g, const RGBColor &s)
        {
            if (g >= 0 && g < int(m_gmod.size()))
                m_gmod[g].rgbScale = s;
        }

        // Group modifiers.
        bool GetGroupEnable(int g) const
        {
            return (g >= 0 && g < int(m_gmod.size())) ? m_gmod[g].enable
                                                      : true;
        }
        float GetGroupScale(int g) const
        {
            return (g >= 0 && g < int(m_gmod.size())) ? m_gmod[g].globalScale
                                                      : 1.f;
        }
        RGBColor GetGroupRGBScale(int g) const
        {
            return (g >= 0 && g < int(m_gmod.size())) ? m_gmod[g].rgbScale
                                                      : RGBColor(1.f);
        }
        float GetGroupTemperature(int g) const
        {
            return (g >= 0 && g < int(m_gmod.size())) ? m_gmod[g].temperature
                                                      : 0.f;
        }
        std::string GetGroupName(int g) const
        {
            return (g >= 0 && g < int(m_groupNames.size()))
                       ? m_groupNames[g]
                       : std::string();
        }
        void SetGroupName(int g, const std::string &name)
        {
            if (g >= int(m_groupNames.size()))
                m_groupNames.resize(size_t(g) + 1);
            if (g >= 0)
                m_groupNames[size_t(g)] = name;
        }

        // True when group g is enabled with unit scale/temperature/rgbScale.
        bool GroupConvertIsIdentity(int g) const override
        {
            if (g < 0 || g >= int(m_gmod.size()))
                return true;
            const GroupModifier &m = m_gmod[g];
            return m.enable && m.globalScale == 1.f && m.temperature == 0.f &&
                   m.rgbScale[0] == 1.f && m.rgbScale[1] == 1.f &&
                   m.rgbScale[2] == 1.f;
        }

        // Group names.
        void SetLightGroupNames(const std::vector<std::string> &names) override
        {
            m_groupNames = names;
        }
        void SetBakeGroupState(bool on) override { m_bakeGroupState = on; }

        // Output configuration.
        const std::string &FileName() const { return m_filename; }
        void SetFileName(const std::string &f) override { m_filename = f; }
        bool WriteEXR() const { return m_writeEXR; }
        bool WriteEXRHalf() const { return m_writeEXRHalf; }
        bool WriteEXRApplyImaging() const { return m_writeEXRApplyImaging; }
        bool WritePNG() const { return m_writePNG; }
        bool WritePNG16() const { return m_writePNG16; }
        bool PremultiplyAlpha() const { return m_premultiplyAlpha; }
        int WriteInterval() const override { return m_writeInterval; }
        int FlmWriteInterval() const override { return m_flmWriteInterval; }
        int DisplayInterval() const override { return m_displayInterval; }
        int HaltSpp() const override { return m_haltspp; }
        int HaltTime() const override { return m_halttime; }
        void SetHaltSpp(int spp) override { m_haltspp = spp; }

        // Tonemap/colorspace state.
        int TonemapKernelValue() const { return m_tonemapKernel; }
        float Gamma() const { return m_gamma; }
        float LinearSensitivity() const { return m_linearSensitivity; }
        float LinearExposure() const { return m_linearExposure; }
        float LinearFStop() const { return m_linearFStop; }
        float LinearGamma() const { return m_linearGamma; }
        float ReinhardPreScale() const { return m_reinhardPreScale; }
        float ReinhardPostScale() const { return m_reinhardPostScale; }
        float ReinhardBurn() const { return m_reinhardBurn; }
        float ContrastYwa() const { return m_contrastYwa; }
        const float *ColorspaceRed() const { return m_csRed; }
        const float *ColorspaceGreen() const { return m_csGreen; }
        const float *ColorspaceBlue() const { return m_csBlue; }
        const float *ColorspaceWhite() const { return m_csWhite; }

        // One completed pass for the active group's indirect estimate. Used
        // to weight average iRGB when combining node snapshots.
        void NotePassComplete() override { ++Active().iPasses; }

        // Raw snapshot/combine for multi-node (NUMA) rendering.
        size_t SnapshotBytes() const;
        void ExportSnapshot(std::byte *dst) const;
        void CombineSnapshots(const std::vector<const std::byte *> &nodes);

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
                          int compressionType,
                          const std::vector<RGBColor> &rgb,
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
            // Passes contributing to this set's iRGB estimate (snapshot
            // combine weight). Not a per-pixel buffer.
            uint64_t iPasses = 0;
        };

        // Composite modifiers.
        struct GroupModifier
        {
            float globalScale = 1.f;
            float temperature = 0.f; // 0 disables blackbody adaptation
            RGBColor rgbScale = RGBColor(1.f);
            bool enable = true;
        };

        BufferSet &Active() { return m_groups[m_activeGroup]; }
        const BufferSet &Active() const { return m_groups[m_activeGroup]; }

        // Size m_groups/m_gmod to groupCount (>=1) and zero every set to the
        // current crop area.
        void AllocateSets(int groupCount);

        // Bradford convert for a group.
        ColorAdaptator ComputeConvert(const ColorSystem &cs,
                                      const XYZColor &white,
                                      const GroupModifier &m) const;

        // Color setup shared.
        struct SnapshotColor
        {
            ColorSystem cs;
            XYZColor white;
            std::vector<ColorAdaptator> converts;
        };
        SnapshotColor MakeSnapshotColor() const;

        // Composite one pixel. invP scales the light buffer (1/total samples).
        XYZColor CompositePixel(const std::vector<BufferSet> &sets,
                                const SnapshotColor &sc, size_t idx,
                                float &alpha, float invP = 0.f) const;

        // Copy the buffers of every set.
        void SnapshotAccum(std::vector<BufferSet> &out) const;

        // Separably convolve a crop-sized scalar grid with the
        // pixel integrated filter g. gx/gy are precomputed.
        void FilterGrid(const std::vector<float> &in,
                        const std::vector<float> &gx,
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
        mutable std::vector<std::unique_ptr<FilmEffect>> m_effects;

        int m_xres, m_yres;
        int m_xStart, m_xCount, m_yStart, m_yCount;

        // Crop window sized accumulation buffer per lightgroup.
        std::vector<BufferSet> m_groups;
        std::vector<GroupModifier> m_gmod;
        // Written by GroupRenderPass between joined passes.
        int m_activeGroup = 0;
        // Group names for multichannel EXR AOV prefixes.
        std::vector<std::string> m_groupNames;
        // Bake GUI convert into exported AOVs.
        bool m_bakeGroupState = false;

        // Total eye samples committed across the frame.
        std::atomic<double> m_totalCommitted{0.0};

        // Mutex Merge() into a shared master film.
        mutable std::mutex m_mergeMutex;

        // Serialize WriteImage() for display timer and render thread.
        mutable std::mutex m_writeMutex;

        // Display buffers.
        std::vector<unsigned char> m_frameBuffer;
        std::vector<float> m_floatFrameBuffer;
        std::vector<float> m_alphaBuffer;

        // Z-buffer state.
        HugeVector<float> m_zV, m_zW;   // sum of depths, sample count
        std::vector<float> m_zFlat;     // GetZBuffer() scratch
        bool m_writeEXRZBuf = false;
        int m_zbufNormalization = 0;    // 0 none, 1 camera_start_end (stub), 2 minmax

        const Filter *m_filter; // owned by the Scene
        bool m_premultiplyAlpha;
        std::string m_filename;

        // Output configuration.
        bool m_writeEXR = false;
        bool m_writeEXRHalf = true;
        bool m_writeEXRApplyImaging = true;
        bool m_writePNG = true;
        bool m_writePNG16 = false;
        int m_writeInterval = 60;
        int m_flmWriteInterval = 60;
        // Resume film state (parsed from write_resume_flm/restart_resume_flm).
        bool m_writeResumeFlm = false;
        bool m_restartResumeFlm = false;
        int m_displayInterval = 12;
        int m_haltspp = -1;
        int m_halttime = -1;

        // Tonemap/colorspace state and defaults.
        int m_tonemapKernel = TMK_AUTOLINEAR;
        int m_dTonemapKernel = TMK_AUTOLINEAR;
        float m_reinhardPreScale = 1.f, m_dReinhardPreScale = 1.f;
        float m_reinhardPostScale = 1.f, m_dReinhardPostScale = 1.f;
        float m_reinhardBurn = 6.f, m_dReinhardBurn = 6.f;
        float m_contrastYwa = 1.f, m_dContrastYwa = 1.f;
        float m_linearSensitivity = 50.f, m_dLinearSensitivity = 50.f;
        float m_linearExposure = 1.f, m_dLinearExposure = 1.f;
        float m_linearFStop = 2.8f, m_dLinearFStop = 2.8f;
        float m_linearGamma = 1.f, m_dLinearGamma = 1.f;
        // Display gamma for the viewport and PNG.
        float m_gamma = 2.2f, m_dGamma = 2.2f;
        // LDR clamp 0=lum, 1=hue, 2=cut, 3=darken.
        int m_ldrClampMethod = 2, m_dLdrClampMethod = 2;
        mutable bool m_tonemapWarned = false;
        // SMPTE primaries + white point.
        float m_csRed[2] = {0.63f, 0.34f};
        float m_csGreen[2] = {0.31f, 0.595f};
        float m_csBlue[2] = {0.155f, 0.07f};
        float m_csWhite[2] = {0.314275f, 0.329411f};
        float m_dCsRed[2] = {0.63f, 0.34f};
        float m_dCsGreen[2] = {0.31f, 0.595f};
        float m_dCsBlue[2] = {0.155f, 0.07f};
        float m_dCsWhite[2] = {0.314275f, 0.329411f};

        // Effect defaults.
        bool m_dBloomEnabled = false;
        bool m_dVignettingEnabled = false;
        bool m_dAberrationEnabled = false;
        float m_dBloomRadius = 0.07f;
        float m_dBloomWeight = 0.25f;
        float m_dVignettingScale = 0.4f;
        float m_dAberrationAmount = 0.005f;
        bool m_dGlareEnabled = false;
        float m_dGlareAmount = 0.03f;
        float m_dGlareRadius = 0.03f;
        int m_dGlareBlades = 3;
        float m_dGlareThreshold = 0.5f;
        std::string d_glarePupilFile, d_glareLashesFile;
        bool m_dBM3DEnabled = false;
        float m_dBM3DStrength = 1.f;

        // Camera response function state and defaults.
        bool m_cameraResponseEnabled = false;
        bool d_cameraResponseEnabled = false;
        std::string m_cameraResponseFile;
        std::string d_cameraResponseFile;
        // BuildDisplayImage only reads the cache.
        std::shared_ptr<CameraResponse> m_cameraResponse;
        mutable std::mutex m_crfMutex;
    };

} // namespace lux2

#endif // LUX2_FILM_FLEXIMAGE_H
