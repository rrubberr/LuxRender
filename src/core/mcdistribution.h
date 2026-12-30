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

#ifndef LUX2_MCDISTRIBUTION_H
#define LUX2_MCDISTRIBUTION_H

#include <algorithm>
#include <cstdint>
#include <vector>

namespace lux2
{
// Piecewise-constant 1D distribution over [0,1),
class Distribution1D
{
  public:
    Distribution1D(const float *f, uint32_t n)
        : count_(n), invCount_(1.f / float(n))
    {
        func_.assign(f, f + n);
        cdf_.resize(n + 1);
        cdf_[0] = 0.f;
        for (uint32_t i = 0; i < n; ++i)
            cdf_[i + 1] = cdf_[i] + f[i] * invCount_;
        // funcInt is the average of f over [0,1).
        funcInt_ = cdf_[n];
        if (funcInt_ > 0.f)
            {
                const float inv = 1.f / funcInt_;
                for (uint32_t i = 0; i < n; ++i)
                    func_[i] *= inv;
                // Normalize the CDF to end at 1 so SampleContinuous's
                // upper_bound over u in [0,1) is correct.
                for (uint32_t i = 1; i <= n; ++i)
                    cdf_[i] *= inv;
            }
    }

    // Draw x in [0,1]; *pdf is the density so that int pdf(x)dx == 1.
    float
    SampleContinuous(float u, float *pdf, uint32_t *off = nullptr) const
    {
        if (u <= cdf_[0])
            {
                *pdf = func_[0];
                if (off)
                    *off = 0;
                return 0.f;
            }
        if (u >= cdf_[count_])
            {
                *pdf = func_[count_ - 1];
                if (off)
                    *off = count_ - 1;
                return 1.f;
            }
        const float *ptr
            = std::upper_bound(cdf_.data(), cdf_.data() + count_ + 1, u);
        const uint32_t offset = uint32_t(ptr - cdf_.data()) - 1;
        const float denom = cdf_[offset + 1] - cdf_[offset];
        const float du = denom > 0.f ? (u - cdf_[offset]) / denom : 0.f;
        *pdf = func_[offset];
        if (off)
            *off = offset;
        return (float(offset) + du) * invCount_;
    }

    float
    Pdf(float u) const
    {
        return func_[Offset(u)];
    }
    float
    Average() const
    {
        return funcInt_;
    }
    uint32_t
    Offset(float u) const
    {
        int64_t o = int64_t(u * float(count_));
        if (o < 0)
            o = 0;
        if (o > int64_t(count_ - 1))
            o = int64_t(count_ - 1);
        return uint32_t(o);
    }
    uint32_t
    GetCount() const
    {
        return count_;
    }

  private:
    std::vector<float> func_, cdf_;
    float funcInt_ = 0.f;
    uint32_t count_;
    float invCount_;
};

// 2D distribution over the unit square.
class Distribution2D
{
  public:
    Distribution2D(const float *data, uint32_t nu, uint32_t nv)
        : nu_(nu), nv_(nv), cond_(), marginal_(&s_zero, 1)
    {
        cond_.reserve(nv);
        std::vector<float> marginal;
        marginal.reserve(nv);
        for (uint32_t v = 0; v < nv; ++v)
            {
                cond_.emplace_back(data + size_t(v) * nu, nu);
                marginal.push_back(cond_.back().Average());
            }
        marginal_ = Distribution1D(&marginal[0], nv);
    }

    // Draw (u,v) in [0,1)^2; *pdf is the joint density over the square.
    void
    SampleContinuous(float u0, float u1, float uv[2], float *pdf) const
    {
        float pdfs[2];
        uint32_t v;
        uv[1] = marginal_.SampleContinuous(u1, &pdfs[1], &v);
        uv[0] = cond_[v].SampleContinuous(u0, &pdfs[0]);
        if (pdf)
            *pdf = pdfs[0] * pdfs[1];
    }

    float
    Pdf(float u, float v) const
    {
        return cond_[marginal_.Offset(v)].Pdf(u) * marginal_.Pdf(v);
    }

    uint32_t
    GetWidth() const
    {
        return nu_;
    }
    uint32_t
    GetHeight() const
    {
        return nv_;
    }

  private:
    static inline float s_zero = 0.f;
    uint32_t nu_, nv_;
    std::vector<Distribution1D> cond_;
    Distribution1D marginal_;
};

} // namespace lux2

#endif // LUX2_MCDISTRIBUTION_H
