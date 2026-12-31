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

#ifndef LUX2_FILM_H
#define LUX2_FILM_H

#include "core/math/vecp.h"
#include "core/color/spectrum.h"
#include "core/color/color.h"
#include "core/api.h"

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

namespace lux2
{

// Which outputs to write.
enum ImageType
{
    IMAGE_NONE = 0,
    IMAGE_FILEOUTPUT = 1 << 0,  // write image file
    IMAGE_FLMOUTPUT = 1 << 1,   // write resume FLM file
    IMAGE_FRAMEBUFFER = 1 << 2, // refresh the display framebuffer
    IMAGE_FINAL = 1 << 3,       // final output before ending
    IMAGE_FILE_ALL = IMAGE_FILEOUTPUT | IMAGE_FLMOUTPUT
};

// Accumulates radiance contributions into pixels and writes the image.
class Film
{
  public:
    virtual ~Film() = default;

    // Film resolution in pixels.
    virtual int XRes() const = 0;
    virtual int YRes() const = 0;

    // Crop window in pixels.
    virtual int
    XStart() const
    {
        return 0;
    }
    virtual int
    YStart() const
    {
        return 0;
    }
    virtual int
    XCount() const
    {
        return XRes();
    }
    virtual int
    YCount() const
    {
        return YRes();
    }

    // Halt parameters in SPP and seconds. 0 disables.
    virtual int
    HaltSpp() const
    {
        return 0;
    }
    virtual int
    HaltTime() const
    {
        return 0;
    }

    // Runtime halt override.
    virtual void
    SetHaltSpp(int)
    {
    }

    // Group halt target in SPP.
    virtual int
    PerGroupHaltSpp() const
    {
        return HaltSpp();
    }

    // Committed spp for one light group.
    virtual double
    GroupSampleCount(int g) const
    {
        (void)g;
        return SampleCount();
    }

    // Configure derived halt values at scene setup.
    virtual void
    ConfigureHalt(int authoredHaltspp, int groupCount, int grain)
    {
        (void)authoredHaltspp;
        (void)groupCount;
        (void)grain;
    }

    // Wall clock deadline for a multigroup render run.
    virtual void
    SetRenderDeadline(double epochSeconds)
    {
        (void)epochSeconds;
    }
    virtual double
    RenderDeadline() const
    {
        return 0.0;
    }

    // DisplayTimer cadence in seconds. 0 disables.
    virtual int
    DisplayInterval() const
    {
        return 0;
    }
    virtual int
    WriteInterval() const
    {
        return 0;
    }
    // Film write cadence in seconds. 0 disables.
    virtual int
    FlmWriteInterval() const
    {
        return 0;
    }

    // Splat contributions. zDepth is the camera-to-first-hit distance.
    virtual void Splat(const FloatP &x, const FloatP &y, const SWCSpectrumP &L,
                       const SpectrumWavelengthsP &sw, const FloatP &alpha,
                       const FloatP &weight, const FloatP &zDepth) = 0;

    // Light tracing splats into a separate buffer without weighted mean
    // normalization.
    virtual void
    SplatLight(const FloatP & /*x*/, const FloatP & /*y*/,
               const SWCSpectrumP & /*L*/, const SpectrumWavelengthsP & /*sw*/,
               MaskP /*active*/)
    {
    }

    // SPPM calls once per pass to add XYZ to the image composite.
    virtual void
    SetIndirectXYZ(const float * /*xyz3PerPixel*/)
    {
    }

    // Merge another film's buffer into this one.
    virtual void Merge(Film *other) = 0;

    // Zero the accumulation buffers.
    virtual void
    Clear()
    {
    }

    // Clear the accumulation buffers for a resume film cycle.
    virtual void
    ClearBuffers()
    {
        Clear();
    }

    // Size for lightgroup accumulation.
    virtual void
    SetLightGroupCount(int n)
    {
        (void)n;
    }

    // Select the target group for the next pass.
    virtual void
    SetActiveGroup(int g)
    {
        (void)g;
    }

