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
            : m_count(n), m_invCount(1.f / float(n))
        {
            m_func.assign(f, f + n);
            m_cdf.resize(n + 1);
            m_cdf[0] = 0.f;
            for (uint32_t i = 0; i < n; ++i)
                m_cdf[i + 1] = m_cdf[i] + f[i] * m_invCount;
            // funcInt is the average of f over [0,1).
            m_funcInt = m_cdf[n];
            if (m_funcInt > 0.f)
            {
                const float inv = 1.f / m_funcInt;
                for (uint32_t i = 0; i < n; ++i)
                    m_func[i] *= inv;
                // Normalize the CDF to end at 1 so SampleContinuous's
                // upper_bound over u in [0,1) is correct.
                for (uint32_t i = 1; i <= n; ++i)
                    m_cdf[i] *= inv;
            }
        }

        // Draw x in [0,1]; *pdf is the density so that int pdf(x)dx == 1.
        float SampleContinuous(float u, float *pdf,
                               uint32_t *off = nullptr) const
        {
            if (u <= m_cdf[0])
            {
                *pdf = m_func[0];
                if (off)
                    *off = 0;
                return 0.f;
            }
            if (u >= m_cdf[m_count])
            {
                *pdf = m_func[m_count - 1];
                if (off)
                    *off = m_count - 1;
                return 1.f;
            }
            const float *ptr =
                std::upper_bound(m_cdf.data(), m_cdf.data() + m_count + 1, u);
            const uint32_t offset = uint32_t(ptr - m_cdf.data()) - 1;
            const float denom = m_cdf[offset + 1] - m_cdf[offset];
            const float du = denom > 0.f ? (u - m_cdf[offset]) / denom : 0.f;
            *pdf = m_func[offset];
            if (off)
                *off = offset;
            return (float(offset) + du) * m_invCount;
        }

        float Pdf(float u) const { return m_func[Offset(u)]; }
        float Average() const { return m_funcInt; }
        uint32_t Offset(float u) const
        {
            int64_t o = int64_t(u * float(m_count));
            if (o < 0)
                o = 0;
            if (o > int64_t(m_count - 1))
                o = int64_t(m_count - 1);
            return uint32_t(o);
        }
        uint32_t GetCount() const { return m_count; }

    private:
        std::vector<float> m_func, m_cdf;
        float m_funcInt = 0.f;
        uint32_t m_count;
        float m_invCount;
    };

    // 2D distribution over the unit square.
    class Distribution2D
    {
    public:
        Distribution2D(const float *data, uint32_t nu, uint32_t nv)
            : m_nu(nu), m_nv(nv), m_cond(), m_marginal(&s_zero, 1)
        {
            m_cond.reserve(nv);
            std::vector<float> marginal;
            marginal.reserve(nv);
            for (uint32_t v = 0; v < nv; ++v)
            {
                m_cond.emplace_back(data + size_t(v) * nu, nu);
                marginal.push_back(m_cond.back().Average());
            }
            m_marginal = Distribution1D(&marginal[0], nv);
        }

        // Draw (u,v) in [0,1)^2; *pdf is the joint density over the square.
        void SampleContinuous(float u0, float u1, float uv[2],
                              float *pdf) const
        {
            float pdfs[2];
            uint32_t v;
            uv[1] = m_marginal.SampleContinuous(u1, &pdfs[1], &v);
            uv[0] = m_cond[v].SampleContinuous(u0, &pdfs[0]);
            if (pdf)
                *pdf = pdfs[0] * pdfs[1];
        }

        float Pdf(float u, float v) const
        {
            return m_cond[m_marginal.Offset(v)].Pdf(u) * m_marginal.Pdf(v);
        }

        uint32_t GetWidth() const { return m_nu; }
        uint32_t GetHeight() const { return m_nv; }

    private:
        static inline float s_zero = 0.f;
        uint32_t m_nu, m_nv;
        std::vector<Distribution1D> m_cond;
        Distribution1D m_marginal;
    };

} // namespace lux2

#endif // LUX2_MCDISTRIBUTION_H
