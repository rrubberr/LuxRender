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

#include "film/fleximage.h"

#include "film/cameraresponse.h"
#include "film/flmio.h"
#include "core/color/color.h"
#include "core/color/colorsystem.h"
#include "core/dynload.h"
#include "core/film_effect.h"
#include "core/imageio/exrio.h"
#include "core/paramset.h"
#include "core/imageio/pngio.h"
#include "core/register.h"
#include "core/tonemap.h"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cfloat>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>


namespace lux2
{

FlexImageFilm::FlexImageFilm(int xres, int yres, const Filter *filter,
                             const float crop[4], const std::string &filename,
                             bool premultiplyAlpha)
    : xres_(xres), yres_(yres), filename_(filename), filter_(filter),
      premultiplyAlpha_(premultiplyAlpha)
{
    // Crop window in pixels.
    xStart_ = enoki::ceil2int<int>(float(xres) * crop[0]);
    xCount_
        = std::max(1, enoki::ceil2int<int>(float(xres) * crop[1]) - xStart_);
    yStart_ = enoki::ceil2int<int>(float(yres) * crop[2]);
    yCount_
        = std::max(1, enoki::ceil2int<int>(float(yres) * crop[3]) - yStart_);

    AllocateSets(1);
}

FlexImageFilm::~FlexImageFilm() = default;

void
FlexImageFilm::AllocateSets(int groupCount)
{
    const size_t n = size_t(xCount_) * size_t(yCount_);
    groups_.assign(std::max(1, groupCount), BufferSet{});
    for (BufferSet &s : groups_)
        {
            s.bX.assign(n, 0.f);
            s.bY.assign(n, 0.f);
            s.bZ.assign(n, 0.f);
            s.bAlpha.assign(n, 0.f);
            s.bW.assign(n, 0.f);
            s.lXYZ.assign(n * BufferSet::kStride, 0.f);
            s.iRGB.assign(n * BufferSet::kIndStride, 0.f);
        }
    gmod_.assign(groups_.size(), GroupModifier{});
    activeGroup_ = 0;
}

void
FlexImageFilm::SetLightGroupCount(int n)
{
    // Grow only.
    if (n <= int(groups_.size()))
        return;
    AllocateSets(n);
}

void
FlexImageFilm::AllocateZ()
{
    const size_t n = size_t(xCount_) * size_t(yCount_);
    zV_.assign(n, 0.f);
    zW_.assign(n, 0.f);
    zFlat_.clear();
}

void
FlexImageFilm::EnableZBuffer()
{
    writeEXRZBuf_ = true;
    AllocateZ();
}

void
FlexImageFilm::Clear()
{
    std::fill(zV_.begin(), zV_.end(), 0.f);
    std::fill(zW_.begin(), zW_.end(), 0.f);
    for (BufferSet &s : groups_)
        {
            std::fill(s.bX.begin(), s.bX.end(), 0.f);
            std::fill(s.bY.begin(), s.bY.end(), 0.f);
            std::fill(s.bZ.begin(), s.bZ.end(), 0.f);
            std::fill(s.bAlpha.begin(), s.bAlpha.end(), 0.f);
            std::fill(s.bW.begin(), s.bW.end(), 0.f);
            std::fill(s.lXYZ.begin(), s.lXYZ.end(), 0.f);
            std::fill(s.iRGB.begin(), s.iRGB.end(), 0.f);
            std::fill(s.iPrior.begin(), s.iPrior.end(), 0.f);
            s.iPriorWeight = 0.0;
            s.iPasses = 0;
            s.samples.store(0.0, std::memory_order_relaxed);
        }
    totalCommitted_.store(0.0, std::memory_order_relaxed);
}

// Derive the per-group halt target T and the effective total from the
// haltspp, group count, and sampler grain.
void
FlexImageFilm::ConfigureHalt(int authoredHaltspp, int groupCount, int grain)
{
    sppGrain_ = grain;
    const int N = std::max(1, groupCount);
    if (authoredHaltspp > 0 && grain > 0)
        {
            const int perRaw = (authoredHaltspp + N * grain - 1) / (N * grain);
            perGroupHaltSpp_ = perRaw * grain;
            haltspp_ = N * perGroupHaltSpp_;
        }
    else
        {
            perGroupHaltSpp_ = authoredHaltspp;
            haltspp_ = authoredHaltspp;
        }
}

// Each sample writes its generating pixel once; reconstruction
// filtering happens at output (g = h (x) box in BuildDisplayImage).
void
FlexImageFilm::Splat(const FloatP &x, const FloatP &y, const SWCSpectrumP &L,
                     const SpectrumWavelengthsP &sw, const FloatP &alpha,
                     const FloatP &weight, const FloatP &zDepth)
{
    XYZColorP xyzP = SWCToXYZ(L, sw);

    // Reject infinite or negative Y/alpha/weight.
    const FloatP Y = xyzP[1];
    MaskP active = (Y >= FloatP(0.f)) && enoki::isfinite(Y)
                   && (alpha >= FloatP(0.f)) && enoki::isfinite(alpha)
                   && (weight >= FloatP(0.f)) && enoki::isfinite(weight);
    if (!enoki::any(active))
        return;

    // Folds alpha into the XYZ.
    if (premultiplyAlpha_)
        {
            xyzP[0] = xyzP[0] * alpha;
            xyzP[1] = xyzP[1] * alpha;
            xyzP[2] = xyzP[2] * alpha;
        }

    // The generating pixel is the one containing the sample position.
    const Int32P px = enoki::floor2int<Int32P>(x);
    const Int32P py = enoki::floor2int<Int32P>(y);

    const Int32P xStartP(xStart_), yStartP(yStart_), xCountP(xCount_);
    const Int32P maxXP(xStart_ + xCount_ - 1), maxYP(yStart_ + yCount_ - 1);
    MaskP ok = active && (px >= xStartP) && (px <= maxXP) && (py >= yStartP)
               && (py <= maxYP);
    if (!enoki::any(ok))
        return;

    BufferSet &bs = Active();
    const Int32P nIdxP(int(bs.bX.size()) - 1);
    // Clamp so masked lanes never form out of range addresses.
    const Int32P idx = enoki::clamp((py - yStartP) * xCountP + (px - xStartP),
                                    Int32P(0), nIdxP);

    float *bufX = bs.bX.data();
    float *bufY = bs.bY.data();
    float *bufZ = bs.bZ.data();
    float *bufA = bs.bAlpha.data();
    float *bufW = bs.bW.data();

    enoki::scatter_add(bufX, weight * xyzP[0], idx, ok);
    enoki::scatter_add(bufY, weight * xyzP[1], idx, ok);
    enoki::scatter_add(bufZ, weight * xyzP[2], idx, ok);
    enoki::scatter_add(bufA, alpha * weight, idx, ok);
    enoki::scatter_add(bufW, weight, idx, ok);

    // Unweighted average of first hit distances.
    if (!zV_.empty())
        {
            const MaskP zok
                = ok && (zDepth > FloatP(0.f)) && enoki::isfinite(zDepth);
            if (enoki::any(zok))
                {
                    float *pzV = zV_.data();
                    float *pzW = zW_.data();
                    enoki::scatter_add(pzV, zDepth, idx, zok);
                    enoki::scatter_add(pzW, FloatP(1.f), idx, zok);
                }
        }
}

void
FlexImageFilm::SetIndirectXYZ(const float *xyz3PerPixel)
{
    BufferSet &bs = Active();
    if (bs.iRGB.empty() || !xyz3PerPixel)
        return;
    if (bs.iPriorWeight > 0.0 && !bs.iPrior.empty())
        {
            // The resumed prior (weight = its pass count at load) and
            // this session's estimate (weight = passes completed so far).
            const double wNew
                = std::max<uint64_t>(bs.iPasses, 1u);
            const float a
                = float(bs.iPriorWeight / (bs.iPriorWeight + wNew));
            const size_t n = bs.iRGB.size();
            for (size_t i = 0; i < n; ++i)
                bs.iRGB[i]
                    = a * bs.iPrior[i] + (1.f - a) * xyz3PerPixel[i];
            return;
        }
    // Replace.
    std::memcpy(bs.iRGB.data(), xyz3PerPixel, bs.iRGB.size() * sizeof(float));
}

void
FlexImageFilm::SplatLight(const FloatP &x, const FloatP &y,
                          const SWCSpectrumP &L, const SpectrumWavelengthsP &sw,
                          MaskP active)
{
    XYZColorP xyzP = SWCToXYZ(L, sw);
    const FloatP Y = xyzP[1];
    MaskP ok = active && (Y >= FloatP(0.f)) && enoki::isfinite(Y);
    if (!enoki::any(ok))
        return;

    BufferSet &bs = Active();
    if (bs.lXYZ.empty())
        return;

    const Int32P px = enoki::floor2int<Int32P>(x);
    const Int32P py = enoki::floor2int<Int32P>(y);
    const Int32P xStartP(xStart_), yStartP(yStart_), xCountP(xCount_);
    const Int32P maxXP(xStart_ + xCount_ - 1), maxYP(yStart_ + yCount_ - 1);
    ok = ok && (px >= xStartP) && (px <= maxXP) && (py >= yStartP)
         && (py <= maxYP);
    if (!enoki::any(ok))
        return;

    const Int32P nIdxP(int(bs.bX.size()) - 1);
    const Int32P idx = enoki::clamp((py - yStartP) * xCountP + (px - xStartP),
                                    Int32P(0), nIdxP);

    // Interleaved RGB at kStride floats per pixel.
    float *pL = bs.lXYZ.data();
    const Int32P sIdx = idx * Int32P(BufferSet::kStride);
    enoki::scatter_add(pL + BufferSet::LX, xyzP[0], sIdx, ok);
    enoki::scatter_add(pL + BufferSet::LY, xyzP[1], sIdx, ok);
    enoki::scatter_add(pL + BufferSet::LZ, xyzP[2], sIdx, ok);
}

void
FlexImageFilm::Merge(Film *other)
{
    FlexImageFilm *o = dynamic_cast<FlexImageFilm *>(other);
    if (!o || o == this)
        return;

    // One lock per merge.
    std::lock_guard<std::mutex> lock(mergeMutex_);

    if (o->xCount_ != xCount_ || o->yCount_ != yCount_ || o->xStart_ != xStart_
        || o->yStart_ != yStart_)
        {
            LOG(LUX_ERROR, LUX_ILLSTATE)
                << "FlexImageFilm::Merge resolution/crop mismatch";
            return;
        }

    // Pairwise over sets.
    const size_t nsets = std::min(groups_.size(), o->groups_.size());
    for (size_t g = 0; g < nsets; ++g)
        {
            BufferSet &d = groups_[g];
            const BufferSet &s = o->groups_[g];
            const size_t n = d.bX.size();
            for (size_t i = 0; i < n; ++i)
                {
                    d.bX[i] += s.bX[i];
                    d.bY[i] += s.bY[i];
                    d.bZ[i] += s.bZ[i];
                    d.bAlpha[i] += s.bAlpha[i];
                    d.bW[i] += s.bW[i];
                }
            // lXYZ is a raw accumulator so sum it, and sum the sample
            // counts that normalize CompositePixel.
            if (!d.lXYZ.empty() && s.lXYZ.size() == d.lXYZ.size())
                for (size_t i = 0; i < d.lXYZ.size(); ++i)
                    d.lXYZ[i] += s.lXYZ[i];
            AtomicFetchAdd(
                d.samples, s.samples.load(std::memory_order_relaxed));
            // iRGB is a normalized estimate: pass-weighted average.
            if (!d.iRGB.empty() && s.iRGB.size() == d.iRGB.size())
                {
                    const double wNew = double(s.iPasses);
                    if (wNew > 0.0)
                        {
                            const double wOld = double(d.iPasses);
                            const float a = float(wOld / (wOld + wNew));
                            for (size_t i = 0; i < d.iRGB.size(); ++i)
                                d.iRGB[i]
                                    = a * d.iRGB[i] + (1.f - a) * s.iRGB[i];
                        }
                    d.iPasses += s.iPasses;
                }
        }
    // Depth is film level; sum the accumulators.
    if (!zV_.empty() && o->zV_.size() == zV_.size())
        for (size_t i = 0; i < zV_.size(); ++i)
            {
                zV_[i] += o->zV_[i];
                zW_[i] += o->zW_[i];
            }
    AtomicFetchAdd(totalCommitted_,
                   o->totalCommitted_.load(std::memory_order_relaxed));
}

float *
FlexImageFilm::GetZBuffer()
{
    if (zV_.empty())
        return nullptr;
    const size_t n = zV_.size();
    zFlat_.resize(n);
    for (size_t i = 0; i < n; ++i)
        zFlat_[i] = zW_[i] > 0.f ? zV_[i] / zW_[i] : 0.f;
    return zFlat_.data();
}

void
FlexImageFilm::BuildZPlane(std::vector<float> &z) const
{
    const size_t n = zV_.size();
    z.assign(n, 0.f);
    if (zbufNormalization_ != 2) // only MinMax transforms, as legacy
        {
            for (size_t i = 0; i < n; ++i)
                z[i] = zW_[i] > 0.f ? zV_[i] / zW_[i] : 0.f;
            return;
        }
    float mn = FLT_MAX, mx = 0.f;
    for (size_t i = 0; i < n; ++i)
        {
            if (zW_[i] <= 0.f)
                continue;
            const float d = zV_[i] / zW_[i];
            mn = std::min(mn, d);
            mx = std::max(mx, d);
        }
    const float span = mx - mn;
    for (size_t i = 0; i < n; ++i)
        z[i] = (zW_[i] > 0.f && span > 0.f) ? (zV_[i] / zW_[i] - mn) / span
                                            : 0.f;
}

void
FlexImageFilm::GetPixelNormalized(int x, int y, float xyz[3],
                                  float *alpha) const
{
    xyz[0] = xyz[1] = xyz[2] = 0.f;
    if (alpha)
        *alpha = 0.f;

    const int ix = x - xStart_;
    const int iy = y - yStart_;
    if (ix < 0 || ix >= xCount_ || iy < 0 || iy >= yCount_)
        return;

    const size_t idx = size_t(iy) * xCount_ + size_t(ix);

    const SnapshotColor sc = MakeSnapshotColor();
    float a = 0.f;
    const XYZColor c = CompositePixel(groups_, sc, idx, a);
    xyz[0] = c[0];
    xyz[1] = c[1];
    xyz[2] = c[2];
    if (alpha)
        *alpha = a;
}

// -----------------------------------------------------------------------
// Display pipeline
// -----------------------------------------------------------------------

void
FlexImageFilm::CreateFrameBuffer()
{
    const size_t n = size_t(xres_) * size_t(yres_);
    if (frameBuffer_.size() != n * 3)
        frameBuffer_.assign(n * 3, 0);
    if (floatFrameBuffer_.size() != n * 3)
        floatFrameBuffer_.assign(n * 3, 0.f);
    if (alphaBuffer_.size() != n)
        alphaBuffer_.assign(n, 0.f);
}

unsigned char *
FlexImageFilm::GetFrameBuffer()
{
    CreateFrameBuffer();
    return frameBuffer_.data();
}

float *
FlexImageFilm::GetFloatFrameBuffer()
{
    CreateFrameBuffer();
    return floatFrameBuffer_.data();
}

float *
FlexImageFilm::GetAlphaBuffer()
{
    CreateFrameBuffer();
    return alphaBuffer_.data();
}

std::unique_ptr<ToneMap>
FlexImageFilm::BuildToneMap() const
{
    const char *name = nullptr;
    switch (tonemapKernel_)
        {
        case TMK_REINHARD:
            name = "reinhard";
            break;
        case TMK_LINEAR:
            name = "linear";
            break;
        case TMK_CONTRAST:
            name = "contrast";
            break;
        case TMK_MAXWHITE:
            name = "maxwhite";
            break;
        case TMK_AUTOLINEAR:
            name = "autolinear";
            break;
        default:
            break;
        }

    if (!name)
        {
            if (!tonemapWarned_)
                {
                    tonemapWarned_ = true;
                    LOG(LUX_WARNING, LUX_BADTOKEN)
                        << "Tonemap kernel id " << tonemapKernel_
                        << " is not implemented in lux2. Using \"autolinear\".";
                }
            name = "autolinear";
        }

    // Each op reads only the parameters it needs.
    ParamSet ps;
    ps.AddFloat("gamma", &linearGamma_, 1);
    ps.AddFloat("sensitivity", &linearSensitivity_, 1);
    ps.AddFloat("exposure", &linearExposure_, 1);
    ps.AddFloat("fstop", &linearFStop_, 1);
    ps.AddFloat("prescale", &reinhardPreScale_, 1);
    ps.AddFloat("postscale", &reinhardPostScale_, 1);
    ps.AddFloat("burn", &reinhardBurn_, 1);
    ps.AddFloat("ywa", &contrastYwa_, 1);
    return MakeToneMap(name, ps);
}

ColorAdaptator
FlexImageFilm::ComputeConvert(const ColorSystem &cs, const XYZColor &white,
                              const GroupModifier &m) const
{
    // ComputeGroupScale.
    ColorAdaptator conv(white, cs.ToXYZ(m.rgbScale));
    if (m.temperature > 0.f)
        {
            XYZColor c = BlackbodyToXYZ(m.temperature);
            c /= c[1]; // normalize by Y
            conv = conv * ColorAdaptator(white, c);
        }
    conv *= m.globalScale;
    return conv;
}

FlexImageFilm::SnapshotColor
FlexImageFilm::MakeSnapshotColor() const
{
    SnapshotColor sc;
    sc.cs = ColorSystem(csRed_[0], csRed_[1], csGreen_[0], csGreen_[1],
                        csBlue_[0], csBlue_[1], csWhite_[0], csWhite_[1], 1.f);
    sc.white = sc.cs.ToXYZ(RGBColor(1.f));
    sc.converts.reserve(groups_.size());
    for (size_t g = 0; g < groups_.size(); ++g)
        {
            const GroupModifier &m
                = (g < gmod_.size()) ? gmod_[g] : GroupModifier{};
            sc.converts.push_back(ComputeConvert(sc.cs, sc.white, m));
        }
    return sc;
}

XYZColor
FlexImageFilm::CompositePixel(const std::vector<BufferSet> &sets,
                              const SnapshotColor &sc, size_t idx,
                              float &alpha) const
{
    // For G == 1 with an identity convert this reduces to bX/W.
    XYZColor acc(0.f);
    float aSum = 0.f;
    int started = 0;
    for (size_t g = 0; g < sets.size(); ++g)
        {
            const BufferSet &s = sets[g];
            const float w = s.bW[idx];
            if (w == 0.f)
                continue;
            const float inv = 1.f / w;
            // Alpha is the average over every started set.
            aSum += s.bAlpha[idx] * inv;
            ++started;
            // Color contributes only from enabled groups.
            if (g >= gmod_.size() || !gmod_[g].enable)
                continue;
            const XYZColor c(s.bX[idx] * inv, s.bY[idx] * inv, s.bZ[idx] * inv);
            acc += GroupConvertIsIdentity(g) ? c : sc.converts[g].Adapt(c);
        }
    // Light tracing contribution.
    if (!sets.empty() && !sets[0].lXYZ.empty())
        {
            for (size_t g = 0; g < sets.size(); ++g)
                {
                    if (g >= gmod_.size() || !gmod_[g].enable)
                        continue;
                    const BufferSet &s = sets[g];
                    if (s.lXYZ.empty())
                        continue;
                    const double ns = s.samples.load(std::memory_order_relaxed);
                    if (ns <= 0.0)
                        continue;
                    const float inv = float(1.0 / ns);
                    const float *p = &s.lXYZ[idx * BufferSet::kStride];
                    const float lx = p[BufferSet::LX];
                    const float ly = p[BufferSet::LY];
                    const float lz = p[BufferSet::LZ];
                    XYZColor lc(lx * inv, ly * inv, lz * inv);
                    acc += GroupConvertIsIdentity(g) ? lc
                                                     : sc.converts[g].Adapt(lc);
                }
        }
    // Indirect radiance estimate added after normalization.
    for (size_t g = 0; g < sets.size(); ++g)
        {
            const BufferSet &s = sets[g];
            if (s.iRGB.empty() || g >= gmod_.size() || !gmod_[g].enable)
                continue;
            const float *p = &s.iRGB[idx * BufferSet::kIndStride];
            const XYZColor ic(p[0], p[1], p[2]);
            acc += GroupConvertIsIdentity(g) ? ic : sc.converts[g].Adapt(ic);
        }
    alpha = started > 0 ? aSum / float(started) : 0.f;
    return acc;
}

void
FlexImageFilm::SnapshotAccum(std::vector<BufferSet> &out) const
{
    // Bulk copy.
    out = groups_;
}

void
FlexImageFilm::RebuildCameraResponse()
{
    // Only the finished pointer is swapped in.
    std::shared_ptr<CameraResponse> crf;
    if (cameraResponseEnabled_ && !cameraResponseFile_.empty())
        crf = std::make_shared<CameraResponse>(cameraResponseFile_);

    std::lock_guard<std::mutex> lock(crfMutex_);
    cameraResponse_ = std::move(crf);
}

namespace
{
// The channels that accumulate linearly and therefore sum across
// nodes when combining snapshots.
template <class Set, class F>
void
ForEachSummed(Set &s, F &&f)
{
    f(s.bX);
    f(s.bY);
    f(s.bZ);
    f(s.bAlpha);
    f(s.bW);
    f(s.lXYZ);
}

// Read a trivially copyable value from a byte cursor.
template <class T>
T
Take(const std::byte *&p)
{
    T v;
    std::memcpy(&v, p, sizeof v);
    p += sizeof v;
    return v;
}
} // namespace

size_t
FlexImageFilm::SnapshotBytes() const
{
    // totalCommitted_, then each group set, then the Z block.
    size_t bytes
        = sizeof(double) + sizeof(uint32_t) + 2 * zV_.size() * sizeof(float);
    for (const BufferSet &s : groups_)
        {
            bytes += sizeof(uint64_t); // iPasses
            bytes += sizeof(double);   // samples
            ForEachSummed(s,
                          [&](auto &v) { bytes += v.size() * sizeof(float); });
            bytes += s.iRGB.size() * sizeof(float);
        }
    return bytes;
}

void
FlexImageFilm::ExportSnapshot(std::byte *p) const
{
    auto put = [&](const void *src, size_t n)
        {
            std::memcpy(p, src, n);
            p += n;
        };
    const double total = totalCommitted_.load(std::memory_order_relaxed);
    put(&total, sizeof total);
    for (const BufferSet &s : groups_)
        {
            put(&s.iPasses, sizeof s.iPasses);
            const double samples = s.samples.load(std::memory_order_relaxed);
            put(&samples, sizeof samples);
            ForEachSummed(s, [&](auto &v)
                              { put(v.data(), v.size() * sizeof(float)); });
            put(s.iRGB.data(), s.iRGB.size() * sizeof(float));
        }
    const uint32_t zn = uint32_t(zV_.size());
    put(&zn, sizeof zn);
    put(zV_.data(), zV_.size() * sizeof(float));
    put(zW_.data(), zW_.size() * sizeof(float));
}

void
FlexImageFilm::CaptureResumeBase()
{
    // Only meaningful once, right after the master resumes. Workers render
    // clean and export pure increments; CombineSnapshots adds them to this
    // base so the resumed beauty is weighted exactly once.
    resumeBaseTotal_ = totalCommitted_.load(std::memory_order_relaxed);
    resumeBase_ = groups_;
}

void
FlexImageFilm::CombineSnapshots(const std::vector<const std::byte *> &nodes)
{
    std::lock_guard<std::mutex> lock(writeMutex_);
    std::vector<const std::byte *> cur(nodes.begin(), nodes.end());

    // The master holds the resumed base; worker snapshots are increments.
    double total = resumeBaseTotal_;
    for (auto &p : cur)
        total += Take<double>(p);
    totalCommitted_.store(total, std::memory_order_relaxed);

    std::vector<uint64_t> passes(cur.size());
    for (size_t gi = 0; gi < groups_.size(); ++gi)
        {
            BufferSet &d = groups_[gi];
            d.iPasses = 0;
            double gSamples = 0.0;
            for (size_t k = 0; k < cur.size(); ++k)
                {
                    d.iPasses += passes[k] = Take<uint64_t>(cur[k]);
                    gSamples += Take<double>(cur[k]);
                }

            // Seed from the resumed base (beauty/light sums), else zero.
            if (gi < resumeBase_.size())
                {
                    const BufferSet &base = resumeBase_[gi];
                    d.bX = base.bX;
                    d.bY = base.bY;
                    d.bZ = base.bZ;
                    d.bAlpha = base.bAlpha;
                    d.bW = base.bW;
                    d.lXYZ = base.lXYZ;
                    gSamples += base.samples.load(std::memory_order_relaxed);
                    // The resumed indirect estimate carries its own weight.
                    const uint64_t baseIPasses = base.iPasses;
                    d.iPasses += baseIPasses;
                    const float ab = d.iPasses
                                         ? float(double(baseIPasses) /
                                                 double(d.iPasses))
                                         : 0.f;
                    if (!base.iRGB.empty() && base.iRGB.size() == d.iRGB.size())
                        for (size_t i = 0; i < d.iRGB.size(); ++i)
                            d.iRGB[i] = ab * base.iRGB[i];
                    else
                        std::fill(d.iRGB.begin(), d.iRGB.end(), 0.f);
                }
            else
                {
                    ForEachSummed(d, [](auto &v)
                                  { std::fill(v.begin(), v.end(), 0.f); });
                    std::fill(d.iRGB.begin(), d.iRGB.end(), 0.f);
                }
            d.samples.store(gSamples, std::memory_order_relaxed);

            for (size_t k = 0; k < cur.size(); ++k)
                {
                    auto &p = cur[k];
                    ForEachSummed(d,
                                  [&](auto &v)
                                      {
                                          for (float &x : v)
                                              x += Take<float>(p);
                                      });

                    // iRGB is a normalized estimate so average weighted by each
                    // node's pass count.
                    const float w
                        = d.iPasses
                              ? float(double(passes[k]) / double(d.iPasses))
                              : 0.f;
                    for (float &x : d.iRGB)
                        x += w * Take<float>(p);
                }
        }

    // Depth accumulators trail each node's groups.
    std::fill(zV_.begin(), zV_.end(), 0.f);
    std::fill(zW_.begin(), zW_.end(), 0.f);
    for (size_t k = 0; k < cur.size(); ++k)
        {
            auto &p = cur[k];
            const uint32_t zn = Take<uint32_t>(p);
            if (zV_.size() == zn)
                {
                    for (size_t i = 0; i < zn; ++i)
                        zV_[i] += Take<float>(p);
                    for (size_t i = 0; i < zn; ++i)
                        zW_[i] += Take<float>(p);
                }
            else
                p += size_t(zn) * 2 * sizeof(float);
        }
}

// Separable convolution with the pixel integrated filter kernel.
void
FlexImageFilm::FilterGrid(const std::vector<float> &in,
                          const std::vector<float> &gx,
                          const std::vector<float> &gy,
                          std::vector<float> &out) const
{
    const int w = xCount_, h = yCount_;
    const size_t n = size_t(w) * size_t(h);
    const int rx = int(gx.size()) / 2;
    const int ry = int(gy.size()) / 2;

    // Horizontal pass.
    std::vector<float> tmp(n, 0.f);
    for (int y = 0; y < h; ++y)
        {
            const size_t row = size_t(y) * w;
            for (int x = 0; x < w; ++x)
                {
                    float s = 0.f;
                    for (int k = -rx; k <= rx; ++k)
                        {
                            const int sx = std::clamp(x + k, 0, w - 1);
                            s += gx[size_t(k + rx)] * in[row + size_t(sx)];
                        }
                    tmp[row + size_t(x)] = s;
                }
        }

    // Vertical pass.
    out.assign(n, 0.f);
    for (int y = 0; y < h; ++y)
        {
            for (int x = 0; x < w; ++x)
                {
                    float s = 0.f;
                    for (int k = -ry; k <= ry; ++k)
                        {
                            const int sy = std::clamp(y + k, 0, h - 1);
                            s += gy[size_t(k + ry)]
                                 * tmp[size_t(sy) * w + size_t(x)];
                        }
                    out[size_t(y) * w + size_t(x)] = s;
                }
        }
}

bool
FlexImageFilm::BuildDisplayImage(std::vector<RGBColor> &rgb,
                                 std::vector<float> &alpha, bool applyTonemap,
                                 const std::vector<BufferSet> &sets) const
{
    const size_t nPix = size_t(xCount_) * size_t(yCount_);
    rgb.resize(nPix);
    alpha.assign(nPix, 0.f);

    // One color setup for the whole snapshot.
    const SnapshotColor sc = MakeSnapshotColor();

    std::vector<XYZColor> xyz(nPix, XYZColor(0.f));
    for (size_t i = 0; i < nPix; ++i)
        xyz[i] = CompositePixel(sets, sc, i, alpha[i]);

    // Recover straight color for the tonemapper.
    if (premultiplyAlpha_)
        {
            for (size_t i = 0; i < nPix; ++i)
                {
                    if (alpha[i] > 0.f)
                        xyz[i] /= alpha[i];
                }
        }

    const FilmEffectContext fctx{ xres_,   yres_,   xStart_,
                                  yStart_, xCount_, yCount_ };
    // Denoising needs the pixel means before filtering.
    if (applyTonemap)
        {
            for (const auto &e : effects_)
                if (e->Stage() == FilmEffectStage::kPreFilterXYZ)
                    e->ApplyXYZ(xyz, fctx);
        }

    // Convolve the pixel means with the filter g = h (x) box.
    if (filter_->GetXWidth() > 0.5f || filter_->GetYWidth() > 0.5f)
        {
            const std::vector<float> gx = filter_->PixelIntegratedWeightsX();
            const std::vector<float> gy = filter_->PixelIntegratedWeightsY();
            std::vector<float> ch(nPix), fo;
            for (int c = 0; c < 3; ++c)
                {
                    for (size_t i = 0; i < nPix; ++i)
                        ch[i] = xyz[i][c];
                    FilterGrid(ch, gx, gy, fo);
                    for (size_t i = 0; i < nPix; ++i)
                        xyz[i][c] = fo[i];
                }
            FilterGrid(alpha, gx, gy, fo);
            alpha.swap(fo);
        }

    // Post processing effects run only on the imaging pass.
    if (applyTonemap)
        {
            for (const auto &e : effects_)
                if (e->Stage() == FilmEffectStage::kPreToneMapXYZ)
                    e->ApplyXYZ(xyz, fctx);
        }

    if (applyTonemap)
        {
            std::unique_ptr<ToneMap> tm = BuildToneMap();
            if (tm)
                tm->Map(xyz, xCount_, yCount_, 1.f);
        }

    // Snapshot the cached response.
    std::shared_ptr<const CameraResponse> crf;
    if (applyTonemap && cameraResponseEnabled_)
        {
            std::lock_guard<std::mutex> lock(crfMutex_);
            crf = cameraResponse_;
        }

    for (size_t i = 0; i < nPix; ++i)
        rgb[i] = sc.cs.ToRGBConstrained(xyz[i]);

    // Lens effects (aberration, vignetting) run before the camera
    // response because they happen at the lens, "in front" of the emulsion.
    if (applyTonemap)
        {
            for (const auto &e : effects_)
                if (e->Stage() == FilmEffectStage::kPostRGB)
                    e->ApplyRGB(rgb, fctx);
        }

    if (crf && crf->validFile)
        {
            for (size_t i = 0; i < nPix; ++i)
                crf->Map(rgb[i]);
        }
    return true;
}

bool
FlexImageFilm::WriteEXRRGBA(const std::string &out, bool useHalfFloat,
                            int compressionType,
                            const std::vector<RGBColor> &rgb,
                            const std::vector<float> &alpha) const
{
    if (zV_.empty())
        return WriteOpenEXRImage(3, useHalfFloat, compressionType, out, rgb,
                                 alpha, xCount_, yCount_, xres_, yres_, xStart_,
                                 yStart_);

    std::vector<float> z;
    BuildZPlane(z);
    const size_t nPix = size_t(xCount_) * size_t(yCount_);
    std::vector<float> r(nPix), g(nPix), b(nPix);
    for (size_t i = 0; i < nPix; ++i)
        {
            r[i] = rgb[i][0];
            g[i] = rgb[i][1];
            b[i] = rgb[i][2];
        }
    std::vector<EXRChannel> chans = { { "R", r.data() },
                                      { "G", g.data() },
                                      { "B", b.data() },
                                      { "A", alpha.data() },
                                      { "Z", z.data() } };
    return WriteOpenEXRChannels(useHalfFloat, compressionType, out, chans,
                                xCount_, yCount_, xres_, yres_, xStart_,
                                yStart_);
}

bool
FlexImageFilm::WriteGroupEXR(const std::vector<BufferSet> &sets) const
{
    const size_t nPix = size_t(xCount_) * size_t(yCount_);
    const ColorSystem cs(csRed_[0], csRed_[1], csGreen_[0], csGreen_[1],
                         csBlue_[0], csBlue_[1], csWhite_[0], csWhite_[1], 1.f);
    const XYZColor white = cs.ToXYZ(RGBColor(1.f));

    // Beauty reflects GUI state (composite with per-group convert).
    std::vector<RGBColor> beautyRgb;
    std::vector<float> alpha;
    BuildDisplayImage(beautyRgb, alpha, false, sets);
    if (!premultiplyAlpha_)
        for (size_t i = 0; i < nPix; ++i)
            beautyRgb[i] *= alpha[i];

    // A group is exported when enabled and non-empty.
    std::vector<int> exportGroups;
    for (size_t g = 0; g < sets.size(); ++g)
        {
            if (g < gmod_.size() && !gmod_[g].enable)
                continue;
            bool any = false;
            for (size_t i = 0; i < nPix; ++i)
                if (sets[g].bW[i] != 0.f)
                    {
                        any = true;
                        break;
                    }
            if (any)
                exportGroups.push_back(int(g));
        }

    // Reserve each channel in the vector so .data() stays stable.
    std::vector<std::vector<float>> planes;
    planes.reserve(3 + 1 + 3 * exportGroups.size());
    std::vector<EXRChannel> chans;
    chans.reserve(planes.capacity());
    auto addPlane = [&](const std::string &nm, std::vector<float> &&p)
        {
            planes.push_back(std::move(p));
            chans.push_back({ nm, planes.back().data() });
        };

    {
        std::vector<float> r(nPix), g(nPix), b(nPix);
        for (size_t i = 0; i < nPix; ++i)
            {
                r[i] = beautyRgb[i][0];
                g[i] = beautyRgb[i][1];
                b[i] = beautyRgb[i][2];
            }
        addPlane("beauty.R", std::move(r));
        addPlane("beauty.G", std::move(g));
        addPlane("beauty.B", std::move(b));
    }
    addPlane("A", std::vector<float>(alpha));
    if (!zV_.empty())
        {
            std::vector<float> z;
            BuildZPlane(z);
            addPlane("Z", std::move(z));
        }

    // AOV planes get the same filter as beauty.
    const bool doFilter
        = filter_->GetXWidth() > 0.5f || filter_->GetYWidth() > 0.5f;
    std::vector<float> gx, gy, fo;
    if (doFilter)
        {
            gx = filter_->PixelIntegratedWeightsX();
            gy = filter_->PixelIntegratedWeightsY();
        }

    for (int gi : exportGroups)
        {
            const size_t g = size_t(gi);
            const BufferSet &s = sets[g];
            // Raw radiance by default.
            std::optional<ColorAdaptator> baked;
            if (bakeGroupState_)
                baked = ComputeConvert(cs, white, gmod_[g]);
            std::vector<float> r(nPix), gg(nPix), bb(nPix);
            // Match CompositePixel.
            const double ns = s.samples.load(std::memory_order_relaxed);
            const float lInv = ns > 0.0 ? float(1.0 / ns) : 0.f;
            for (size_t i = 0; i < nPix; ++i)
                {
                    const float w = s.bW[i];
                    XYZColor xyz(0.f);
                    if (w != 0.f)
                        {
                            const float inv = 1.f / w;
                            xyz = XYZColor(s.bX[i] * inv, s.bY[i] * inv,
                                           s.bZ[i] * inv);
                        }
                    if (!s.lXYZ.empty() && lInv > 0.f)
                        {
                            const float *lp
                                = &s.lXYZ[i * BufferSet::kStride];
                            xyz += XYZColor(lp[BufferSet::LX] * lInv,
                                            lp[BufferSet::LY] * lInv,
                                            lp[BufferSet::LZ] * lInv);
                        }
                    if (!s.iRGB.empty())
                        {
                            // Holds XYZ despite the name.
                            const float *ip
                                = &s.iRGB[i * BufferSet::kIndStride];
                            xyz += XYZColor(ip[0], ip[1], ip[2]);
                        }
                    if (w == 0.f && xyz[0] == 0.f && xyz[1] == 0.f
                        && xyz[2] == 0.f)
                        continue;
                    if (baked)
                        xyz = baked->Adapt(xyz);
                    RGBColor rgb = cs.ToRGB(xyz); // raw radiance
                    const float a = w != 0.f && !premultiplyAlpha_
                                        ? s.bAlpha[i] / w
                                        : 1.f;
                    r[i] = rgb[0] * a;
                    gg[i] = rgb[1] * a;
                    bb[i] = rgb[2] * a;
                }
            if (doFilter)
                {
                    FilterGrid(r, gx, gy, fo);
                    r.swap(fo);
                    FilterGrid(gg, gx, gy, fo);
                    gg.swap(fo);
                    FilterGrid(bb, gx, gy, fo);
                    bb.swap(fo);
                }
            const std::string base
                = (gi < int(groupNames_.size()) && !groupNames_[gi].empty())
                      ? groupNames_[gi]
                      : ("group" + std::to_string(gi));
            addPlane(base + ".R", std::move(r));
            addPlane(base + ".G", std::move(gg));
            addPlane(base + ".B", std::move(bb));
        }

    return WriteOpenEXRChannels(writeEXRHalf_, 1, filename_ + ".exr", chans,
                                xCount_, yCount_, xres_, yres_, xStart_,
                                yStart_);
}

void
FlexImageFilm::UpdateFrameBuffer()
{
    CreateFrameBuffer();
    WriteImage(IMAGE_FRAMEBUFFER);
}

bool
FlexImageFilm::WriteImage(ImageType type)
{
    const bool flmOut = (type & IMAGE_FLMOUTPUT) != 0;
    if (!(type & (IMAGE_FILEOUTPUT | IMAGE_FRAMEBUFFER)) && !flmOut)
        return true;

    // Film write. Done first, and outside the imaging lock below:
    // WriteFilmToFile serializes under writeMutex_ itself, so calling it
    // while that lock is held would deadlock (std::mutex is not
    // recursive).
    if (flmOut && writeResumeFlm_)
        WriteFilmToFile(filename_ + ".flm");

    if (!(type & (IMAGE_FILEOUTPUT | IMAGE_FRAMEBUFFER)))
        return true;

    // The viewport and the render thread can both request output.
    std::lock_guard<std::mutex> writeLock(writeMutex_);

    // The last frame gets fresh effect layers before writing.
    if (type & IMAGE_FINAL)
        for (const auto &e : effects_)
            e->ForceUpdate();

    const bool anyFile = (type & IMAGE_FILEOUTPUT) != 0;
    if (!anyFile && !(type & IMAGE_FRAMEBUFFER))
        return true;

    const bool needLinearEXR = anyFile && writeEXR_ && !writeEXRApplyImaging_;

    // Tonemapped output with imaging applied.
    const bool needTonemapped
        = (type & IMAGE_FRAMEBUFFER)
          || (anyFile && ((writeEXR_ && writeEXRApplyImaging_) || writePNG_));
    if (!needLinearEXR && !needTonemapped)
        return true;

    std::vector<BufferSet> sets;
    SnapshotAccum(sets);

    // Straight linear EXR. With multiple light groups, emit a
    // multichannel file.
    if (needLinearEXR)
        {
            if (sets.size() > 1)
                {
                    WriteGroupEXR(sets);
                }
            else
                {
                    std::vector<RGBColor> rgb;
                    std::vector<float> alpha;
                    BuildDisplayImage(rgb, alpha, false, sets);
                    if (!premultiplyAlpha_)
                        {
                            for (size_t i = 0; i < rgb.size(); ++i)
                                rgb[i] *= alpha[i];
                        }
                    WriteEXRRGBA(filename_ + ".exr", writeEXRHalf_, 1, rgb,
                                 alpha);
                }
        }

    if (!needTonemapped)
        return true;

    std::vector<RGBColor> rgb;
    std::vector<float> alpha;
    BuildDisplayImage(rgb, alpha, true, sets);

    if (anyFile && writeEXR_ && writeEXRApplyImaging_)
        {
            std::vector<RGBColor> exrRgb = rgb;
            if (!premultiplyAlpha_)
                {
                    for (size_t i = 0; i < exrRgb.size(); ++i)
                        exrRgb[i] *= alpha[i];
                }
            WriteEXRRGBA(filename_ + ".exr", writeEXRHalf_, 1, exrRgb, alpha);
        }

    const ColorSystem cs(csRed_[0], csRed_[1], csGreen_[0], csGreen_[1],
                         csBlue_[0], csBlue_[1], csWhite_[0], csWhite_[1], 1.f);
    const float invGamma = 1.f / gamma_;

    // LDR output and the display buffer.
    std::vector<RGBColor> displayRgb(rgb.size());
    for (size_t i = 0; i < rgb.size(); ++i)
        displayRgb[i] = cs.Limit(rgb[i], ldrClampMethod_).Pow(invGamma);

    if (anyFile && writePNG_)
        {
            WritePngImage(2, writePNG16_, filename_ + ".png", displayRgb, alpha,
                          xCount_, yCount_, xres_, yres_, xStart_, yStart_, cs,
                          gamma_);
        }

    if (type & IMAGE_FRAMEBUFFER)
        {
            CreateFrameBuffer();
            size_t i = 0;
            for (int y = yStart_; y < yStart_ + yCount_; ++y)
                {
                    for (int x = xStart_; x < xStart_ + xCount_; ++x, ++i)
                        {
                            const size_t off = size_t(y) * xres_ + size_t(x);
                            const RGBColor limited
                                = cs.Limit(rgb[i], ldrClampMethod_);
                            floatFrameBuffer_[3 * off] = limited[0];
                            floatFrameBuffer_[3 * off + 1] = limited[1];
                            floatFrameBuffer_[3 * off + 2] = limited[2];

                            const RGBColor &g = displayRgb[i];
                            frameBuffer_[3 * off] = static_cast<unsigned char>(
                                enoki::clamp(255.f * g[0], 0.f, 255.f));
                            frameBuffer_[3 * off + 1]
                                = static_cast<unsigned char>(
                                    enoki::clamp(255.f * g[1], 0.f, 255.f));
                            frameBuffer_[3 * off + 2]
                                = static_cast<unsigned char>(
                                    enoki::clamp(255.f * g[2], 0.f, 255.f));

                            alphaBuffer_[off] = alpha[i];
                        }
                }
        }
    return true;
}

bool
FlexImageFilm::SaveEXR(const std::string &name, bool useHalfFloat,
                       bool includeZBuffer, int compressionType,
                       bool tonemapped)
{
    if (includeZBuffer && zV_.empty())
        LOG(LUX_WARNING, LUX_UNIMPLEMENT)
            << "luxSaveEXR includeZBuffer: no Z-buffer enabled on this "
               "film (set \"write_exr_ZBuf\" \"true\")";

    std::lock_guard<std::mutex> writeLock(writeMutex_);
    std::vector<BufferSet> sets;
    SnapshotAccum(sets);

    std::vector<RGBColor> rgb;
    std::vector<float> alpha;
    if (!BuildDisplayImage(rgb, alpha, tonemapped, sets))
        return false;
    if (!premultiplyAlpha_)
        {
            for (size_t i = 0; i < rgb.size(); ++i)
                rgb[i] *= alpha[i];
        }

    const std::string out = name.empty() ? (filename_ + ".exr") : name;
    return WriteEXRRGBA(out, useHalfFloat, compressionType, rgb, alpha);
}

// -----------------------------------------------------------------------
// Film I/O
// -----------------------------------------------------------------------

namespace
{
// The parameter list, in order.
const luxComponentParameters kFlmScalarParams[] = {
    LUX_FILM_TM_TONEMAPKERNEL,      LUX_FILM_TM_REINHARD_PRESCALE,
    LUX_FILM_TM_REINHARD_POSTSCALE, LUX_FILM_TM_REINHARD_BURN,
    LUX_FILM_TM_LINEAR_SENSITIVITY, LUX_FILM_TM_LINEAR_EXPOSURE,
    LUX_FILM_TM_LINEAR_FSTOP,       LUX_FILM_TM_LINEAR_GAMMA,
    LUX_FILM_TM_CONTRAST_YWA,       LUX_FILM_LDR_CLAMP_METHOD,
    LUX_FILM_TORGB_X_WHITE,         LUX_FILM_TORGB_Y_WHITE,
    LUX_FILM_TORGB_X_RED,           LUX_FILM_TORGB_Y_RED,
    LUX_FILM_TORGB_X_GREEN,         LUX_FILM_TORGB_Y_GREEN,
    LUX_FILM_TORGB_X_BLUE,          LUX_FILM_TORGB_Y_BLUE,
    LUX_FILM_TORGB_GAMMA,           LUX_FILM_CAMERA_RESPONSE_ENABLED,
};
// String param that sits between the scalar block and bloom.
constexpr luxComponentParameters kFlmCameraResponseFile
    = LUX_FILM_CAMERA_RESPONSE_FILE;
const luxComponentParameters kFlmPostStringScalars[] = {
    LUX_FILM_UPDATEBLOOMLAYER,   LUX_FILM_DELETEBLOOMLAYER,
    LUX_FILM_BLOOMRADIUS,        LUX_FILM_BLOOMWEIGHT,
    LUX_FILM_VIGNETTING_ENABLED, LUX_FILM_VIGNETTING_SCALE,
    LUX_FILM_ABERRATION_ENABLED, LUX_FILM_ABERRATION_AMOUNT,
    LUX_FILM_UPDATEGLARELAYER,   LUX_FILM_DELETEGLARELAYER,
    LUX_FILM_GLARE_AMOUNT,       LUX_FILM_GLARE_RADIUS,
    LUX_FILM_GLARE_BLADES,       LUX_FILM_GLARE_THRESHOLD,
    LUX_FILM_GLARE_MAP,
};
const luxComponentParameters kFlmGlareStrings[] = {
    LUX_FILM_GLARE_PUPIL,
    LUX_FILM_GLARE_LASHES,
};
const luxComponentParameters kFlmDenoiseScalars[] = {
    LUX_FILM_NOISE_CHIU_ENABLED,       LUX_FILM_NOISE_CHIU_RADIUS,
    LUX_FILM_NOISE_CHIU_INCLUDECENTER, LUX_FILM_NOISE_GREYC_ENABLED,
    LUX_FILM_NOISE_GREYC_AMPLITUDE,    LUX_FILM_NOISE_GREYC_NBITER,
    LUX_FILM_NOISE_GREYC_SHARPNESS,    LUX_FILM_NOISE_GREYC_ANISOTROPY,
    LUX_FILM_NOISE_GREYC_ALPHA,        LUX_FILM_NOISE_GREYC_SIGMA,
    LUX_FILM_NOISE_GREYC_FASTAPPROX,   LUX_FILM_NOISE_GREYC_GAUSSPREC,
    LUX_FILM_NOISE_GREYC_DL,           LUX_FILM_NOISE_GREYC_DA,
    LUX_FILM_NOISE_GREYC_INTERP,       LUX_FILM_NOISE_GREYC_TILE,
    LUX_FILM_NOISE_GREYC_BTILE,        LUX_FILM_NOISE_GREYC_THREADS,
};
} // namespace

bool
FlexImageFilm::WriteFilmDataToStream(std::ostream &os) const
{
    using namespace flmio;
    Header h;
    h.xRes = static_cast<std::uint32_t>(xCount_);
    h.yRes = static_cast<std::uint32_t>(yCount_);
    h.numGroups = static_cast<std::uint32_t>(groups_.size());
    h.numConfigs = 1;
    h.bufferTypes = { kBufPerPixel };

    auto addFloat = [&](luxComponentParameters id, std::uint32_t index)
        {
            Param p;
            p.type = kParamFloat;
            p.id = static_cast<std::int32_t>(id);
            p.index = index;
            p.fval = GetParameterValue(id, index);
            h.params.push_back(std::move(p));
        };
    auto addString = [&](luxComponentParameters id, std::uint32_t index)
        {
            Param p;
            p.type = kParamString;
            p.id = static_cast<std::int32_t>(id);
            p.index = index;
            p.sval = GetStringParameterValue(id, index);
            h.params.push_back(std::move(p));
        };

    for (luxComponentParameters id : kFlmScalarParams)
        addFloat(id, 0);
    addString(kFlmCameraResponseFile, 0);
    for (luxComponentParameters id : kFlmPostStringScalars)
        addFloat(id, 0);
    for (luxComponentParameters id : kFlmGlareStrings)
        addString(id, 0);
    for (luxComponentParameters id : kFlmDenoiseScalars)
        addFloat(id, 0);
    // Group block, in legacy order.
    for (std::uint32_t g = 0; g < h.numGroups; ++g)
        {
            addFloat(LUX_FILM_LG_SCALE, g);
            addFloat(LUX_FILM_LG_ENABLE, g);
            addFloat(LUX_FILM_LG_SCALE_RED, g);
            addFloat(LUX_FILM_LG_SCALE_GREEN, g);
            addFloat(LUX_FILM_LG_SCALE_BLUE, g);
            addFloat(LUX_FILM_LG_TEMPERATURE, g);
            addString(LUX_FILM_LG_NAME, g);
        }

    GzipWriter gw(os, 4);
    WriteHeader(gw, h);
    if (!gw.ok())
        return false;

    // Merge light tracing and indirect into the beauty Pixel.
    const size_t nPix = size_t(xCount_) * size_t(yCount_);
    std::vector<float> row;
    row.resize(nPix * 5);
    for (size_t g = 0; g < groups_.size(); ++g)
        {
            const BufferSet &s = groups_[g];
            // Each group carries its committed sample count.
            const double gSamples = s.samples.load(std::memory_order_relaxed);
            gw.writeF64(gSamples);
            // Light splats accumulate only during this group's passes!
            const float invP = gSamples > 0.0 ? float(1.0 / gSamples) : 0.f;

            const bool hasLight = !s.lXYZ.empty();
            const size_t n = std::min(nPix, s.bX.size());
            for (size_t i = 0; i < n; ++i)
                {
                    const float w = s.bW[i];
                    float *px = &row[i * 5];
                    px[0] = s.bX[i];
                    px[1] = s.bY[i];
                    px[2] = s.bZ[i];
                    if (hasLight)
                        {
                            px[0] += s.lXYZ[i * BufferSet::kStride + 0] * invP
                                     * w;
                            px[1] += s.lXYZ[i * BufferSet::kStride + 1] * invP
                                     * w;
                            px[2] += s.lXYZ[i * BufferSet::kStride + 2] * invP
                                     * w;
                        }
                    if (!s.iRGB.empty())
                        {
                            // iRGB is already normalized so scale by w.
                            const float *ip
                                = &s.iRGB[i * BufferSet::kIndStride];
                            px[0] += ip[0] * w;
                            px[1] += ip[1] * w;
                            px[2] += ip[2] * w;
                        }
                    px[3] = s.bAlpha[i];
                    px[4] = w;
                }
            // Zero any pixels beyond the buffer size (should not occur).
            for (size_t i = n * 5; i < row.size(); ++i)
                row[i] = 0.f;
            gw.writeFloats(row.data(), nPix * 5);
        }

    // Lux2 extension: discrete light groups and depth.
    {
        gw.writeU32(flmio::kExtMagic);
        gw.writeU32(flmio::kExtVersion);
        gw.writeU32(static_cast<std::uint32_t>(groups_.size()));
        for (const BufferSet &s : groups_)
            {
                const std::uint32_t hasLight = s.lXYZ.empty() ? 0u : 1u;
                gw.writeU32(hasLight);
                if (hasLight)
                    gw.writeFloats(s.lXYZ.data(), s.lXYZ.size());
                const std::uint32_t hasInd = s.iRGB.empty() ? 0u : 1u;
                gw.writeU32(hasInd);
                if (hasInd)
                    gw.writeFloats(s.iRGB.data(), s.iRGB.size());
                // The estimate's weight, so combining files averages by
                // pass count instead of summing.
                gw.writeU64(s.iPasses);
            }
        const std::uint32_t hasZ = zV_.empty() ? 0u : 1u;
        gw.writeU32(hasZ);
        if (hasZ)
            {
                gw.writeU32(static_cast<std::uint32_t>(zV_.size()));
                gw.writeFloats(zV_.data(), zV_.size());
                gw.writeFloats(zW_.data(), zW_.size());
            }
    }
    return gw.ok();
}

unsigned char *
FlexImageFilm::WriteFilmToBuffer(unsigned int &size)
{
    size = 0;
    std::stringstream stream(std::stringstream::in | std::stringstream::out);
    {
        std::lock_guard<std::mutex> writeLock(writeMutex_);
        if (!WriteFilmDataToStream(stream))
            return nullptr;
    }

    const std::string str = stream.str();
    size = static_cast<unsigned int>(str.length());
    unsigned char *buffer = new unsigned char[size];
    std::memcpy(buffer, str.data(), size);
    return buffer;
}

bool
FlexImageFilm::WriteFilmToFile(const std::string &filename)
{
    const std::string tempFilename = filename + ".temp";
    LOG(LUX_INFO, LUX_NOERROR) << "Writing resume film file";

    unsigned int size = 0;
    unsigned char *buffer = WriteFilmToBuffer(size);
    if (!buffer)
        {
            LOG(LUX_ERROR, LUX_SYSTEM)
                << "Failed to serialize resume film for '" << filename << "'";
            return false;
        }

    bool ok = true;
    {
        std::ofstream ofs(tempFilename.c_str(),
                          std::ios_base::out | std::ios_base::binary);
        if (!ofs.good())
            {
                LOG(LUX_ERROR, LUX_SYSTEM)
                    << "Cannot open file '" << tempFilename
                    << "' for writing resume film";
                ok = false;
            }
        else
            {
                ofs.write(reinterpret_cast<const char *>(buffer), size);
                ofs.close();
                ok = ofs.good();
            }
    }
    delete[] buffer;

    if (ok)
        {
            if (std::rename(tempFilename.c_str(), filename.c_str()) != 0)
                {
                    LOG(LUX_ERROR, LUX_SYSTEM)
                        << "Failed to rename new resume film, leaving it as '"
                        << tempFilename << "'";
                }
            else
                {
                    LOG(LUX_INFO, LUX_NOERROR)
                        << "Resume film written to '" << filename << "'";
                }
        }
    return ok;
}

bool
FlexImageFilm::LoadResumeFilm(const std::string &filename)
{
    std::ifstream is(filename.c_str(),
                     std::ios_base::in | std::ios_base::binary);
    if (!is.good())
        {
            LOG(LUX_ERROR, LUX_SYSTEM)
                << "Cannot open resume film '" << filename << "'";
            return false;
        }
    // MergeFilmFromStream validates the header/resolution.
    if (MergeFilmFromStream(is) <= 0.0)
        {
            LOG(LUX_ERROR, LUX_SYSTEM)
                << "Failed to load resume film '" << filename << "'";
            return false;
        }
    return true;
}

double
FlexImageFilm::MergeFilmFromStream(std::istream &stream)
{
    flmio::GzipReader gr(stream);
    flmio::Header h;
    if (!flmio::ReadHeader(gr, h))
        return 0.0;
    if (h.xRes != std::uint32_t(xCount_) || h.yRes != std::uint32_t(yCount_))
        {
            LOG(LUX_ERROR, LUX_SYSTEM)
                << "MergeFilmFromStream resolution mismatch";
            return 0.0;
        }

    // Apply header parameters before accumulating buffers.
    for (const flmio::Param &p : h.params)
        {
            if (p.type == flmio::kParamString)
                SetStringParameterValue(luxComponentParameters(p.id), p.sval,
                                        p.index);
            else
                SetParameterValue(luxComponentParameters(p.id), p.fval,
                                  p.index);
        }

    const size_t nPix = size_t(xCount_) * size_t(yCount_);
    const size_t nsets = std::min(groups_.size(), size_t(h.numGroups));
    double maxSamples = 0.0;
    // Sum of counts for groups present in BOTH file and film.
    double totalReceived = 0.0;
    // The file's whole-film sample count.
    double fileTotal = 0.0;
    // The file's per-group sample counts.
    std::vector<double> fileSamples(size_t(h.numGroups), 0.0);
    // Legacy is INTERLEAVED per pixel.
    std::vector<float> plane;
    plane.resize(nPix * 5);
    // Per-group payload weight, so the extension can unfold the
    // baked light and indirect (bX -= lXYZ*invP_file*w, bX -= iRGB*w).
    std::vector<std::vector<float>> wSnap;

    for (size_t g = 0; g < nsets; ++g)
        {
            double samples = 0.0;
            if (!gr.ReadF64(samples))
                return 0.0;
            maxSamples = std::max(maxSamples, samples);
            totalReceived += samples;
            fileTotal += samples;
            fileSamples[g] = samples;

            BufferSet &d = groups_[g];
            // Restore this group's count.
            AtomicFetchAdd(d.samples, samples);
            // Resolution was validated, so every beauty buffer is nPix long.
            if (!gr.readFloats(plane.data(), nPix * 5))
                return 0.0;
            const size_t n = std::min(nPix, d.bX.size());
            for (size_t i = 0; i < n; ++i)
                {
                    const float *px = &plane[i * 5];
                    d.bX[i] += px[0];
                    d.bY[i] += px[1];
                    d.bZ[i] += px[2];
                    d.bAlpha[i] += px[3];
                    d.bW[i] += px[4];
                }
            if (!d.lXYZ.empty() || !d.iRGB.empty())
                {
                    wSnap.resize(g + 1);
                    std::vector<float> &ws = wSnap[g];
                    ws.assign(nPix, 0.f);
                    for (size_t i = 0; i < n; ++i)
                        ws[i] = plane[i * 5 + 4];
                }
        }
    // Skip any groups present in the file but not in this film.
    for (size_t g = nsets; g < h.numGroups; ++g)
        {
            double samples = 0.0;
            if (!gr.ReadF64(samples))
                break;
            fileTotal += samples;
            fileSamples[g] = samples;
            const size_t floats = nPix * 5;
            plane.resize(floats);
            if (!gr.readFloats(plane.data(), floats))
                break;
        }

    // Lux2 extension: discrete light groups and depth.
    auto readExtension = [&]
        {
            std::uint32_t extMagic = 0;
            if (!gr.ReadU32(extMagic) || extMagic != flmio::kExtMagic)
                return;
            std::uint32_t extVer = 0, extGroups = 0;
            if (!gr.ReadU32(extVer) || !gr.ReadU32(extGroups))
                return;
            const float invPf = fileTotal > 0.0 ? float(1.0 / fileTotal) : 0.f;
            std::vector<float> ltmp, itmp;
            for (std::uint32_t g = 0; g < extGroups; ++g)
                {                    std::uint32_t hasLight = 0;
                    if (!gr.ReadU32(hasLight))
                        return;
                    if (hasLight)
                        {
                            ltmp.assign(nPix * BufferSet::kStride, 0.f);
                            if (!gr.readFloats(ltmp.data(), ltmp.size()))
                                return;
                            // Unfold only when this film tracks light.
                            if (g < nsets && !groups_[g].lXYZ.empty())
                                {
                                    BufferSet &d = groups_[g];
                                    const float *wf = wSnap[g].data();
                                    const size_t n
                                        = std::min(nPix, d.bX.size());
                                    for (size_t i = 0; i < n; ++i)
                                        {
                                            const float *l
                                                = &ltmp[i
                                                        * BufferSet::kStride];
                                            const float ww = wf[i];
                                            d.bX[i]
                                                -= l[BufferSet::LX] * invPf * ww;
                                            d.bY[i]
                                                -= l[BufferSet::LY] * invPf * ww;
                                            d.bZ[i]
                                                -= l[BufferSet::LZ] * invPf * ww;
                                            float *dl = &d.lXYZ[i
                                                                * BufferSet::
                                                                    kStride];
                                            dl[BufferSet::LX] += l[0];
                                            dl[BufferSet::LY] += l[1];
                                            dl[BufferSet::LZ] += l[2];
                                        }
                                }
                        }
                    std::uint32_t hasInd = 0;
                    if (!gr.ReadU32(hasInd))
                        return;
                    if (hasInd)
                        {
                            itmp.assign(nPix * BufferSet::kIndStride, 0.f);
                            if (!gr.readFloats(itmp.data(), itmp.size()))
                                return;
                        }
                    // The estimate's pass count always trails the payload.
                    std::uint64_t fileIPasses = 0;
                    if (!gr.ReadU64(fileIPasses))
                        return;
                    if (hasInd && g < nsets && !groups_[g].iRGB.empty())
                        {
                            BufferSet &d = groups_[g];
                            HugeVector<float> &ir = d.iRGB;
                            const size_t n = std::min(
                                nPix * BufferSet::kIndStride, ir.size());
                            // iRGB is a normalized estimate so combine as a
                            // pass count weighted average.
                            const double wOld = double(d.iPasses);
                            const double wNew = double(fileIPasses);
                            if (wOld + wNew > 0.0)
                                {
                                    const float a
                                        = float(wOld / (wOld + wNew));
                                    for (size_t i = 0; i < n; ++i)
                                        ir[i] = a * ir[i] + (1.f - a) * itmp[i];
                                }
                            else
                                for (size_t i = 0; i < n; ++i)
                                    ir[i] = itmp[i];
                            d.iPasses += fileIPasses;
                            // Preserve the merged estimate.
                            d.iPrior = d.iRGB;
                            d.iPriorWeight = double(d.iPasses);
                            // Undo the legacy fold where beauty was written
                            // with indirect baked in (bX += iRGB*w).
                            const float *wf = wSnap[g].data();
                            const size_t np = std::min(nPix, d.bX.size());
                            for (size_t i = 0; i < np; ++i)
                                {
                                    const float *ip
                                        = &itmp[i * BufferSet::kIndStride];
                                    const float ww = wf[i];
                                    d.bX[i] -= ip[0] * ww;
                                    d.bY[i] -= ip[1] * ww;
                                    d.bZ[i] -= ip[2] * ww;
                                }
                        }
                }
            std::uint32_t hasZ = 0;
            if (!gr.ReadU32(hasZ) || !hasZ)
                return;
            std::uint32_t zn = 0;
            if (!gr.ReadU32(zn))
                return;
            if (zn == std::uint32_t(zV_.size()))
                {
                    gr.readFloats(zV_.data(), zV_.size());
                    gr.readFloats(zW_.data(), zW_.size());
                }
            else
                {
                    // Size mismatch: skip zn*2 floats.
                    std::vector<float> skip(size_t(zn) * 2, 0.f);
                    gr.readFloats(skip.data(), skip.size());
                }
        };
    readExtension();

    AtomicFetchAdd(totalCommitted_, totalReceived);
    return maxSamples;
}

void
FlexImageFilm::ResumeFromFlmIfNeeded()
{
    if (!writeResumeFlm_)
        return;
    const std::string fname = filename_ + ".flm";
    if (restartResumeFlm_)
        {
            // Keep the previous resume film as .flm1.
            if (std::rename(fname.c_str(), (fname + "1").c_str()) != 0
                && errno != ENOENT)
                {
                    LOG(LUX_WARNING, LUX_SYSTEM)
                        << "Failed to rename existing resume film '" << fname
                        << "' to '" << fname << "1'";
                }
            return;
        }
    std::ifstream is(fname.c_str(), std::ios_base::in | std::ios_base::binary);
    if (!is.good())
        return; // nothing to resume from
    const double s = MergeFilmFromStream(is);
    if (s > 0.0)
        LOG(LUX_INFO, LUX_NOERROR)
            << "Resumed film from '" << fname << "' with " << s << " samples";
}

void
FlexImageFilm::ApplyResumeFlmOverride(const std::string &path)
{
    if (path.empty())
        return;
    // Strip any extension and use the remainder as the base filename.
    std::string base = path;
    const std::size_t dot = base.find_last_of('.');
    const std::size_t sep = base.find_last_of("/\\");
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep))
        base = base.substr(0, dot);
    filename_ = base;
    writeResumeFlm_ = true;
    restartResumeFlm_ = false;
    ResumeFromFlmIfNeeded();
}

