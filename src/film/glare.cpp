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

#include "film/glare.h"

#include "core/error.h"
#include "core/imageio/readimage.h"
#include "core/math/fft.h"
#include "core/paramset.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>

namespace lux2
{
    namespace
    {
        // The pupil/lashes are resampled to 512x512 and the grid is 513x513.
        constexpr int kGlareGrid = 512;
        constexpr int kKernelGrid = kGlareGrid + 1;

        // Legacy Hanning a - b*cos(2*pi*nx), a = b = 0.5.
        inline float Hanning(float nx)
        {
            return 0.5f - 0.5f * std::cos(2.f * float(M_PI) * nx);
        }

        // Channel averaged luminance of a loaded image, resampled to
        // w*h with nearest neighbour sampling (floor(x * srcW / w)).
        std::vector<float> ResizeLuminance(const NormalizedImage &img, int w,
                                           int h)
        {
            std::vector<float> out(size_t(w) * size_t(h));
            const int nc = img.channels;
            for (int y = 0; y < h; ++y)
            {
                // CImg interp=1 reads source floor(y * srcH / h).
                const int sy = std::min(int(y * img.height / h), img.height - 1);
                for (int x = 0; x < w; ++x)
                {
                    const int sx = std::min(int(x * img.width / w), img.width - 1);
                    const float *p = img.data.data() +
                                     (size_t(sy) * img.width + sx) * nc;
                    out[size_t(y) * w + x] =
                        nc < 3 ? p[0] : (p[0] + p[1] + p[2]) * (1.f / 3.f);
                }
            }
            return out;
        }

        // Build the frame kernel spectrum.
        bool BuildKernelSpectrum(const std::string &pupilFile,
                                 const std::string &lashesFile, int fw, int fh,
                                 std::vector<float> *kre,
                                 std::vector<float> *kim)
        {
            constexpr int N = kGlareGrid;
            NormalizedImage pupil, lashes;
            if (!LoadNormalizedImage(pupilFile, &pupil) ||
                !LoadNormalizedImage(lashesFile, &lashes))
                return false;

            const std::vector<float> p = ResizeLuminance(pupil, N, N);
            const std::vector<float> l = ResizeLuminance(lashes, N, N);

            // Pixels outside the pupil stay black.
            std::vector<float> fre(size_t(N) * N);
            float sum = 0.f;
            for (size_t i = 0; i < fre.size(); ++i)
            {
                fre[i] = (p[i] == 0.f) ? 0.f : l[i];
                sum += fre[i];
            }
            if (sum <= 0.f)
                return false;

            std::vector<float> fim(size_t(N) * N, 0.f);
            FFT2DPlan np(N, N);
            np.Forward(fre.data(), fim.data());

            // Centered power spectrum on the 513x513 grid where spectr(x, y)
            // is |F| at frequency (x - N/2, y - N/2), wrapped.
            constexpr int M = kKernelGrid;
            std::vector<float> kernel(size_t(M) * M);
            double ksum = 0.0;
            for (int y = 0; y < M; ++y)
            {
                const float wy = Hanning(float(y) / float(N));
                const size_t v = size_t((y - N / 2) & (N - 1));
                for (int x = 0; x < M; ++x)
                {
                    const float wx = Hanning(float(x) / float(N));
                    const size_t idx = v * N + size_t((x - N / 2) & (N - 1));
                    const float re = fre[idx], im = fim[idx];
                    const float k = wx * wy * (re * re + im * im);
                    kernel[size_t(y) * M + x] = k;
                    ksum += double(k);
                }
            }
            if (ksum <= 0.0)
                return false;

            // The kernel sums to one so it preserves energy.
            const float inv = float(1.0 / ksum);
            for (float &k : kernel)
                k *= inv;

            // Pad at (0,0) of the frame canvas and transform.
            kre->assign(size_t(fw) * fh, 0.f);
            kim->assign(size_t(fw) * fh, 0.f);
            for (int y = 0; y < M; ++y)
                std::copy_n(kernel.data() + size_t(y) * M, M,
                            kre->data() + size_t(y) * fw);
            FFT2DPlan frame(fw, fh);
            frame.Forward(kre->data(), kim->data());
            return true;
        }