    // True when group g's composite convert is the identity (enabled with
    // unit scale/temperature/rgbScale).
    virtual bool
    GroupConvertIsIdentity(int g) const
    {
        (void)g;
        return true;
    }

    // Ordered group names used as the EXR channel prefix for AOVs.
    virtual void
    SetLightGroupNames(const std::vector<std::string> &names)
    {
        (void)names;
    }

    // Bake each group's GUI scale/temperature into the AOV. Default off.
    virtual void
    SetBakeGroupState(bool on)
    {
        (void)on;
    }

    // Accumulated sample count.
    virtual void AddSampleCount(double n) = 0;
    virtual double SampleCount() const = 0;

    // One full pass completed for the active group. Used to weight average
    // indirect estimates when combining node snapshots.
    virtual void
    NotePassComplete()
    {
    }

    // Output filename override.
    virtual void
    SetFileName(const std::string &name)
    {
        (void)name;
    }

    // Write the requested image format.
    virtual bool WriteImage(ImageType type) = 0;

    // Write a floating point OpenEXR.
    virtual bool
    SaveEXR(const std::string &name, bool useHalfFloat, bool includeZBuffer,
            int compressionType, bool tonemapped)
    {
        (void)name;
        (void)useHalfFloat;
        (void)includeZBuffer;
        (void)compressionType;
        (void)tonemapped;
        return false;
    }

    // Resume film.
    virtual bool
    WriteFilmToFile(const std::string &filename)
    {
        (void)filename;
        return false;
    }
    virtual bool
    LoadResumeFilm(const std::string &filename)
    {
        (void)filename;
        return false;
    }
    virtual double
    MergeFilmFromStream(std::istream &stream)
    {
        (void)stream;
        return 0.0;
    }

    // Serialize the resume film into a gzip buffer.
    virtual unsigned char *
    WriteFilmToBuffer(unsigned int &size)
    {
        (void)size;
        return nullptr;
    }

    // Resume from the .flm after groups are sized.
    virtual void
    ResumeFromFlmIfNeeded()
    {
    }

    // Force resume from the given .flm path.
    virtual void
    ApplyResumeFlmOverride(const std::string &path)
    {
        (void)path;
    }

    // Display framebuffer access for the C API.
    virtual void
    UpdateFrameBuffer()
    {
    }
    virtual unsigned char *
    GetFrameBuffer()
    {
        return nullptr;
    }
    virtual float *
    GetFloatFrameBuffer()
    {
        return nullptr;
    }
    virtual float *
    GetAlphaBuffer()
    {
        return nullptr;
    }

    // Flattened depth, or nullptr when the film does not track depth.
    virtual float *
    GetZBuffer()
    {
        return nullptr;
    }

    // Parameter access.
    virtual void
    SetParameterValue(luxComponentParameters param, double value,
                      unsigned int index)
    {
        (void)param;
        (void)value;
        (void)index;
    }
    virtual double
    GetParameterValue(luxComponentParameters param, unsigned int index) const
    {
        (void)param;
        (void)index;
        return 0.0;
    }
    virtual double
    GetDefaultParameterValue(luxComponentParameters param,
                             unsigned int index) const
    {
        (void)param;
        (void)index;
        return 0.0;
    }

    // String parameter access (e.g. LUX_FILM_LG_NAME).
    virtual void
    SetStringParameterValue(luxComponentParameters param,
                            const std::string &value, unsigned int index)
    {
        (void)param;
        (void)value;
        (void)index;
    }
    virtual std::string
    GetStringParameterValue(luxComponentParameters param,
                            unsigned int index) const
    {
        (void)param;
        (void)index;
        return std::string();
    }
    virtual std::string
    GetDefaultStringParameterValue(luxComponentParameters param,
                                   unsigned int index) const
    {
        (void)param;
        (void)index;
        return std::string();
    }
};

} // namespace lux2

#endif // LUX2_FILM_H