void
FlexImageFilm::SetParameterValue(luxComponentParameters param, double value,
                                 unsigned int index)
{
    const int g = int(index);
    switch (param)
        {
        case LUX_FILM_LG_ENABLE:
            SetGroupEnable(g, value != 0.f);
            break;
        case LUX_FILM_LG_SCALE:
            SetGroupGlobalScale(g, float(value));
            break;
        case LUX_FILM_LG_SCALE_RED:
            {
                RGBColor c = GetGroupRGBScale(g);
                c[0] = float(value);
                SetGroupRGBScale(g, c);
                break;
            }
        case LUX_FILM_LG_SCALE_GREEN:
            {
                RGBColor c = GetGroupRGBScale(g);
                c[1] = float(value);
                SetGroupRGBScale(g, c);
                break;
            }
        case LUX_FILM_LG_SCALE_BLUE:
            {
                RGBColor c = GetGroupRGBScale(g);
                c[2] = float(value);
                SetGroupRGBScale(g, c);
                break;
            }
        case LUX_FILM_LG_TEMPERATURE:
            SetGroupTemperature(g, float(value));
            break;
        case LUX_FILM_TM_TONEMAPKERNEL:
            tonemapKernel_ = int(value);
            break;
        case LUX_FILM_TM_REINHARD_PRESCALE:
            reinhardPreScale_ = float(value);
            break;
        case LUX_FILM_TM_REINHARD_POSTSCALE:
            reinhardPostScale_ = float(value);
            break;
        case LUX_FILM_TM_REINHARD_BURN:
            reinhardBurn_ = float(value);
            break;
        case LUX_FILM_TM_CONTRAST_YWA:
            contrastYwa_ = float(value);
            break;
        case LUX_FILM_TM_LINEAR_SENSITIVITY:
            linearSensitivity_ = float(value);
            break;
        case LUX_FILM_TM_LINEAR_EXPOSURE:
            linearExposure_ = float(value);
            break;
        case LUX_FILM_TM_LINEAR_FSTOP:
            linearFStop_ = float(value);
            break;
        case LUX_FILM_TM_LINEAR_GAMMA:
            linearGamma_ = float(value);
            break;
        case LUX_FILM_TORGB_X_WHITE:
            csWhite_[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_WHITE:
            csWhite_[1] = float(value);
            break;
        case LUX_FILM_TORGB_X_RED:
            csRed_[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_RED:
            csRed_[1] = float(value);
            break;
        case LUX_FILM_TORGB_X_GREEN:
            csGreen_[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_GREEN:
            csGreen_[1] = float(value);
            break;
        case LUX_FILM_TORGB_X_BLUE:
            csBlue_[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_BLUE:
            csBlue_[1] = float(value);
            break;
        case LUX_FILM_TORGB_GAMMA:
            // Guard against a zero/negative gamma in a resumed file.
            if (value > 0.0)
                gamma_ = float(value);
            break;
        case LUX_FILM_LDR_CLAMP_METHOD:
            if (value >= 0.0 && value <= 3.0)
                ldrClampMethod_ = int(value);
            break;
        case LUX_FILM_CAMERA_RESPONSE_ENABLED:
            cameraResponseEnabled_ = value != 0.f;
            RebuildCameraResponse();
            break;
        case LUX_FILM_BLOOMRADIUS:
        case LUX_FILM_BLOOMWEIGHT:
        case LUX_FILM_UPDATEBLOOMLAYER:
        case LUX_FILM_DELETEBLOOMLAYER:
        case LUX_FILM_VIGNETTING_ENABLED:
        case LUX_FILM_VIGNETTING_SCALE:
        case LUX_FILM_ABERRATION_ENABLED:
        case LUX_FILM_ABERRATION_AMOUNT:
        case LUX_FILM_GLARE_AMOUNT:
        case LUX_FILM_GLARE_RADIUS:
        case LUX_FILM_GLARE_BLADES:
        case LUX_FILM_GLARE_THRESHOLD:
        case LUX_FILM_GLARE_MAP:
        case LUX_FILM_UPDATEGLARELAYER:
        case LUX_FILM_DELETEGLARELAYER:
        case LUX_FILM_BM3D_ENABLED:
        case LUX_FILM_BM3D_STRENGTH:
            for (const auto &e : effects_)
                e->SetParameterValue(param, value);
            break;
        default:
            // Unimplemented ids are ignored.
            break;
        }
}

double
FlexImageFilm::GetParameterValue(luxComponentParameters param,
                                 unsigned int index) const
{
    const int g = int(index);
    switch (param)
        {
        case LUX_FILM_LG_COUNT:
            return double(GroupCount());
        case LUX_FILM_LG_ENABLE:
            return GetGroupEnable(g) ? 1.0 : 0.0;
        case LUX_FILM_LG_SCALE:
            return GetGroupScale(g);
        case LUX_FILM_LG_SCALE_RED:
            return GetGroupRGBScale(g)[0];
        case LUX_FILM_LG_SCALE_GREEN:
            return GetGroupRGBScale(g)[1];
        case LUX_FILM_LG_SCALE_BLUE:
            return GetGroupRGBScale(g)[2];
        case LUX_FILM_LG_TEMPERATURE:
            return GetGroupTemperature(g);
        case LUX_FILM_TM_TONEMAPKERNEL:
            return tonemapKernel_;
        case LUX_FILM_TM_REINHARD_PRESCALE:
            return reinhardPreScale_;
        case LUX_FILM_TM_REINHARD_POSTSCALE:
            return reinhardPostScale_;
        case LUX_FILM_TM_REINHARD_BURN:
            return reinhardBurn_;
        case LUX_FILM_TM_CONTRAST_YWA:
            return contrastYwa_;
        case LUX_FILM_TM_LINEAR_SENSITIVITY:
            return linearSensitivity_;
        case LUX_FILM_TM_LINEAR_EXPOSURE:
            return linearExposure_;
        case LUX_FILM_TM_LINEAR_FSTOP:
            return linearFStop_;
        case LUX_FILM_TM_LINEAR_GAMMA:
            return linearGamma_;
        case LUX_FILM_TORGB_X_WHITE:
            return csWhite_[0];
        case LUX_FILM_TORGB_Y_WHITE:
            return csWhite_[1];
        case LUX_FILM_TORGB_X_RED:
            return csRed_[0];
        case LUX_FILM_TORGB_Y_RED:
            return csRed_[1];
        case LUX_FILM_TORGB_X_GREEN:
            return csGreen_[0];
        case LUX_FILM_TORGB_Y_GREEN:
            return csGreen_[1];
        case LUX_FILM_TORGB_X_BLUE:
            return csBlue_[0];
        case LUX_FILM_TORGB_Y_BLUE:
            return csBlue_[1];
        case LUX_FILM_TORGB_GAMMA:
            return gamma_;
        case LUX_FILM_LDR_CLAMP_METHOD:
            return double(ldrClampMethod_);
        case LUX_FILM_CAMERA_RESPONSE_ENABLED:
            return cameraResponseEnabled_ ? 1.0 : 0.0;
        case LUX_FILM_BLOOMRADIUS:
        case LUX_FILM_BLOOMWEIGHT:
        case LUX_FILM_VIGNETTING_ENABLED:
        case LUX_FILM_VIGNETTING_SCALE:
        case LUX_FILM_ABERRATION_ENABLED:
        case LUX_FILM_ABERRATION_AMOUNT:
        case LUX_FILM_GLARE_AMOUNT:
        case LUX_FILM_GLARE_RADIUS:
        case LUX_FILM_GLARE_BLADES:
        case LUX_FILM_GLARE_THRESHOLD:
        case LUX_FILM_GLARE_MAP:
        case LUX_FILM_BM3D_ENABLED:
        case LUX_FILM_BM3D_STRENGTH:
            {
                for (const auto &e : effects_)
                    {
                        double out = 0.0;
                        if (e->TryGetParameterValue(param, out))
                            return out;
                    }
                return 0.0;
            }
        default:
            return 0.0;
        }
}

double
FlexImageFilm::GetDefaultParameterValue(luxComponentParameters param,
                                        unsigned int) const
{
    switch (param)
        {
        case LUX_FILM_LG_ENABLE:
            return 1.0;
        case LUX_FILM_LG_SCALE:
        case LUX_FILM_LG_SCALE_RED:
        case LUX_FILM_LG_SCALE_GREEN:
        case LUX_FILM_LG_SCALE_BLUE:
            return 1.0;
        case LUX_FILM_LG_TEMPERATURE:
            return 0.0;
        case LUX_FILM_TM_TONEMAPKERNEL:
            return dTonemapKernel_;
        case LUX_FILM_TM_REINHARD_PRESCALE:
            return dReinhardPreScale_;
        case LUX_FILM_TM_REINHARD_POSTSCALE:
            return dReinhardPostScale_;
        case LUX_FILM_TM_REINHARD_BURN:
            return dReinhardBurn_;
        case LUX_FILM_TM_CONTRAST_YWA:
            return dContrastYwa_;
        case LUX_FILM_TM_LINEAR_SENSITIVITY:
            return dLinearSensitivity_;
        case LUX_FILM_TM_LINEAR_EXPOSURE:
            return dLinearExposure_;
        case LUX_FILM_TM_LINEAR_FSTOP:
            return dLinearFStop_;
        case LUX_FILM_TM_LINEAR_GAMMA:
            return dLinearGamma_;
        case LUX_FILM_TORGB_X_WHITE:
            return dCsWhite_[0];
        case LUX_FILM_TORGB_Y_WHITE:
            return dCsWhite_[1];
        case LUX_FILM_TORGB_X_RED:
            return dCsRed_[0];
        case LUX_FILM_TORGB_Y_RED:
            return dCsRed_[1];
        case LUX_FILM_TORGB_X_GREEN:
            return dCsGreen_[0];
        case LUX_FILM_TORGB_Y_GREEN:
            return dCsGreen_[1];
        case LUX_FILM_TORGB_X_BLUE:
            return dCsBlue_[0];
        case LUX_FILM_TORGB_Y_BLUE:
            return dCsBlue_[1];
        case LUX_FILM_TORGB_GAMMA:
            return dGamma_;
        case LUX_FILM_LDR_CLAMP_METHOD:
            return double(dLdrClampMethod_);
        case LUX_FILM_CAMERA_RESPONSE_ENABLED:
            return d_cameraResponseEnabled ? 1.0 : 0.0;
        case LUX_FILM_BLOOMRADIUS:
            return dBloomRadius_;
        case LUX_FILM_BLOOMWEIGHT:
            return dBloomWeight_;
        case LUX_FILM_VIGNETTING_ENABLED:
            return dVignettingEnabled_ ? 1.0 : 0.0;
        case LUX_FILM_VIGNETTING_SCALE:
            return dVignettingScale_;
        case LUX_FILM_ABERRATION_ENABLED:
            return dAberrationEnabled_ ? 1.0 : 0.0;
        case LUX_FILM_ABERRATION_AMOUNT:
            return dAberrationAmount_;
        case LUX_FILM_GLARE_AMOUNT:
            return dGlareAmount_;
        case LUX_FILM_GLARE_RADIUS:
            return dGlareRadius_;
        case LUX_FILM_GLARE_BLADES:
            return dGlareBlades_;
        case LUX_FILM_GLARE_THRESHOLD:
            return dGlareThreshold_;
        case LUX_FILM_BM3D_ENABLED:
            return dBM3DEnabled_ ? 1.0 : 0.0;
        case LUX_FILM_BM3D_STRENGTH:
            return dBM3DStrength_;
        default:
            return 0.0;
        }
}

void
FlexImageFilm::SetStringParameterValue(luxComponentParameters param,
                                       const std::string &value,
                                       unsigned int index)
{
    switch (param)
        {
        case LUX_FILM_LG_NAME:
            SetGroupName(int(index), value);
            break;
        case LUX_FILM_CAMERA_RESPONSE_FILE:
            cameraResponseFile_ = value;
            RebuildCameraResponse();
            break;
        case LUX_FILM_GLARE_PUPIL:
        case LUX_FILM_GLARE_LASHES:
            for (const auto &e : effects_)
                e->SetStringParameterValue(param, value);
            break;
        default:
            break;
        }
}

std::string
FlexImageFilm::GetStringParameterValue(luxComponentParameters param,
                                       unsigned int index) const
{
    switch (param)
        {
        case LUX_FILM_LG_NAME:
            return GetGroupName(int(index));
        case LUX_FILM_CAMERA_RESPONSE_FILE:
            return cameraResponseFile_;
        case LUX_FILM_GLARE_PUPIL:
        case LUX_FILM_GLARE_LASHES:
            {
                for (const auto &e : effects_)
                    {
                        const std::string s = e->GetStringParameterValue(param);
                        if (!s.empty())
                            return s;
                    }
                return std::string();
            }
        default:
            return std::string();
        }
}

std::string
FlexImageFilm::GetDefaultStringParameterValue(luxComponentParameters param,
                                              unsigned int) const
{
    switch (param)
        {
        case LUX_FILM_CAMERA_RESPONSE_FILE:
            return d_cameraResponseFile;
        case LUX_FILM_GLARE_PUPIL:
            return d_glarePupilFile;
        case LUX_FILM_GLARE_LASHES:
            return d_glareLashesFile;
        default:
            // Group names default to empty.
            return std::string();
        }
}

// -----------------------------------------------------------------------
// Plugin factory
// -----------------------------------------------------------------------

namespace
{
void
GetColorspaceParam(const ParamSet &params, const std::string &name,
                   float values[2])
{
    std::uint32_t nItems;
    const float *v = params.FindFloat(name, &nItems);
    if (v && nItems == 2)
        {
            values[0] = v[0];
            values[1] = v[1];
        }
}
} // namespace

std::shared_ptr<Film>
FlexImageFilm::CreateFilm(const PluginContext &ctx)
{
    const ParamSet &params = ctx.Params();

    const int xres = params.FindOneInt("xresolution", 800);
    const int yres = params.FindOneInt("yresolution", 600);

    float crop[4] = { 0.f, 1.f, 0.f, 1.f };
    std::uint32_t cwi = 0;
    const float *cr = params.FindFloat("cropwindow", &cwi);
    if (cr && cwi == 4)
        {
            crop[0] = std::clamp(std::min(cr[0], cr[1]), 0.f, 1.f);
            crop[1] = std::clamp(std::max(cr[0], cr[1]), 0.f, 1.f);
            crop[2] = std::clamp(std::min(cr[2], cr[3]), 0.f, 1.f);
            crop[3] = std::clamp(std::max(cr[2], cr[3]), 0.f, 1.f);
        }

    const bool premult = params.FindOneBool("premultiplyalpha", false);
    const std::string filename = params.FindOneString("filename", "luxout");

    auto film = std::make_shared<FlexImageFilm>(xres, yres, ctx.filter, crop,
                                                filename, premult);

    // Output configuration.
    film->writeEXR_ = params.FindOneBool("write_exr", false);
    film->writeEXRHalf_ = params.FindOneBool("write_exr_halftype", true);
    film->writeEXRApplyImaging_
        = params.FindOneBool("write_exr_applyimaging", true);
    film->writePNG_ = params.FindOneBool("write_png", true);
    film->writePNG16_ = params.FindOneBool("write_png_16bit", false);
    film->writeEXRZBuf_ = params.FindOneBool("write_exr_ZBuf", false);
    // Legacy value set: "None" | "Min/Max" | "Camera Start/End clip".
    const std::string znorm
        = params.FindOneString("write_exr_zbuf_normalizationtype", "None");
    film->zbufNormalization_
        = znorm == "Camera Start/End clip" ? 1 : (znorm == "Min/Max" ? 2 : 0);
    if (film->writeEXRZBuf_)
        film->AllocateZ();
    film->writeInterval_ = params.FindOneInt("writeinterval", 60);
    film->flmWriteInterval_
        = params.FindOneInt("flmwriteinterval", film->writeInterval_);
    film->writeResumeFlm_ = params.FindOneBool("write_resume_flm", false);
    film->restartResumeFlm_ = params.FindOneBool("restart_resume_flm", false);
    film->displayInterval_ = params.FindOneInt("displayinterval", 12);
    film->haltspp_ = params.FindOneInt("haltspp", -1);
    film->halttime_ = params.FindOneInt("halttime", -1);

    // Tonemap kernel.
    const std::string tmk = params.FindOneString("tonemapkernel", "autolinear");
    if (tmk == "reinhard")
        film->tonemapKernel_ = film->dTonemapKernel_ = TMK_REINHARD;
    else if (tmk == "linear")
        film->tonemapKernel_ = film->dTonemapKernel_ = TMK_LINEAR;
    else if (tmk == "contrast")
        film->tonemapKernel_ = film->dTonemapKernel_ = TMK_CONTRAST;
    else if (tmk == "maxwhite")
        film->tonemapKernel_ = film->dTonemapKernel_ = TMK_MAXWHITE;
    else if (tmk == "autolinear")
        film->tonemapKernel_ = film->dTonemapKernel_ = TMK_AUTOLINEAR;
    else
        {
            LOG(LUX_WARNING, LUX_BADTOKEN)
                << "Tonemap kernel '" << tmk
                << "' not supported by lux2. Using \"autolinear\".";
            film->tonemapKernel_ = film->dTonemapKernel_ = TMK_AUTOLINEAR;
        }

    film->reinhardPreScale_ = film->dReinhardPreScale_
        = params.FindOneFloat("reinhard_prescale", 1.f);
    film->reinhardPostScale_ = film->dReinhardPostScale_
        = params.FindOneFloat("reinhard_postscale", 1.f);
    film->reinhardBurn_ = film->dReinhardBurn_
        = params.FindOneFloat("reinhard_burn", 6.f);
    film->contrastYwa_ = film->dContrastYwa_
        = params.FindOneFloat("contrast_ywa", 1.f);
    film->linearSensitivity_ = film->dLinearSensitivity_
        = params.FindOneFloat("linear_sensitivity", 50.f);
    film->linearExposure_ = film->dLinearExposure_
        = params.FindOneFloat("linear_exposure", 1.f);
    film->linearFStop_ = film->dLinearFStop_
        = params.FindOneFloat("linear_fstop", 2.8f);
    film->linearGamma_ = film->dLinearGamma_
        = params.FindOneFloat("linear_gamma", 1.f);
    film->gamma_ = film->dGamma_ = params.FindOneFloat("gamma", 2.2f);

    const std::string clampMethod
        = params.FindOneString("ldr_clamp_method", "cut");
    int cm = 2; // cut
    if (clampMethod == "lum")
        cm = 0;
    else if (clampMethod == "hue")
        cm = 1;
    else if (clampMethod == "cut")
        cm = 2;
    else if (clampMethod == "darken")
        cm = 3;
    else
        LOG(LUX_WARNING, LUX_BADTOKEN) << "LDR clamping method '" << clampMethod
                                       << "' unknown. Using \"cut\".";
    film->ldrClampMethod_ = film->dLdrClampMethod_ = cm;

    GetColorspaceParam(params, "colorspace_red", film->csRed_);
    GetColorspaceParam(params, "colorspace_green", film->csGreen_);
    GetColorspaceParam(params, "colorspace_blue", film->csBlue_);
    GetColorspaceParam(params, "colorspace_white", film->csWhite_);
    std::copy(std::begin(film->csRed_), std::end(film->csRed_),
              std::begin(film->dCsRed_));
    std::copy(std::begin(film->csGreen_), std::end(film->csGreen_),
              std::begin(film->dCsGreen_));
    std::copy(std::begin(film->csBlue_), std::end(film->csBlue_),
              std::begin(film->dCsBlue_));
    std::copy(std::begin(film->csWhite_), std::end(film->csWhite_),
              std::begin(film->dCsWhite_));

    // Camera response function.
    film->cameraResponseFile_ = film->d_cameraResponseFile
        = params.FindOneString("cameraresponse", "");
    film->cameraResponseEnabled_ = film->d_cameraResponseEnabled
        = !film->cameraResponseFile_.empty();
    film->RebuildCameraResponse();

    // Post processing effects.
    film->dBloomEnabled_ = params.FindOneBool("bloom_enabled", false);
    film->dBloomRadius_ = params.FindOneFloat("bloom_radius", 0.07f);
    film->dBloomWeight_ = params.FindOneFloat("bloom_weight", 0.25f);
    film->dVignettingEnabled_ = params.FindOneBool("vignetting_enabled", false);
    film->dVignettingScale_ = params.FindOneFloat("vignetting_scale", 0.4f);
    film->dAberrationEnabled_ = params.FindOneBool("abberation_enabled", false);
    film->dAberrationAmount_ = params.FindOneFloat("abberation_amount", 0.005f);
    film->dGlareEnabled_ = params.FindOneBool("glare_enabled", false);
    film->dGlareAmount_ = params.FindOneFloat("glare_amount", 0.03f);
    film->dGlareRadius_ = params.FindOneFloat("glare_radius", 0.03f);
    film->dGlareBlades_ = params.FindOneInt("glare_blades", 3);
    film->dGlareThreshold_ = params.FindOneFloat("glare_threshold", 0.5f);
    film->d_glarePupilFile = params.FindOneString("glarepupilfilename", "");
    film->d_glareLashesFile = params.FindOneString("glarelashesfilename", "");
    film->dBM3DEnabled_ = params.FindOneBool("bm3d_enabled", false);
    film->dBM3DStrength_ = params.FindOneFloat("bm3d_strength", 1.f);
    for (const char *fx :
         { "bm3d", "bloom", "aberration", "vignetting", "glare" })
        {
            if (auto e = MakeFilmEffect(fx, params))
                film->effects_.push_back(std::move(e));
        }
    // Apply the parsed map filenames to the glare effect.
    if (!film->d_glarePupilFile.empty() || !film->d_glareLashesFile.empty())
        {
            for (const auto &e : film->effects_)
                {
                    if (!film->d_glarePupilFile.empty())
                        e->SetStringParameterValue(LUX_FILM_GLARE_PUPIL,
                                                   film->d_glarePupilFile);
                    if (!film->d_glareLashesFile.empty())
                        e->SetStringParameterValue(LUX_FILM_GLARE_LASHES,
                                                   film->d_glareLashesFile);
                }
        }

    return film;
}

LUX2_REGISTER_FILM(FlexImageFilm, "fleximage");
LUX2_REGISTER_FILM(FlexImageFilm, "multiimage");

} // namespace lux2