        // Bilinear sample of a w*h XYZ grid at (x, y), clamped at borders.
        inline XYZColor BilinearSampleXYZ(const std::vector<XYZColor> &pixels,
                                          int w, int h, float x, float y)
        {
            const int x1 = std::clamp(int(std::floor(x)), 0, w - 1);
            const int y1 = std::clamp(int(std::floor(y)), 0, h - 1);
            const int x2 = std::min(x1 + 1, w - 1);
            const int y2 = std::min(y1 + 1, h - 1);
            const float tx = std::clamp(x - float(x1), 0.f, 1.f);
            const float ty = std::clamp(y - float(y1), 0.f, 1.f);

            const XYZColor &c00 = pixels[size_t(y1) * w + x1];
            const XYZColor &c10 = pixels[size_t(y1) * w + x2];
            const XYZColor &c01 = pixels[size_t(y2) * w + x1];
            const XYZColor &c11 = pixels[size_t(y2) * w + x2];

            return c00 * ((1.f - tx) * (1.f - ty)) +
                   c10 * (tx * (1.f - ty)) +
                   c01 * ((1.f - tx) * ty) + c11 * (tx * ty);
        }

        // Resample in (w*h) rotated by angle about its center into a
        // maxRes*maxRes canvas.
        void RotateImage(const std::vector<XYZColor> &in,
                         std::vector<XYZColor> &out, int w, int h,
                         float angle)
        {
            const int maxRes = std::max(w, h);
            out.resize(size_t(maxRes) * size_t(maxRes));

            const float s = std::sin(-angle);
            const float c = std::cos(-angle);
            const float cx = w * 0.5f;
            const float cy = h * 0.5f;

            tbb::parallel_for(tbb::blocked_range<int>(0, maxRes),
                              [&](const tbb::blocked_range<int> &rows)
                              {
                                  for (int y = rows.begin(); y != rows.end();
                                       ++y)
                                  {
                                      const float px = -maxRes * 0.5f;
                                      const float py = y - maxRes * 0.5f;
                                      float rx = px * c - py * s + cx;
                                      float ry = px * s + py * c + cy;
                                      XYZColor *orow =
                                          out.data() + size_t(y) * maxRes;
                                      for (int x = 0; x < maxRes; ++x)
                                      {
                                          orow[x] = BilinearSampleXYZ(in, w, h,
                                                                       rx, ry);
                                          rx += c;
                                          ry += s;
                                      }
                                  }
                              });
        }

        // Gaussian weights over [-rad, rad], legacy LUT exp(-x^2/s^2),
        // truncated at 4 sigma or when the weight falls below 1e-12.
        std::vector<float> BuildGaussianWeights(float stdDev, int &rad)
        {
            rad = int(std::ceil(stdDev * 4.f));
            std::vector<float> weights(size_t(rad) + 1);
            float sum = 0.f;
            for (int x = 0; x <= rad; ++x)
            {
                weights[x] =
                    std::exp(-float(x) * float(x) / (stdDev * stdDev));
                if (x > 0)
                {
                    if (weights[x] < 1e-12f)
                    {
                        rad = x;
                        weights.resize(size_t(rad) + 1);
                        break;
                    }
                    sum += 2.f * weights[x];
                }
                else
                    sum += weights[x];
            }
            const float inv = 1.f / sum;
            for (float &wt : weights)
                wt *= inv;
            return weights;
        }

        // Horizontal Gaussian blur of a w*h grid.
        void HorizontalGaussianBlur(const std::vector<XYZColor> &in,
                                    std::vector<XYZColor> &out, int w, int h,
                                    float stdDev)
        {
            int rad = 0;
            const std::vector<float> weights =
                BuildGaussianWeights(stdDev, rad);

            out.assign(size_t(w) * size_t(h), XYZColor(0.f));
            tbb::parallel_for(tbb::blocked_range<int>(0, h),
                              [&](const tbb::blocked_range<int> &rows)
                              {
                                  for (int y = rows.begin(); y != rows.end();
                                       ++y)
                                  {
                                      const XYZColor *irow =
                                          in.data() + size_t(y) * w;
                                      XYZColor *orow =
                                          out.data() + size_t(y) * w;
                                      for (int x = 0; x < w; ++x)
                                      {
                                          XYZColor acc(0.f);
                                          const int x0 =
                                              std::max(x, rad) - rad;
                                          const int x1 =
                                              std::min(x + rad, w - 1);
                                          for (int i = x0; i <= x1; ++i)
                                              acc +=
                                                  irow[i] *
                                                  weights[std::abs(x - i)];
                                          orow[x] = acc;
                                      }
                                  }
                              });
        }
    } // namespace

