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

#include "film/aberration.h"
#include "film/bloom.h"
#include "film/cameraresponse.h"
#include "film/flmio.h"
#include "film/vignetting.h"
#include "core/color/color.h"
#include "core/color/colorsystem.h"
#include "core/dynload.h"
#include "core/film_effect.h"
#include "core/imageio/exrio.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/imageio/pngio.h"
#include "core/register.h"
#include "core/tonemap.h"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cfloat>
#include <cmath>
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
                                 const float crop[4],
                                 const std::string &filename,
                                 bool premultiplyAlpha)
        : m_xres(xres), m_yres(yres), m_filename(filename),
          m_filter(filter), m_premultiplyAlpha(premultiplyAlpha)
    {
        // Crop window in pixels.
        m_xStart = enoki::ceil2int<int>(float(xres) * crop[0]);
        m_xCount = std::max(1, enoki::ceil2int<int>(float(xres) * crop[1]) -
                                   m_xStart);
        m_yStart = enoki::ceil2int<int>(float(yres) * crop[2]);
        m_yCount = std::max(1, enoki::ceil2int<int>(float(yres) * crop[3]) -
                                   m_yStart);

        AllocateSets(1);
    }

    FlexImageFilm::~FlexImageFilm() = default;

    void FlexImageFilm::AllocateSets(int groupCount)
    {
        const size_t n = size_t(m_xCount) * size_t(m_yCount);
        m_groups.assign(std::max(1, groupCount), BufferSet{});
        for (BufferSet &s : m_groups)
        {
            s.bX.assign(n, 0.f);
            s.bY.assign(n, 0.f);
            s.bZ.assign(n, 0.f);
            s.bAlpha.assign(n, 0.f);
            s.bW.assign(n, 0.f);
            s.lXYZ.assign(n * BufferSet::kStride, 0.f);
            s.iRGB.assign(n * BufferSet::kIndStride, 0.f);
        }
        m_gmod.assign(m_groups.size(), GroupModifier{});
        m_activeGroup = 0;
    }

    void FlexImageFilm::SetLightGroupCount(int n)
    {
        // Grow only.
        if (n <= int(m_groups.size()))
            return;
        AllocateSets(n);
    }

    void FlexImageFilm::AllocateZ()
    {
        const size_t n = size_t(m_xCount) * size_t(m_yCount);
        m_zV.assign(n, 0.f);
        m_zW.assign(n, 0.f);
        m_zFlat.clear();
    }

    void FlexImageFilm::EnableZBuffer()
    {
        m_writeEXRZBuf = true;
        AllocateZ();
    }

    void FlexImageFilm::Clear()
    {
        std::fill(m_zV.begin(), m_zV.end(), 0.f);
        std::fill(m_zW.begin(), m_zW.end(), 0.f);
        for (BufferSet &s : m_groups)
        {
            std::fill(s.bX.begin(), s.bX.end(), 0.f);
            std::fill(s.bY.begin(), s.bY.end(), 0.f);
            std::fill(s.bZ.begin(), s.bZ.end(), 0.f);
            std::fill(s.bAlpha.begin(), s.bAlpha.end(), 0.f);
            std::fill(s.bW.begin(), s.bW.end(), 0.f);
            std::fill(s.lXYZ.begin(), s.lXYZ.end(), 0.f);
            std::fill(s.iRGB.begin(), s.iRGB.end(), 0.f);
            s.iPasses = 0;
        }
        m_totalCommitted.store(0.0, std::memory_order_relaxed);
    }

    // Each sample writes its generating pixel once; reconstruction
    // filtering happens at output (g = h (x) box in BuildDisplayImage).
    void FlexImageFilm::Splat(const FloatP &x, const FloatP &y,
                              const SWCSpectrumP &L,
                              const SpectrumWavelengthsP &sw,
                              const FloatP &alpha, const FloatP &weight,
                              const FloatP &zDepth)
    {
        XYZColorP xyzP = SWCToXYZ(L, sw);

        // Reject infinite or negative Y/alpha/weight.
        const FloatP Y = xyzP[1];
        MaskP active = (Y >= FloatP(0.f)) && enoki::isfinite(Y) &&
                       (alpha >= FloatP(0.f)) && enoki::isfinite(alpha) &&
                       (weight >= FloatP(0.f)) && enoki::isfinite(weight);
        if (!enoki::any(active))
            return;

        // Folds alpha into the XYZ.
        if (m_premultiplyAlpha)
        {
            xyzP[0] = xyzP[0] * alpha;
            xyzP[1] = xyzP[1] * alpha;
            xyzP[2] = xyzP[2] * alpha;
        }

        // The generating pixel is the one containing the sample position.
        const Int32P px = enoki::floor2int<Int32P>(x);
        const Int32P py = enoki::floor2int<Int32P>(y);

        const Int32P xStartP(m_xStart), yStartP(m_yStart), xCountP(m_xCount);
        const Int32P maxXP(m_xStart + m_xCount - 1),
            maxYP(m_yStart + m_yCount - 1);
        MaskP ok = active && (px >= xStartP) && (px <= maxXP) &&
                   (py >= yStartP) && (py <= maxYP);
        if (!enoki::any(ok))
            return;

        BufferSet &bs = Active();
        const Int32P nIdxP(int(bs.bX.size()) - 1);
        // Clamp so masked lanes never form out of range addresses.
        const Int32P idx =
            enoki::clamp((py - yStartP) * xCountP + (px - xStartP), Int32P(0),
                         nIdxP);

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
        if (!m_zV.empty())
        {
            const MaskP zok =
                ok && (zDepth > FloatP(0.f)) && enoki::isfinite(zDepth);
            if (enoki::any(zok))
            {
                float *pzV = m_zV.data();
                float *pzW = m_zW.data();
                enoki::scatter_add(pzV, zDepth, idx, zok);
                enoki::scatter_add(pzW, FloatP(1.f), idx, zok);
            }
        }
    }

    void FlexImageFilm::SetIndirectXYZ(const float *xyz3PerPixel)
    {
        BufferSet &bs = Active();
        if (bs.iRGB.empty() || !xyz3PerPixel)
            return;
        // Replace.
        std::memcpy(bs.iRGB.data(), xyz3PerPixel,
                    bs.iRGB.size() * sizeof(float));
    }

    void FlexImageFilm::SplatLight(const FloatP &x, const FloatP &y,
                                   const SWCSpectrumP &L,
                                   const SpectrumWavelengthsP &sw,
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
        const Int32P xStartP(m_xStart), yStartP(m_yStart), xCountP(m_xCount);
        const Int32P maxXP(m_xStart + m_xCount - 1),
            maxYP(m_yStart + m_yCount - 1);
        ok = ok && (px >= xStartP) && (px <= maxXP) && (py >= yStartP) &&
             (py <= maxYP);
        if (!enoki::any(ok))
            return;

        const Int32P nIdxP(int(bs.bX.size()) - 1);
        const Int32P idx =
            enoki::clamp((py - yStartP) * xCountP + (px - xStartP), Int32P(0),
                         nIdxP);

        // Interleaved RGB at kStride floats per pixel.
        float *pL = bs.lXYZ.data();
        const Int32P sIdx = idx * Int32P(BufferSet::kStride);
        enoki::scatter_add(pL + BufferSet::LX, xyzP[0], sIdx, ok);
        enoki::scatter_add(pL + BufferSet::LY, xyzP[1], sIdx, ok);
        enoki::scatter_add(pL + BufferSet::LZ, xyzP[2], sIdx, ok);
    }

    void FlexImageFilm::Merge(Film *other)
    {
        FlexImageFilm *o = dynamic_cast<FlexImageFilm *>(other);
        if (!o || o == this)
            return;

        // One lock per merge.
        std::lock_guard<std::mutex> lock(m_mergeMutex);

        if (o->m_xCount != m_xCount || o->m_yCount != m_yCount ||
            o->m_xStart != m_xStart || o->m_yStart != m_yStart)
        {
            LOG(LUX_ERROR, LUX_ILLSTATE)
                << "FlexImageFilm::Merge resolution/crop mismatch";
            return;
        }

        // Pairwise over sets.
        const size_t nsets = std::min(m_groups.size(), o->m_groups.size());
        for (size_t g = 0; g < nsets; ++g)
        {
            BufferSet &d = m_groups[g];
            const BufferSet &s = o->m_groups[g];
            const size_t n = d.bX.size();
            for (size_t i = 0; i < n; ++i)
            {
                d.bX[i] += s.bX[i];
                d.bY[i] += s.bY[i];
                d.bZ[i] += s.bZ[i];
                d.bAlpha[i] += s.bAlpha[i];
                d.bW[i] += s.bW[i];
            }
        }
        // Depth is film level; sum the accumulators.
        if (!m_zV.empty() && o->m_zV.size() == m_zV.size())
            for (size_t i = 0; i < m_zV.size(); ++i)
            {
                m_zV[i] += o->m_zV[i];
                m_zW[i] += o->m_zW[i];
            }
        AtomicFetchAdd(m_totalCommitted,
                       o->m_totalCommitted.load(std::memory_order_relaxed));
    }

    float *FlexImageFilm::GetZBuffer()
    {
        if (m_zV.empty())
            return nullptr;
        const size_t n = m_zV.size();
        m_zFlat.resize(n);
        for (size_t i = 0; i < n; ++i)
            m_zFlat[i] = m_zW[i] > 0.f ? m_zV[i] / m_zW[i] : 0.f;
        return m_zFlat.data();
    }

    void FlexImageFilm::BuildZPlane(std::vector<float> &z) const
    {
        const size_t n = m_zV.size();
        z.assign(n, 0.f);
        if (m_zbufNormalization != 2) // only MinMax transforms, as legacy
        {
            for (size_t i = 0; i < n; ++i)
                z[i] = m_zW[i] > 0.f ? m_zV[i] / m_zW[i] : 0.f;
            return;
        }
        float mn = FLT_MAX, mx = 0.f;
        for (size_t i = 0; i < n; ++i)
        {
            if (m_zW[i] <= 0.f)
                continue;
            const float d = m_zV[i] / m_zW[i];
            mn = std::min(mn, d);
            mx = std::max(mx, d);
        }
        const float span = mx - mn;
        for (size_t i = 0; i < n; ++i)
            z[i] = (m_zW[i] > 0.f && span > 0.f)
                       ? (m_zV[i] / m_zW[i] - mn) / span
                       : 0.f;
    }

    void FlexImageFilm::GetPixelNormalized(int x, int y, float xyz[3],
                                           float *alpha) const
    {
        xyz[0] = xyz[1] = xyz[2] = 0.f;
        if (alpha)
            *alpha = 0.f;

        const int ix = x - m_xStart;
        const int iy = y - m_yStart;
        if (ix < 0 || ix >= m_xCount || iy < 0 || iy >= m_yCount)
            return;

        const size_t idx = size_t(iy) * m_xCount + size_t(ix);

        const SnapshotColor sc = MakeSnapshotColor();
        float a = 0.f;
        const double eyeSamples =
            m_totalCommitted.load(std::memory_order_relaxed);
        const float invP =
            eyeSamples > 0.0 ? float(1.0 / eyeSamples) : 0.f;
        const XYZColor c = CompositePixel(m_groups, sc, idx, a, invP);
        xyz[0] = c[0];
        xyz[1] = c[1];
        xyz[2] = c[2];
        if (alpha)
            *alpha = a;
    }

    // -----------------------------------------------------------------------
    // Display pipeline
    // -----------------------------------------------------------------------

    void FlexImageFilm::CreateFrameBuffer()
    {
        const size_t n = size_t(m_xres) * size_t(m_yres);
        if (m_frameBuffer.size() != n * 3)
            m_frameBuffer.assign(n * 3, 0);
        if (m_floatFrameBuffer.size() != n * 3)
            m_floatFrameBuffer.assign(n * 3, 0.f);
        if (m_alphaBuffer.size() != n)
            m_alphaBuffer.assign(n, 0.f);
    }

    unsigned char *FlexImageFilm::GetFrameBuffer()
    {
        CreateFrameBuffer();
        return m_frameBuffer.data();
    }

    float *FlexImageFilm::GetFloatFrameBuffer()
    {
        CreateFrameBuffer();
        return m_floatFrameBuffer.data();
    }

    float *FlexImageFilm::GetAlphaBuffer()
    {
        CreateFrameBuffer();
        return m_alphaBuffer.data();
    }

    std::unique_ptr<ToneMap> FlexImageFilm::BuildToneMap() const
    {
        const char *name = nullptr;
        switch (m_tonemapKernel)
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
            if (!m_tonemapWarned)
            {
                m_tonemapWarned = true;
                LOG(LUX_WARNING, LUX_BADTOKEN)
                    << "Tonemap kernel id " << m_tonemapKernel
                    << " is not implemented in lux2. Using \"autolinear\".";
            }
            name = "autolinear";
        }

        // Each op reads only the parameters it needs.
        ParamSet ps;
        ps.AddFloat("gamma", &m_linearGamma, 1);
        ps.AddFloat("sensitivity", &m_linearSensitivity, 1);
        ps.AddFloat("exposure", &m_linearExposure, 1);
        ps.AddFloat("fstop", &m_linearFStop, 1);
        ps.AddFloat("prescale", &m_reinhardPreScale, 1);
        ps.AddFloat("postscale", &m_reinhardPostScale, 1);
        ps.AddFloat("burn", &m_reinhardBurn, 1);
        ps.AddFloat("ywa", &m_contrastYwa, 1);
        return MakeToneMap(name, ps);
    }

    ColorAdaptator FlexImageFilm::ComputeConvert(const ColorSystem &cs,
                                                 const XYZColor &white,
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

    FlexImageFilm::SnapshotColor FlexImageFilm::MakeSnapshotColor() const
    {
        SnapshotColor sc;
        sc.cs = ColorSystem(m_csRed[0], m_csRed[1], m_csGreen[0],
                            m_csGreen[1], m_csBlue[0], m_csBlue[1],
                            m_csWhite[0], m_csWhite[1], 1.f);
        sc.white = sc.cs.ToXYZ(RGBColor(1.f));
        sc.converts.reserve(m_groups.size());
        for (size_t g = 0; g < m_groups.size(); ++g)
        {
            const GroupModifier &m =
                (g < m_gmod.size()) ? m_gmod[g] : GroupModifier{};
            sc.converts.push_back(ComputeConvert(sc.cs, sc.white, m));
        }
        return sc;
    }

    XYZColor FlexImageFilm::CompositePixel(
        const std::vector<BufferSet> &sets, const SnapshotColor &sc,
        size_t idx, float &alpha, float invP) const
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
            if (g >= m_gmod.size() || !m_gmod[g].enable)
                continue;
            const XYZColor c(s.bX[idx] * inv, s.bY[idx] * inv,
                             s.bZ[idx] * inv);
            acc += GroupConvertIsIdentity(g) ? c : sc.converts[g].Adapt(c);
        }
        // Light tracing contribution.
        if (invP > 0.f && !sets.empty() && !sets[0].lXYZ.empty())
        {
            for (size_t g = 0; g < sets.size(); ++g)
            {
                if (g >= m_gmod.size() || !m_gmod[g].enable)
                    continue;
                const BufferSet &s = sets[g];
                if (s.lXYZ.empty())
                    continue;
                const float *p = &s.lXYZ[idx * BufferSet::kStride];
                const float lx = p[BufferSet::LX];
                const float ly = p[BufferSet::LY];
                const float lz = p[BufferSet::LZ];
                XYZColor lc(lx * invP, ly * invP, lz * invP);
                acc += GroupConvertIsIdentity(g) ? lc : sc.converts[g].Adapt(lc);
            }
        }
        // Indirect radiance estimate added after normalization.
        for (size_t g = 0; g < sets.size(); ++g)
        {
            const BufferSet &s = sets[g];
            if (s.iRGB.empty() || g >= m_gmod.size() || !m_gmod[g].enable)
                continue;
            const float *p = &s.iRGB[idx * BufferSet::kIndStride];
            const XYZColor ic(p[0], p[1], p[2]);
            acc += GroupConvertIsIdentity(g) ? ic : sc.converts[g].Adapt(ic);
        }
        alpha = started > 0 ? aSum / float(started) : 0.f;
        return acc;
    }

    void FlexImageFilm::SnapshotAccum(std::vector<BufferSet> &out) const
    {
        // Bulk copy.
        out = m_groups;
    }

    void FlexImageFilm::RebuildCameraResponse()
    {
        // Only the finished pointer is swapped in.
        std::shared_ptr<CameraResponse> crf;
        if (m_cameraResponseEnabled && !m_cameraResponseFile.empty())
            crf = std::make_shared<CameraResponse>(m_cameraResponseFile);

        std::lock_guard<std::mutex> lock(m_crfMutex);
        m_cameraResponse = std::move(crf);
    }

    namespace
    {
        // The channels that accumulate linearly and therefore sum across
        // nodes when combining snapshots.
        template <class Set, class F>
        void ForEachSummed(Set &s, F &&f)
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
        T Take(const std::byte *&p)
        {
            T v;
            std::memcpy(&v, p, sizeof v);
            p += sizeof v;
            return v;
        }
    } // namespace

    size_t FlexImageFilm::SnapshotBytes() const
    {
        // m_totalCommitted, then each group set, then the Z block.
        size_t bytes = sizeof(double) + sizeof(uint32_t) +
                       2 * m_zV.size() * sizeof(float);
        for (const BufferSet &s : m_groups)
        {
            bytes += sizeof(uint64_t); // iPasses
            ForEachSummed(s, [&](auto &v)
                          { bytes += v.size() * sizeof(float); });
            bytes += s.iRGB.size() * sizeof(float);
        }
        return bytes;
    }

    void FlexImageFilm::ExportSnapshot(std::byte *p) const
    {
        auto put = [&](const void *src, size_t n)
        {
            std::memcpy(p, src, n);
            p += n;
        };
        const double total = m_totalCommitted.load(std::memory_order_relaxed);
        put(&total, sizeof total);
        for (const BufferSet &s : m_groups)
        {
            put(&s.iPasses, sizeof s.iPasses);
            ForEachSummed(s, [&](auto &v)
                          { put(v.data(), v.size() * sizeof(float)); });
            put(s.iRGB.data(), s.iRGB.size() * sizeof(float));
        }
        const uint32_t zn = uint32_t(m_zV.size());
        put(&zn, sizeof zn);
        put(m_zV.data(), m_zV.size() * sizeof(float));
        put(m_zW.data(), m_zW.size() * sizeof(float));
    }

    void FlexImageFilm::CombineSnapshots(
        const std::vector<const std::byte *> &nodes)
    {
        std::lock_guard<std::mutex> lock(m_writeMutex);
        std::vector<const std::byte *> cur(nodes.begin(), nodes.end());

        // Snapshots are cumulative, so rebuild the master from scratch.
        double total = 0;
        for (auto &p : cur)
            total += Take<double>(p);
        m_totalCommitted.store(total, std::memory_order_relaxed);

        std::vector<uint64_t> passes(cur.size());
        for (BufferSet &d : m_groups)
        {
            d.iPasses = 0;
            for (size_t k = 0; k < cur.size(); ++k)
                d.iPasses += passes[k] = Take<uint64_t>(cur[k]);

            ForEachSummed(d, [](auto &v)
                          { std::fill(v.begin(), v.end(), 0.f); });
            std::fill(d.iRGB.begin(), d.iRGB.end(), 0.f);

            for (size_t k = 0; k < cur.size(); ++k)
            {
                auto &p = cur[k];
                ForEachSummed(d, [&](auto &v)
                              {
                    for (float &x : v)
                        x += Take<float>(p); });

                // iRGB is a normalized estimate so average weighted by each
                // node's pass count.
                const float w =
                    d.iPasses
                        ? float(double(passes[k]) / double(d.iPasses))
                        : 0.f;
                for (float &x : d.iRGB)
                    x += w * Take<float>(p);
            }
        }

        // Depth accumulators trail each node's groups.
        std::fill(m_zV.begin(), m_zV.end(), 0.f);
        std::fill(m_zW.begin(), m_zW.end(), 0.f);
        for (size_t k = 0; k < cur.size(); ++k)
        {
            auto &p = cur[k];
            const uint32_t zn = Take<uint32_t>(p);
            if (m_zV.size() == zn)
            {
                for (size_t i = 0; i < zn; ++i)
                    m_zV[i] += Take<float>(p);
                for (size_t i = 0; i < zn; ++i)
                    m_zW[i] += Take<float>(p);
            }
            else
                p += size_t(zn) * 2 * sizeof(float);
        }
    }

    // Separable convolution with the pixel integrated filter kernel.
    void FlexImageFilm::FilterGrid(const std::vector<float> &in,
                                   const std::vector<float> &gx,
                                   const std::vector<float> &gy,
                                   std::vector<float> &out) const
    {
        const int w = m_xCount, h = m_yCount;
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
                    const int sx =
                        std::clamp(x + k, 0, w - 1);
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
                    const int sy =
                        std::clamp(y + k, 0, h - 1);
                    s += gy[size_t(k + ry)] * tmp[size_t(sy) * w + size_t(x)];
                }
                out[size_t(y) * w + size_t(x)] = s;
            }
        }
    }

    bool FlexImageFilm::BuildDisplayImage(std::vector<RGBColor> &rgb,
                                          std::vector<float> &alpha,
                                          bool applyTonemap,
                                          const std::vector<BufferSet> &sets) const
    {
        const size_t nPix = size_t(m_xCount) * size_t(m_yCount);
        rgb.resize(nPix);
        alpha.assign(nPix, 0.f);

        // One color setup for the whole snapshot.
        const SnapshotColor sc = MakeSnapshotColor();

        // Scale light tracing splats by 1/(total eye samples).
        const double eyeSamples =
            m_totalCommitted.load(std::memory_order_relaxed);
        const float invP = (eyeSamples > 0.0) ? float(1.0 / eyeSamples) : 0.f;

        std::vector<XYZColor> xyz(nPix, XYZColor(0.f));
        for (size_t i = 0; i < nPix; ++i)
            xyz[i] = CompositePixel(sets, sc, i, alpha[i], invP);

        // Recover straight color for the tonemapper.
        if (m_premultiplyAlpha)
        {
            for (size_t i = 0; i < nPix; ++i)
            {
                if (alpha[i] > 0.f)
                    xyz[i] /= alpha[i];
            }
        }

        const FilmEffectContext fctx{m_xres, m_yres, m_xStart, m_yStart,
                                     m_xCount, m_yCount};
        // Denoising needs the pixel means before filtering.
        if (applyTonemap)
        {
            for (const auto &e : m_effects)
                if (e->Stage() == FilmEffectStage::kPreFilterXYZ)
                    e->ApplyXYZ(xyz, fctx);
        }

        // Convolve the pixel means with the filter g = h (x) box.
        if (m_filter->GetXWidth() > 0.5f || m_filter->GetYWidth() > 0.5f)
        {
            const std::vector<float> gx =
                m_filter->PixelIntegratedWeightsX();
            const std::vector<float> gy =
                m_filter->PixelIntegratedWeightsY();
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
            for (const auto &e : m_effects)
                if (e->Stage() == FilmEffectStage::kPreToneMapXYZ)
                    e->ApplyXYZ(xyz, fctx);
        }

        if (applyTonemap)
        {
            std::unique_ptr<ToneMap> tm = BuildToneMap();
            if (tm)
                tm->Map(xyz, m_xCount, m_yCount, 1.f);
        }

        // Snapshot the cached response.
        std::shared_ptr<const CameraResponse> crf;
        if (applyTonemap && m_cameraResponseEnabled)
        {
            std::lock_guard<std::mutex> lock(m_crfMutex);
            crf = m_cameraResponse;
        }

        for (size_t i = 0; i < nPix; ++i)
            rgb[i] = sc.cs.ToRGBConstrained(xyz[i]);

        // Lens effects (aberration, vignetting) run before the camera
        // response because they happen at the lens, "in front" of the emulsion.
        if (applyTonemap)
        {
            for (const auto &e : m_effects)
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

    bool FlexImageFilm::WriteEXRRGBA(const std::string &out, bool useHalfFloat,
                                     int compressionType,
                                     const std::vector<RGBColor> &rgb,
                                     const std::vector<float> &alpha) const
    {
        if (m_zV.empty())
            return WriteOpenEXRImage(3, useHalfFloat, compressionType, out, rgb,
                                     alpha, m_xCount, m_yCount, m_xres, m_yres,
                                     m_xStart, m_yStart);

        std::vector<float> z;
        BuildZPlane(z);
        const size_t nPix = size_t(m_xCount) * size_t(m_yCount);
        std::vector<float> r(nPix), g(nPix), b(nPix);
        for (size_t i = 0; i < nPix; ++i)
        {
            r[i] = rgb[i][0];
            g[i] = rgb[i][1];
            b[i] = rgb[i][2];
        }
        std::vector<EXRChannel> chans = {
            {"R", r.data()},  {"G", g.data()},       {"B", b.data()},
            {"A", alpha.data()}, {"Z", z.data()}};
        return WriteOpenEXRChannels(useHalfFloat, compressionType, out, chans,
                                    m_xCount, m_yCount, m_xres, m_yres,
                                    m_xStart, m_yStart);
    }

    bool FlexImageFilm::WriteGroupEXR(const std::vector<BufferSet> &sets) const
    {
        const size_t nPix = size_t(m_xCount) * size_t(m_yCount);
        const ColorSystem cs(m_csRed[0], m_csRed[1], m_csGreen[0],
                             m_csGreen[1], m_csBlue[0], m_csBlue[1],
                             m_csWhite[0], m_csWhite[1], 1.f);
        const XYZColor white = cs.ToXYZ(RGBColor(1.f));

        // Beauty reflects GUI state (composite with per-group convert).
        std::vector<RGBColor> beautyRgb;
        std::vector<float> alpha;
        BuildDisplayImage(beautyRgb, alpha, false, sets);
        if (!m_premultiplyAlpha)
            for (size_t i = 0; i < nPix; ++i)
                beautyRgb[i] *= alpha[i];

        // A group is exported when enabled and non-empty.
        std::vector<int> exportGroups;
        for (size_t g = 0; g < sets.size(); ++g)
        {
            if (g < m_gmod.size() && !m_gmod[g].enable)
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
            chans.push_back({nm, planes.back().data()});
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
        if (!m_zV.empty())
        {
            std::vector<float> z;
            BuildZPlane(z);
            addPlane("Z", std::move(z));
        }

        // AOV planes get the same filter as beauty.
        const bool doFilter = m_filter->GetXWidth() > 0.5f ||
                              m_filter->GetYWidth() > 0.5f;
        std::vector<float> gx, gy, fo;
        if (doFilter)
        {
            gx = m_filter->PixelIntegratedWeightsX();
            gy = m_filter->PixelIntegratedWeightsY();
        }

        for (int gi : exportGroups)
        {
            const size_t g = size_t(gi);
            const BufferSet &s = sets[g];
            // Raw radiance by default.
            std::optional<ColorAdaptator> baked;
            if (m_bakeGroupState)
                baked = ComputeConvert(cs, white, m_gmod[g]);
            std::vector<float> r(nPix), gg(nPix), bb(nPix);
            for (size_t i = 0; i < nPix; ++i)
            {
                const float w = s.bW[i];
                if (w == 0.f)
                    continue;
                const float inv = 1.f / w;
                XYZColor xyz(s.bX[i] * inv, s.bY[i] * inv, s.bZ[i] * inv);
                if (baked)
                    xyz = baked->Adapt(xyz);
                RGBColor rgb = cs.ToRGB(xyz); // raw radiance
                const float a = m_premultiplyAlpha ? 1.f : s.bAlpha[i] * inv;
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
            const std::string base =
                (gi < int(m_groupNames.size()) && !m_groupNames[gi].empty())
                    ? m_groupNames[gi]
                    : ("group" + std::to_string(gi));
            addPlane(base + ".R", std::move(r));
            addPlane(base + ".G", std::move(gg));
            addPlane(base + ".B", std::move(bb));
        }

        return WriteOpenEXRChannels(m_writeEXRHalf, 1, m_filename + ".exr",
                                    chans, m_xCount, m_yCount, m_xres, m_yres,
                                    m_xStart, m_yStart);
    }

    void FlexImageFilm::UpdateFrameBuffer()
    {
        CreateFrameBuffer();
        WriteImage(IMAGE_FRAMEBUFFER);
    }

    bool FlexImageFilm::WriteImage(ImageType type)
    {
        const bool flmOut = (type & IMAGE_FLMOUTPUT) != 0;
        if (!(type & (IMAGE_FILEOUTPUT | IMAGE_FRAMEBUFFER)) && !flmOut)
            return true;

        // Film write. Done first, and outside the imaging lock below:
        // WriteFilmToFile serializes under m_writeMutex itself, so calling it
        // while that lock is held would deadlock (std::mutex is not
        // recursive).
        if (flmOut && m_writeResumeFlm)
            WriteFilmToFile(m_filename + ".flm");

        if (!(type & (IMAGE_FILEOUTPUT | IMAGE_FRAMEBUFFER)))
            return true;

        // The viewport and the render thread can both request output.
        std::lock_guard<std::mutex> writeLock(m_writeMutex);

        // The last frame gets fresh effect layers before writing.
        if (type & IMAGE_FINAL)
            for (const auto &e : m_effects)
                e->ForceUpdate();

        const bool anyFile = (type & IMAGE_FILEOUTPUT) != 0;
        if (!anyFile && !(type & IMAGE_FRAMEBUFFER))
            return true;

        const bool needLinearEXR =
            anyFile && m_writeEXR && !m_writeEXRApplyImaging;

        // Tonemapped output with imaging applied.
        const bool needTonemapped =
            (type & IMAGE_FRAMEBUFFER) ||
            (anyFile && ((m_writeEXR && m_writeEXRApplyImaging) || m_writePNG));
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
                if (!m_premultiplyAlpha)
                {
                    for (size_t i = 0; i < rgb.size(); ++i)
                        rgb[i] *= alpha[i];
                }
                WriteEXRRGBA(m_filename + ".exr", m_writeEXRHalf, 1, rgb,
                             alpha);
            }
        }

        if (!needTonemapped)
            return true;

        std::vector<RGBColor> rgb;
        std::vector<float> alpha;
        BuildDisplayImage(rgb, alpha, true, sets);

        if (anyFile && m_writeEXR && m_writeEXRApplyImaging)
        {
            std::vector<RGBColor> exrRgb = rgb;
            if (!m_premultiplyAlpha)
            {
                for (size_t i = 0; i < exrRgb.size(); ++i)
                    exrRgb[i] *= alpha[i];
            }
            WriteEXRRGBA(m_filename + ".exr", m_writeEXRHalf, 1, exrRgb, alpha);
        }

        const ColorSystem cs(m_csRed[0], m_csRed[1], m_csGreen[0], m_csGreen[1],
                             m_csBlue[0], m_csBlue[1], m_csWhite[0],
                             m_csWhite[1], 1.f);
        const float invGamma = 1.f / m_gamma;

        // LDR output and the display buffer.
        std::vector<RGBColor> displayRgb(rgb.size());
        for (size_t i = 0; i < rgb.size(); ++i)
            displayRgb[i] = cs.Limit(rgb[i], m_ldrClampMethod).Pow(invGamma);

        if (anyFile && m_writePNG)
        {
            WritePngImage(2, m_writePNG16, m_filename + ".png", displayRgb,
                          alpha, m_xCount, m_yCount, m_xres, m_yres,
                          m_xStart, m_yStart, cs, m_gamma);
        }

        if (type & IMAGE_FRAMEBUFFER)
        {
            CreateFrameBuffer();
            size_t i = 0;
            for (int y = m_yStart; y < m_yStart + m_yCount; ++y)
            {
                for (int x = m_xStart; x < m_xStart + m_xCount; ++x, ++i)
                {
                    const size_t off = size_t(y) * m_xres + size_t(x);
                    const RGBColor limited =
                        cs.Limit(rgb[i], m_ldrClampMethod);
                    m_floatFrameBuffer[3 * off] = limited[0];
                    m_floatFrameBuffer[3 * off + 1] = limited[1];
                    m_floatFrameBuffer[3 * off + 2] = limited[2];

                    const RGBColor &g = displayRgb[i];
                    m_frameBuffer[3 * off] = static_cast<unsigned char>(
                        enoki::clamp(255.f * g[0], 0.f, 255.f));
                    m_frameBuffer[3 * off + 1] = static_cast<unsigned char>(
                        enoki::clamp(255.f * g[1], 0.f, 255.f));
                    m_frameBuffer[3 * off + 2] = static_cast<unsigned char>(
                        enoki::clamp(255.f * g[2], 0.f, 255.f));

                    m_alphaBuffer[off] = alpha[i];
                }
            }
        }
        return true;
    }

    bool FlexImageFilm::SaveEXR(const std::string &name, bool useHalfFloat,
                                bool includeZBuffer, int compressionType,
                                bool tonemapped)
    {
        if (includeZBuffer && m_zV.empty())
            LOG(LUX_WARNING, LUX_UNIMPLEMENT)
                << "luxSaveEXR includeZBuffer: no Z-buffer enabled on this "
                   "film (set \"write_exr_ZBuf\" \"true\")";

        std::lock_guard<std::mutex> writeLock(m_writeMutex);
        std::vector<BufferSet> sets;
        SnapshotAccum(sets);

        std::vector<RGBColor> rgb;
        std::vector<float> alpha;
        if (!BuildDisplayImage(rgb, alpha, tonemapped, sets))
            return false;
        if (!m_premultiplyAlpha)
        {
            for (size_t i = 0; i < rgb.size(); ++i)
                rgb[i] *= alpha[i];
        }

        const std::string out = name.empty() ? (m_filename + ".exr") : name;
        return WriteEXRRGBA(out, useHalfFloat, compressionType, rgb, alpha);
    }

    // -----------------------------------------------------------------------
    // Film I/O
    // -----------------------------------------------------------------------

    namespace
    {
        // The parameter list, in order.
        const luxComponentParameters kFlmScalarParams[] = {
            LUX_FILM_TM_TONEMAPKERNEL,
            LUX_FILM_TM_REINHARD_PRESCALE,
            LUX_FILM_TM_REINHARD_POSTSCALE,
            LUX_FILM_TM_REINHARD_BURN,
            LUX_FILM_TM_LINEAR_SENSITIVITY,
            LUX_FILM_TM_LINEAR_EXPOSURE,
            LUX_FILM_TM_LINEAR_FSTOP,
            LUX_FILM_TM_LINEAR_GAMMA,
            LUX_FILM_TM_CONTRAST_YWA,
            LUX_FILM_LDR_CLAMP_METHOD,
            LUX_FILM_TORGB_X_WHITE,
            LUX_FILM_TORGB_Y_WHITE,
            LUX_FILM_TORGB_X_RED,
            LUX_FILM_TORGB_Y_RED,
            LUX_FILM_TORGB_X_GREEN,
            LUX_FILM_TORGB_Y_GREEN,
            LUX_FILM_TORGB_X_BLUE,
            LUX_FILM_TORGB_Y_BLUE,
            LUX_FILM_TORGB_GAMMA,
            LUX_FILM_CAMERA_RESPONSE_ENABLED,
        };
        // String param that sits between the scalar block and bloom.
        constexpr luxComponentParameters kFlmCameraResponseFile =
            LUX_FILM_CAMERA_RESPONSE_FILE;
        const luxComponentParameters kFlmPostStringScalars[] = {
            LUX_FILM_UPDATEBLOOMLAYER,
            LUX_FILM_DELETEBLOOMLAYER,
            LUX_FILM_BLOOMRADIUS,
            LUX_FILM_BLOOMWEIGHT,
            LUX_FILM_VIGNETTING_ENABLED,
            LUX_FILM_VIGNETTING_SCALE,
            LUX_FILM_ABERRATION_ENABLED,
            LUX_FILM_ABERRATION_AMOUNT,
            LUX_FILM_UPDATEGLARELAYER,
            LUX_FILM_DELETEGLARELAYER,
            LUX_FILM_GLARE_AMOUNT,
            LUX_FILM_GLARE_RADIUS,
            LUX_FILM_GLARE_BLADES,
            LUX_FILM_GLARE_THRESHOLD,
            LUX_FILM_GLARE_MAP,
        };
        const luxComponentParameters kFlmGlareStrings[] = {
            LUX_FILM_GLARE_PUPIL,
            LUX_FILM_GLARE_LASHES,
        };
        const luxComponentParameters kFlmDenoiseScalars[] = {
            LUX_FILM_NOISE_CHIU_ENABLED,
            LUX_FILM_NOISE_CHIU_RADIUS,
            LUX_FILM_NOISE_CHIU_INCLUDECENTER,
            LUX_FILM_NOISE_GREYC_ENABLED,
            LUX_FILM_NOISE_GREYC_AMPLITUDE,
            LUX_FILM_NOISE_GREYC_NBITER,
            LUX_FILM_NOISE_GREYC_SHARPNESS,
            LUX_FILM_NOISE_GREYC_ANISOTROPY,
            LUX_FILM_NOISE_GREYC_ALPHA,
            LUX_FILM_NOISE_GREYC_SIGMA,
            LUX_FILM_NOISE_GREYC_FASTAPPROX,
            LUX_FILM_NOISE_GREYC_GAUSSPREC,
            LUX_FILM_NOISE_GREYC_DL,
            LUX_FILM_NOISE_GREYC_DA,
            LUX_FILM_NOISE_GREYC_INTERP,
            LUX_FILM_NOISE_GREYC_TILE,
            LUX_FILM_NOISE_GREYC_BTILE,
            LUX_FILM_NOISE_GREYC_THREADS,
        };
    } // namespace

    bool FlexImageFilm::WriteFilmDataToStream(std::ostream &os) const
    {
        using namespace flmio;
        Header h;
        h.xRes = static_cast<std::uint32_t>(m_xCount);
        h.yRes = static_cast<std::uint32_t>(m_yCount);
        h.numGroups = static_cast<std::uint32_t>(m_groups.size());
        h.numConfigs = 1;
        h.bufferTypes = {kBufPerPixel};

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

        const double total = m_totalCommitted.load(std::memory_order_relaxed);
        const float invP = total > 0.0 ? float(1.0 / total) : 0.f;

        GzipWriter gw(os, 4);
        WriteHeader(gw, h);
        if (!gw.ok())
            return false;

        // Merge light tracing into the beauty Pixel.
        const size_t nPix = size_t(m_xCount) * size_t(m_yCount);
        std::vector<float> row;
        row.resize(nPix * 5);
        for (size_t g = 0; g < m_groups.size(); ++g)
        {
            const BufferSet &s = m_groups[g];
            // Group 0 carries the total eye samples; extra groups write 0.
            gw.writeF64(g == 0 ? total : 0.0);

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
                    px[0] += s.lXYZ[i * BufferSet::kStride + 0] * invP * w;
                    px[1] += s.lXYZ[i * BufferSet::kStride + 1] * invP * w;
                    px[2] += s.lXYZ[i * BufferSet::kStride + 2] * invP * w;
                }
                px[3] = s.bAlpha[i];
                px[4] = w;
            }
            // Zero any pixels beyond the buffer size (should not occur).
            for (size_t i = n * 5; i < row.size(); ++i)
                row[i] = 0.f;
            gw.writeFloats(row.data(), nPix * 5);
        }
        return gw.ok();
    }

    unsigned char *FlexImageFilm::WriteFilmToBuffer(unsigned int &size)
    {
        size = 0;
        std::stringstream stream(std::stringstream::in |
                                 std::stringstream::out);
        {
            std::lock_guard<std::mutex> writeLock(m_writeMutex);
            if (!WriteFilmDataToStream(stream))
                return nullptr;
        }

        const std::string str = stream.str();
        size = static_cast<unsigned int>(str.length());
        unsigned char *buffer = new unsigned char[size];
        std::memcpy(buffer, str.data(), size);
        return buffer;
    }

    bool FlexImageFilm::WriteFilmToFile(const std::string &filename)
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

    bool FlexImageFilm::LoadResumeFilm(const std::string &filename)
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

    double FlexImageFilm::MergeFilmFromStream(std::istream &stream)
    {
        flmio::GzipReader gr(stream);
        flmio::Header h;
        if (!flmio::ReadHeader(gr, h))
            return 0.0;
        if (h.xRes != std::uint32_t(m_xCount) ||
            h.yRes != std::uint32_t(m_yCount))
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

        const size_t nPix = size_t(m_xCount) * size_t(m_yCount);
        const size_t nsets = std::min(m_groups.size(), size_t(h.numGroups));
        double maxSamples = 0.0;
        double totalReceived = 0.0;
        // Legacy is INTERLEAVED per pixel.
        std::vector<float> plane;
        plane.resize(nPix * 5);

        for (size_t g = 0; g < nsets; ++g)
        {
            double samples = 0.0;
            if (!gr.ReadF64(samples))
                return 0.0;
            maxSamples = std::max(maxSamples, samples);
            totalReceived += samples;

            BufferSet &d = m_groups[g];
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
        }
        // Skip any groups present in the file but not in this film.
        for (size_t g = nsets; g < h.numGroups; ++g)
        {
            double samples = 0.0;
            if (!gr.ReadF64(samples))
                break;
            const size_t floats = nPix * 5;
            plane.resize(floats);
            if (!gr.readFloats(plane.data(), floats))
                break;
        }

        AtomicFetchAdd(m_totalCommitted, totalReceived);
        return maxSamples;
    }

    void FlexImageFilm::ResumeFromFlmIfNeeded()
    {
        if (!m_writeResumeFlm)
            return;
        const std::string fname = m_filename + ".flm";
        if (m_restartResumeFlm)
        {
            // Keep the previous resume film as .flm1.
            if (std::rename(fname.c_str(), (fname + "1").c_str()) != 0 &&
                errno != ENOENT)
            {
                LOG(LUX_WARNING, LUX_SYSTEM)
                    << "Failed to rename existing resume film '" << fname
                    << "' to '" << fname << "1'";
            }
            return;
        }
        std::ifstream is(fname.c_str(),
                         std::ios_base::in | std::ios_base::binary);
        if (!is.good())
            return; // nothing to resume from
        const double s = MergeFilmFromStream(is);
        if (s > 0.0)
            LOG(LUX_INFO, LUX_NOERROR)
                << "Resumed film from '" << fname << "' with " << s
                << " samples";
    }

    void FlexImageFilm::ApplyResumeFlmOverride(const std::string &path)
    {
        if (path.empty())
            return;
        // Strip any extension and use the remainder as the base filename.
        std::string base = path;
        const std::size_t dot = base.find_last_of('.');
        const std::size_t sep = base.find_last_of("/\\");
        if (dot != std::string::npos && (sep == std::string::npos || dot > sep))
            base = base.substr(0, dot);
        m_filename = base;
        m_writeResumeFlm = true;
        m_restartResumeFlm = false;
        ResumeFromFlmIfNeeded();
    }

    void FlexImageFilm::SetParameterValue(luxComponentParameters param,
                                          double value, unsigned int index)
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
            m_tonemapKernel = int(value);
            break;
        case LUX_FILM_TM_REINHARD_PRESCALE:
            m_reinhardPreScale = float(value);
            break;
        case LUX_FILM_TM_REINHARD_POSTSCALE:
            m_reinhardPostScale = float(value);
            break;
        case LUX_FILM_TM_REINHARD_BURN:
            m_reinhardBurn = float(value);
            break;
        case LUX_FILM_TM_CONTRAST_YWA:
            m_contrastYwa = float(value);
            break;
        case LUX_FILM_TM_LINEAR_SENSITIVITY:
            m_linearSensitivity = float(value);
            break;
        case LUX_FILM_TM_LINEAR_EXPOSURE:
            m_linearExposure = float(value);
            break;
        case LUX_FILM_TM_LINEAR_FSTOP:
            m_linearFStop = float(value);
            break;
        case LUX_FILM_TM_LINEAR_GAMMA:
            m_linearGamma = float(value);
            break;
        case LUX_FILM_TORGB_X_WHITE:
            m_csWhite[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_WHITE:
            m_csWhite[1] = float(value);
            break;
        case LUX_FILM_TORGB_X_RED:
            m_csRed[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_RED:
            m_csRed[1] = float(value);
            break;
        case LUX_FILM_TORGB_X_GREEN:
            m_csGreen[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_GREEN:
            m_csGreen[1] = float(value);
            break;
        case LUX_FILM_TORGB_X_BLUE:
            m_csBlue[0] = float(value);
            break;
        case LUX_FILM_TORGB_Y_BLUE:
            m_csBlue[1] = float(value);
            break;
        case LUX_FILM_TORGB_GAMMA:
            // Guard against a zero/negative gamma in a resumed file.
            if (value > 0.0)
                m_gamma = float(value);
            break;
        case LUX_FILM_LDR_CLAMP_METHOD:
            if (value >= 0.0 && value <= 3.0)
                m_ldrClampMethod = int(value);
            break;
        case LUX_FILM_CAMERA_RESPONSE_ENABLED:
            m_cameraResponseEnabled = value != 0.f;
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
            for (const auto &e : m_effects)
                e->SetParameterValue(param, value);
            break;
        default:
            // Unimplemented ids are ignored.
            break;
        }
    }

    double FlexImageFilm::GetParameterValue(luxComponentParameters param,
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
            return m_tonemapKernel;
        case LUX_FILM_TM_REINHARD_PRESCALE:
            return m_reinhardPreScale;
        case LUX_FILM_TM_REINHARD_POSTSCALE:
            return m_reinhardPostScale;
        case LUX_FILM_TM_REINHARD_BURN:
            return m_reinhardBurn;
        case LUX_FILM_TM_CONTRAST_YWA:
            return m_contrastYwa;
        case LUX_FILM_TM_LINEAR_SENSITIVITY:
            return m_linearSensitivity;
        case LUX_FILM_TM_LINEAR_EXPOSURE:
            return m_linearExposure;
        case LUX_FILM_TM_LINEAR_FSTOP:
            return m_linearFStop;
        case LUX_FILM_TM_LINEAR_GAMMA:
            return m_linearGamma;
        case LUX_FILM_TORGB_X_WHITE:
            return m_csWhite[0];
        case LUX_FILM_TORGB_Y_WHITE:
            return m_csWhite[1];
        case LUX_FILM_TORGB_X_RED:
            return m_csRed[0];
        case LUX_FILM_TORGB_Y_RED:
            return m_csRed[1];
        case LUX_FILM_TORGB_X_GREEN:
            return m_csGreen[0];
        case LUX_FILM_TORGB_Y_GREEN:
            return m_csGreen[1];
        case LUX_FILM_TORGB_X_BLUE:
            return m_csBlue[0];
        case LUX_FILM_TORGB_Y_BLUE:
            return m_csBlue[1];
        case LUX_FILM_TORGB_GAMMA:
            return m_gamma;
        case LUX_FILM_LDR_CLAMP_METHOD:
            return double(m_ldrClampMethod);
        case LUX_FILM_CAMERA_RESPONSE_ENABLED:
            return m_cameraResponseEnabled ? 1.0 : 0.0;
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
            for (const auto &e : m_effects)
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

    double FlexImageFilm::GetDefaultParameterValue(luxComponentParameters param,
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
            return m_dTonemapKernel;
        case LUX_FILM_TM_REINHARD_PRESCALE:
            return m_dReinhardPreScale;
        case LUX_FILM_TM_REINHARD_POSTSCALE:
            return m_dReinhardPostScale;
        case LUX_FILM_TM_REINHARD_BURN:
            return m_dReinhardBurn;
        case LUX_FILM_TM_CONTRAST_YWA:
            return m_dContrastYwa;
        case LUX_FILM_TM_LINEAR_SENSITIVITY:
            return m_dLinearSensitivity;
        case LUX_FILM_TM_LINEAR_EXPOSURE:
            return m_dLinearExposure;
        case LUX_FILM_TM_LINEAR_FSTOP:
            return m_dLinearFStop;
        case LUX_FILM_TM_LINEAR_GAMMA:
            return m_dLinearGamma;
        case LUX_FILM_TORGB_X_WHITE:
            return m_dCsWhite[0];
        case LUX_FILM_TORGB_Y_WHITE:
            return m_dCsWhite[1];
        case LUX_FILM_TORGB_X_RED:
            return m_dCsRed[0];
        case LUX_FILM_TORGB_Y_RED:
            return m_dCsRed[1];
        case LUX_FILM_TORGB_X_GREEN:
            return m_dCsGreen[0];
        case LUX_FILM_TORGB_Y_GREEN:
            return m_dCsGreen[1];
        case LUX_FILM_TORGB_X_BLUE:
            return m_dCsBlue[0];
        case LUX_FILM_TORGB_Y_BLUE:
            return m_dCsBlue[1];
        case LUX_FILM_TORGB_GAMMA:
            return m_dGamma;
        case LUX_FILM_LDR_CLAMP_METHOD:
            return double(m_dLdrClampMethod);
        case LUX_FILM_CAMERA_RESPONSE_ENABLED:
            return d_cameraResponseEnabled ? 1.0 : 0.0;
        case LUX_FILM_BLOOMRADIUS:
            return m_dBloomRadius;
        case LUX_FILM_BLOOMWEIGHT:
            return m_dBloomWeight;
        case LUX_FILM_VIGNETTING_ENABLED:
            return m_dVignettingEnabled ? 1.0 : 0.0;
        case LUX_FILM_VIGNETTING_SCALE:
            return m_dVignettingScale;
        case LUX_FILM_ABERRATION_ENABLED:
            return m_dAberrationEnabled ? 1.0 : 0.0;
        case LUX_FILM_ABERRATION_AMOUNT:
            return m_dAberrationAmount;
        case LUX_FILM_GLARE_AMOUNT:
            return m_dGlareAmount;
        case LUX_FILM_GLARE_RADIUS:
            return m_dGlareRadius;
        case LUX_FILM_GLARE_BLADES:
            return m_dGlareBlades;
        case LUX_FILM_GLARE_THRESHOLD:
            return m_dGlareThreshold;
        case LUX_FILM_BM3D_ENABLED:
            return m_dBM3DEnabled ? 1.0 : 0.0;
        case LUX_FILM_BM3D_STRENGTH:
            return m_dBM3DStrength;
        default:
            return 0.0;
        }
    }

    void FlexImageFilm::SetStringParameterValue(luxComponentParameters param,
                                                const std::string &value,
                                                unsigned int index)
    {
        switch (param)
        {
        case LUX_FILM_LG_NAME:
            SetGroupName(int(index), value);
            break;
        case LUX_FILM_CAMERA_RESPONSE_FILE:
            m_cameraResponseFile = value;
            RebuildCameraResponse();
            break;
        case LUX_FILM_GLARE_PUPIL:
        case LUX_FILM_GLARE_LASHES:
            for (const auto &e : m_effects)
                e->SetStringParameterValue(param, value);
            break;
        default:
            break;
        }
    }

    std::string FlexImageFilm::GetStringParameterValue(
        luxComponentParameters param, unsigned int index) const
    {
        switch (param)
        {
        case LUX_FILM_LG_NAME:
            return GetGroupName(int(index));
        case LUX_FILM_CAMERA_RESPONSE_FILE:
            return m_cameraResponseFile;
        case LUX_FILM_GLARE_PUPIL:
        case LUX_FILM_GLARE_LASHES:
        {
            for (const auto &e : m_effects)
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

    std::string FlexImageFilm::GetDefaultStringParameterValue(
        luxComponentParameters param, unsigned int) const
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
        void GetColorspaceParam(const ParamSet &params, const std::string &name,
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

    std::shared_ptr<Film> FlexImageFilm::CreateFilm(const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();

        const int xres = params.FindOneInt("xresolution", 800);
        const int yres = params.FindOneInt("yresolution", 600);

        float crop[4] = {0.f, 1.f, 0.f, 1.f};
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

        auto film = std::make_shared<FlexImageFilm>(
            xres, yres, ctx.filter, crop, filename, premult);

        // Output configuration.
        film->m_writeEXR = params.FindOneBool("write_exr", false);
        film->m_writeEXRHalf = params.FindOneBool("write_exr_halftype", true);
        film->m_writeEXRApplyImaging =
            params.FindOneBool("write_exr_applyimaging", true);
        film->m_writePNG = params.FindOneBool("write_png", true);
        film->m_writePNG16 = params.FindOneBool("write_png_16bit", false);
        film->m_writeEXRZBuf = params.FindOneBool("write_exr_ZBuf", false);
        // Legacy value set: "None" | "Min/Max" | "Camera Start/End clip".
        const std::string znorm = params.FindOneString(
            "write_exr_zbuf_normalizationtype", "None");
        film->m_zbufNormalization =
            znorm == "Camera Start/End clip" ? 1
                                             : (znorm == "Min/Max" ? 2 : 0);
        if (film->m_writeEXRZBuf)
            film->AllocateZ();
        film->m_writeInterval = params.FindOneInt("writeinterval", 60);
        film->m_flmWriteInterval =
            params.FindOneInt("flmwriteinterval", film->m_writeInterval);
        film->m_writeResumeFlm = params.FindOneBool("write_resume_flm", false);
        film->m_restartResumeFlm =
            params.FindOneBool("restart_resume_flm", false);
        film->m_displayInterval = params.FindOneInt("displayinterval", 12);
        film->m_haltspp = params.FindOneInt("haltspp", -1);
        film->m_halttime = params.FindOneInt("halttime", -1);

        // Tonemap kernel.
        const std::string tmk = params.FindOneString("tonemapkernel", "autolinear");
        if (tmk == "reinhard")
            film->m_tonemapKernel = film->m_dTonemapKernel = TMK_REINHARD;
        else if (tmk == "linear")
            film->m_tonemapKernel = film->m_dTonemapKernel = TMK_LINEAR;
        else if (tmk == "contrast")
            film->m_tonemapKernel = film->m_dTonemapKernel = TMK_CONTRAST;
        else if (tmk == "maxwhite")
            film->m_tonemapKernel = film->m_dTonemapKernel = TMK_MAXWHITE;
        else if (tmk == "autolinear")
            film->m_tonemapKernel = film->m_dTonemapKernel = TMK_AUTOLINEAR;
        else
        {
            LOG(LUX_WARNING, LUX_BADTOKEN)
                << "Tonemap kernel '" << tmk
                << "' not supported by lux2. Using \"autolinear\".";
            film->m_tonemapKernel = film->m_dTonemapKernel = TMK_AUTOLINEAR;
        }

        film->m_reinhardPreScale = film->m_dReinhardPreScale =
            params.FindOneFloat("reinhard_prescale", 1.f);
        film->m_reinhardPostScale = film->m_dReinhardPostScale =
            params.FindOneFloat("reinhard_postscale", 1.f);
        film->m_reinhardBurn = film->m_dReinhardBurn =
            params.FindOneFloat("reinhard_burn", 6.f);
        film->m_contrastYwa = film->m_dContrastYwa =
            params.FindOneFloat("contrast_ywa", 1.f);
        film->m_linearSensitivity = film->m_dLinearSensitivity =
            params.FindOneFloat("linear_sensitivity", 50.f);
        film->m_linearExposure = film->m_dLinearExposure =
            params.FindOneFloat("linear_exposure", 1.f);
        film->m_linearFStop = film->m_dLinearFStop =
            params.FindOneFloat("linear_fstop", 2.8f);
        film->m_linearGamma = film->m_dLinearGamma =
            params.FindOneFloat("linear_gamma", 1.f);
        film->m_gamma = film->m_dGamma = params.FindOneFloat("gamma", 2.2f);

        const std::string clampMethod =
            params.FindOneString("ldr_clamp_method", "cut");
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
            LOG(LUX_WARNING, LUX_BADTOKEN)
                << "LDR clamping method '" << clampMethod
                << "' unknown. Using \"cut\".";
        film->m_ldrClampMethod = film->m_dLdrClampMethod = cm;

        GetColorspaceParam(params, "colorspace_red", film->m_csRed);
        GetColorspaceParam(params, "colorspace_green", film->m_csGreen);
        GetColorspaceParam(params, "colorspace_blue", film->m_csBlue);
        GetColorspaceParam(params, "colorspace_white", film->m_csWhite);
        std::copy(std::begin(film->m_csRed), std::end(film->m_csRed),
                  std::begin(film->m_dCsRed));
        std::copy(std::begin(film->m_csGreen), std::end(film->m_csGreen),
                  std::begin(film->m_dCsGreen));
        std::copy(std::begin(film->m_csBlue), std::end(film->m_csBlue),
                  std::begin(film->m_dCsBlue));
        std::copy(std::begin(film->m_csWhite), std::end(film->m_csWhite),
                  std::begin(film->m_dCsWhite));

        // Camera response function.
        film->m_cameraResponseFile = film->d_cameraResponseFile =
            params.FindOneString("cameraresponse", "");
        film->m_cameraResponseEnabled = film->d_cameraResponseEnabled =
            !film->m_cameraResponseFile.empty();
        film->RebuildCameraResponse();

        // Post processing effects.
        film->m_dBloomEnabled = params.FindOneBool("bloom_enabled", false);
        film->m_dBloomRadius = params.FindOneFloat("bloom_radius", 0.07f);
        film->m_dBloomWeight = params.FindOneFloat("bloom_weight", 0.25f);
        film->m_dVignettingEnabled =
            params.FindOneBool("vignetting_enabled", false);
        film->m_dVignettingScale =
            params.FindOneFloat("vignetting_scale", 0.4f);
        film->m_dAberrationEnabled =
            params.FindOneBool("abberation_enabled", false);
        film->m_dAberrationAmount =
            params.FindOneFloat("abberation_amount", 0.005f);
        film->m_dGlareEnabled = params.FindOneBool("glare_enabled", false);
        film->m_dGlareAmount = params.FindOneFloat("glare_amount", 0.03f);
        film->m_dGlareRadius = params.FindOneFloat("glare_radius", 0.03f);
        film->m_dGlareBlades = params.FindOneInt("glare_blades", 3);
        film->m_dGlareThreshold =
            params.FindOneFloat("glare_threshold", 0.5f);
        film->d_glarePupilFile =
            params.FindOneString("glarepupilfilename", "");
        film->d_glareLashesFile =
            params.FindOneString("glarelashesfilename", "");
        film->m_dBM3DEnabled = params.FindOneBool("bm3d_enabled", false);
        film->m_dBM3DStrength = params.FindOneFloat("bm3d_strength", 1.f);
        for (const char *fx :
             {"bm3d", "bloom", "aberration", "vignetting", "glare"})
        {
            if (auto e = MakeFilmEffect(fx, params))
                film->m_effects.push_back(std::move(e));
        }
        // Apply the parsed map filenames to the glare effect.
        if (!film->d_glarePupilFile.empty() ||
            !film->d_glareLashesFile.empty())
        {
            for (const auto &e : film->m_effects)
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