    void GlareEffect::ApplyXYZ(std::vector<XYZColor> &xyz,
                               const FilmEffectContext &ctx)
    {
        if (m_amount <= 0.f)
            return;

        const int w = ctx.xCount, h = ctx.yCount;
        // Build only when dirty.
        if (m_dirty)
        {
            RebuildLayer(xyz, ctx);
            m_dirty = false;
        }
        if (!m_haveLayer || m_layerW != w || m_layerH != h)
            return;

        // Additive mix, unlike bloom's lerp.
        const float amt = m_amount;
        XYZColor *dst = xyz.data();
        const XYZColor *src = m_layer.data();
        const size_t n = m_layer.size();
        tbb::parallel_for(tbb::blocked_range<size_t>(0, n),
                          [&](const tbb::blocked_range<size_t> &r)
                          {
                              for (size_t i = r.begin(); i != r.end(); ++i)
                                  dst[i] += src[i] * amt;
                          });
    }

    void GlareEffect::RebuildLayer(const std::vector<XYZColor> &src,
                                   const FilmEffectContext &ctx)
    {
        const int w = ctx.xCount, h = ctx.yCount;

        // Relative threshold scaled to the image's brightest pixel.
        float maxY = 0.f;
        for (size_t i = 0; i < src.size(); ++i)
            maxY = std::max(maxY, src[i][1]);
        if (maxY <= 0.f)
        {
            // Nothing bright enough to glare.
            m_layer.assign(size_t(w) * size_t(h), XYZColor(0.f));
            m_layerW = w;
            m_layerH = h;
            m_haveLayer = true;
            return;
        }

        // Map mode else classic on load/composite failure.
        if (m_useMap)
        {
            if (RebuildMap(src, w, h, maxY * m_threshold))
            {
                m_layerW = w;
                m_layerH = h;
                m_haveLayer = true;
                return;
            }
            LOG(LUX_WARNING, LUX_BADFILE)
                << "Error loading glare map files, falling back to classic "
                   "mode";
        }

        // Classic mode needs a positive radius.
        if (m_radius <= 0.f)
        {
            m_haveLayer = false;
            m_layer.clear();
            return;
        }

        RebuildClassic(src, w, h, maxY * m_threshold);
        m_layerW = w;
        m_layerH = h;
        m_haveLayer = true;
    }

    bool GlareEffect::RebuildMap(const std::vector<XYZColor> &src, int w,
                                 int h, float absThreshold)
    {
        // Legacy fft_w = src + kernel/2, rounded up to a power of two.
        const int fw = NextPowerOfTwo(std::max(w + kGlareGrid / 2, kKernelGrid));
        const int fh = NextPowerOfTwo(std::max(h + kGlareGrid / 2, kKernelGrid));

        // Kernel cache keyed by (files, frame size).
        if (!m_kernelValid || m_kernelPupil != m_pupilFile ||
            m_kernelLashes != m_lashesFile || m_kernelW != fw ||
            m_kernelH != fh)
        {
            m_kernelValid = BuildKernelSpectrum(m_pupilFile, m_lashesFile, fw,
                                                fh, &m_kernelRe, &m_kernelIm);
            m_kernelPupil = m_pupilFile;
            m_kernelLashes = m_lashesFile;
            m_kernelW = fw;
            m_kernelH = fh;
        }
        if (!m_kernelValid)
            return false;

        const size_t n = size_t(fw) * size_t(fh);
        const int off = kGlareGrid / 2; // legacy dst(x + kernel/2) offset
        std::vector<float> re(n), im(n);
        FFT2DPlan plan(fw, fh);

        m_layer.assign(size_t(w) * size_t(h), XYZColor(0.f));

        // (X, Y) packed, then (Z, imag = 0).
        for (int pair = 0; pair < 2; ++pair)
        {
            const int c0 = pair == 0 ? 0 : 2;
            const int c1 = pair == 0 ? 1 : -1;

            // Channel max of the thresholded source.
            float m0 = 0.f, m1 = 0.f;
            for (size_t i = 0; i < src.size(); ++i)
            {
                if (src[i][1] < absThreshold)
                    continue;
                m0 = std::max(m0, src[i][c0]);
                if (c1 >= 0)
                    m1 = std::max(m1, src[i][c1]);
            }
            // Legacy divides by the max unconditionally and produces NaN
            // on zero channels; deliberate divergence.
            if (m0 <= 0.f && m1 <= 0.f)
                continue;
            const float inv0 = m0 > 0.f ? 1.f / m0 : 0.f;
            const float inv1 = m1 > 0.f ? 1.f / m1 : 0.f;

            // The source is w wide, the canvas fw wide.
            std::fill(re.begin(), re.end(), 0.f);
            std::fill(im.begin(), im.end(), 0.f);
            tbb::parallel_for(tbb::blocked_range<int>(0, h),
                              [&](const tbb::blocked_range<int> &rows)
                              {
                                  for (int y = rows.begin(); y != rows.end();
                                       ++y)
                                      for (int x = 0; x < w; ++x)
                                      {
                                          const XYZColor &s =
                                              src[size_t(y) * w + x];
                                          if (s[1] < absThreshold)
                                              continue;
                                          const size_t o = size_t(y) * fw + x;
                                          re[o] = s[c0] * inv0;
                                          if (c1 >= 0)
                                              im[o] = s[c1] * inv1;
                                      }
                              });

            plan.Forward(re.data(), im.data());
            ComplexMul(re.data(), im.data(), m_kernelRe.data(),
                       m_kernelIm.data(), n);
            plan.Inverse(re.data(), im.data());

            // Centered crop, rescale, clamp >= 0.
            tbb::parallel_for(tbb::blocked_range<int>(0, h),
                              [&](const tbb::blocked_range<int> &rows)
                              {
                                  for (int y = rows.begin(); y != rows.end();
                                       ++y)
                                  {
                                      XYZColor *lrow =
                                          m_layer.data() + size_t(y) * w;
                                      const float *rrow =
                                          re.data() + size_t(y + off) * fw +
                                          off;
                                      const float *irow =
                                          im.data() + size_t(y + off) * fw +
                                          off;
                                      for (int x = 0; x < w; ++x)
                                      {
                                          lrow[x][c0] =
                                              std::max(0.f, rrow[x] * m0);
                                          if (c1 >= 0)
                                              lrow[x][c1] =
                                                  std::max(0.f, irow[x] * m1);
                                      }
                                  }
                              });
        }
        return true;
    }

    void GlareEffect::RebuildClassic(const std::vector<XYZColor> &src, int w,
                                     int h, float absThreshold)
    {
        const int maxRes = std::max(w, h);

        // Every pixel that is not bright enough is made black.
        std::vector<XYZColor> darkened(size_t(w) * size_t(h), XYZColor(0.f));
        tbb::parallel_for(tbb::blocked_range<int>(0, h),
                          [&](const tbb::blocked_range<int> &rows)
                          {
                              for (int y = rows.begin(); y != rows.end(); ++y)
                              {
                                  const XYZColor *srow =
                                      src.data() + size_t(y) * w;
                                  XYZColor *drow =
                                      darkened.data() + size_t(y) * w;
                                  for (int x = 0; x < w; ++x)
                                      if (srow[x][1] >= absThreshold)
                                          drow[x] = srow[x];
                              }
                          });

        m_layer.assign(size_t(w) * size_t(h), XYZColor(0.f));

        // Blades run in sequence, scratch reused.
        std::vector<XYZColor> rotated, blurred;
        const float radius = float(maxRes) * m_radius;
        const float invBlades = 1.f / float(m_blades);
        const int offX = (maxRes - w) / 2;
        const int offY = (maxRes - h) / 2;

        for (int b = 0; b < m_blades; ++b)
        {
            const float angle = 2.f * float(M_PI) * float(b) * invBlades;

            RotateImage(darkened, rotated, w, h, angle);
            HorizontalGaussianBlur(rotated, blurred, maxRes, maxRes, radius);
            RotateImage(blurred, rotated, maxRes, maxRes, -angle);

            // Center crop the canvas back onto the layer.
            tbb::parallel_for(tbb::blocked_range<int>(0, h),
                              [&](const tbb::blocked_range<int> &rows)
                              {
                                  for (int y = rows.begin(); y != rows.end();
                                       ++y)
                                  {
                                      const XYZColor *srow = rotated.data() +
                                          size_t(y + offY) * maxRes + offX;
                                      XYZColor *lrow =
                                          m_layer.data() + size_t(y) * w;
                                      for (int x = 0; x < w; ++x)
                                          lrow[x] += srow[x];
                                  }
                              });
        }

        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layer.size()),
                          [&](const tbb::blocked_range<size_t> &r)
                          {
                              for (size_t i = r.begin(); i != r.end(); ++i)
                                  m_layer[i] *= invBlades;
                          });
    }

    void GlareEffect::SetParameterValue(luxComponentParameters param,
                                        double value)
    {
        switch (param)
        {
        case LUX_FILM_GLARE_AMOUNT:
            m_amount = float(value);
            break;
        case LUX_FILM_GLARE_RADIUS:
            // Takes effect on the next layer update.
            m_radius = float(value);
            break;
        case LUX_FILM_GLARE_BLADES:
            m_blades = std::max(1, int(std::round(value)));
            break;
        case LUX_FILM_GLARE_THRESHOLD:
            m_threshold = float(value);
            break;
        case LUX_FILM_GLARE_MAP:
            m_useMap = value != 0.f;
            break;
        case LUX_FILM_UPDATEGLARELAYER:
            if (value != 0.f)
                m_dirty = true;
            break;
        case LUX_FILM_DELETEGLARELAYER:
            if (value != 0.f)
            {
                // Drop the layer and do not set dirty.
                m_layer.clear();
                m_layerW = m_layerH = 0;
                m_haveLayer = false;
                m_dirty = false;
            }
            break;
        default:
            break;
        }
    }

    bool GlareEffect::TryGetParameterValue(luxComponentParameters param,
                                           double &out) const
    {
        switch (param)
        {
        case LUX_FILM_GLARE_AMOUNT:
            out = m_amount;
            return true;
        case LUX_FILM_GLARE_RADIUS:
            out = m_radius;
            return true;
        case LUX_FILM_GLARE_BLADES:
            out = m_blades;
            return true;
        case LUX_FILM_GLARE_THRESHOLD:
            out = m_threshold;
            return true;
        case LUX_FILM_GLARE_MAP:
            out = m_useMap ? 1.0 : 0.0;
            return true;
        default:
            return false;
        }
    }

    void GlareEffect::SetStringParameterValue(luxComponentParameters param,
                                              const std::string &value)
    {
        switch (param)
        {
        case LUX_FILM_GLARE_PUPIL:
            m_pupilFile = value;
            break;
        case LUX_FILM_GLARE_LASHES:
            m_lashesFile = value;
            break;
        default:
            return;
        }
        // Specifying a map filename implies map mode.
        m_useMap = !m_pupilFile.empty() || !m_lashesFile.empty();
    }

    std::string
    GlareEffect::GetStringParameterValue(luxComponentParameters param) const
    {
        switch (param)
        {
        case LUX_FILM_GLARE_PUPIL:
            return m_pupilFile;
        case LUX_FILM_GLARE_LASHES:
            return m_lashesFile;
        default:
            return std::string();
        }
    }

    std::unique_ptr<FilmEffect>
    GlareEffect::CreateFilmEffect(const ParamSet &ps)
    {
        // Instantiated even when disabled so runtime enable works.
        return std::make_unique<GlareEffect>(
            ps.FindOneBool("glare_enabled", false),
            ps.FindOneFloat("glare_amount", 0.03f),
            ps.FindOneFloat("glare_radius", 0.03f),
            ps.FindOneInt("glare_blades", 3),
            ps.FindOneFloat("glare_threshold", 0.5f));
    }

    LUX2_REGISTER_FILM_EFFECT(GlareEffect, "glare");

} // namespace lux2
