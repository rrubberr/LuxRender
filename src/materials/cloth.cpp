/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
 *                                                                         *1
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

// Woven cloth after Irawan & Marschner

// The original code is adapted from Mitsuba (Wenzel Jakob) by permission and
// implements the model described in Piti Irawan's PhD thesis "The Appearance
// of Woven Materials".

#include "materials/cloth.h"

#include "core/bsdf_util.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/register.h"
#include "core/sampling.h"
#include "materials/perlin_table.h"

#include <enoki/array.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace lux2
{

    namespace
    {
        // -----------------------------------------------------------------
        // Shared constants
        // -----------------------------------------------------------------
        constexpr float TEA_ROUNDS = 8;
        constexpr float DEG_TO_RAD = 0.017453292519943295f;
        inline float toRadians(float d) { return d * DEG_TO_RAD; }

        // =================================================================
        // Scalar reference helpers
        // =================================================================

        // Legacy RandomGenerator(tn) taus113, seed 1.
        struct ScalarTaus
        {
            uint32_t z1, z2, z3, z4;
            static uint32_t LCG(uint32_t n) { return 69069u * n; }
            explicit ScalarTaus(uint32_t s)
            {
                if (!s)
                    s = 1u;
                z1 = LCG(s);
                if (z1 < 2u)
                    z1 += 2u;
                z2 = LCG(z1);
                if (z2 < 8u)
                    z2 += 8u;
                z3 = LCG(z2);
                if (z3 < 16u)
                    z3 += 16u;
                z4 = LCG(z3);
                if (z4 < 128u)
                    z4 += 128u;
                for (int i = 0; i < 10; ++i)
                    generate();
            }
            uint32_t generate()
            {
                const uint32_t M = 0xffffffffu;
                const uint32_t b1 = (((z1 << 6) & M) ^ z1) >> 13;
                z1 = (((z1 & 4294967294u) << 18) & M) ^ b1;
                const uint32_t b2 = (((z2 << 2) & M) ^ z2) >> 27;
                z2 = (((z2 & 4294967288u) << 2) & M) ^ b2;
                const uint32_t b3 = (((z3 << 13) & M) ^ z3) >> 21;
                z3 = (((z3 & 4294967280u) << 7) & M) ^ b3;
                const uint32_t b4 = (((z4 << 3) & M) ^ z4) >> 12;
                z4 = (((z4 & 4294967168u) << 13) & M) ^ b4;
                return z1 ^ z2 ^ z3 ^ z4;
            }
            float floatValue()
            {
                return (generate() & 0x00ffffffu) * (1.f / (0x00ffffffu + 1u));
            }
        };

        uint64_t scalarTea(uint32_t v0, uint32_t v1, int rounds = 4)
        {
            uint32_t sum = 0;
            for (int i = 0; i < rounds; ++i)
            {
                sum += 0x9e3779b9;
                v0 += ((v1 << 4) + 0xA341316C) ^
                      (v1 + sum) ^ ((v1 >> 5) + 0xC8013EA4);
                v1 += ((v0 << 4) + 0xAD90777D) ^
                      (v0 + sum) ^ ((v0 >> 5) + 0x7E95761E);
            }
            return (uint64_t(v1) << 32) + v0;
        }

        float scalarTeaFloat(uint32_t v0, uint32_t v1, int rounds = 4)
        {
            union
            {
                uint32_t u;
                float f;
            } x;
            x.u = ((scalarTea(v0, v1, rounds) & 0xFFFFFFFFu) >> 9) |
                  0x3f800000u;
            return x.f - 1.0f;
        }

        float scalarFade(float t)
        {
            return t * t * t * (t * (t * 6 - 15) + 10);
        }

        float scalarGrad(int h, float x, float y, float z)
        {
            h &= 15;
            float u = h < 8 ? x : y;
            float v = h < 4 ? y : (h == 12 || h == 14) ? x
                                                       : z;
            return ((h & 1) == 0 ? u : -u) + ((h & 2) == 0 ? v : -v);
        }

        // newPerlin(x, 0, 0) collapses to a 1D gradient interpolation.
        float scalarPerlin1(float x)
        {
            const float fx = std::floor(x);
            const int X = int(fx) & PERLIN_MASK;
            const float xf = x - fx;
            const float uf = scalarFade(xf);
            const int A = PERLIN_HASH[X] + 0;
            const int AA = PERLIN_HASH[A] + 0;
            const int B = PERLIN_HASH[(X + 1) & PERLIN_MASK] + 0;
            const int BA = PERLIN_HASH[B] + 0;
            const float g0 = scalarGrad(PERLIN_HASH[AA], xf, 0.f, 0.f);
            const float g1 = scalarGrad(PERLIN_HASH[BA], xf - 1.f, 0.f, 0.f);
            return g0 + uf * (g1 - g0);
        }

        float scalarVonMises(float cosX, float b)
        {
            const float factor = std::exp(b * cosX) * INV_TWOPI;
            const float absB = std::fabs(b);
            if (absB <= 3.75f)
            {
                const float t0 = absB / 3.75f;
                const float t = t0 * t0;
                return factor / (1.0f + t * (3.5156229f + t * (3.0899424f +
                                                               t * (1.2067492f + t * (0.2659732f +
                                                                                      t * (0.0360768f + t * 0.0045813f))))));
            }
            const float t = 3.75f / absB;
            return factor * std::sqrt(absB) /
                   (std::exp(absB) * (0.39894228f + t * (0.01328592f +
                                                         t * (0.00225319f +
                                                              t * (-0.00157565f +
                                                                   t * (0.00916281f +
                                                                        t * (-0.02057706f +
                                                                             t * (0.02635537f +
                                                                                  t * (-0.01647633f + t * 0.00392377f)))))))));
        }

        float scalarSeeliger(float c1, float c2)
        {
            const float al = 1.f; // sg_s / (sg_a + sg_s) with (0, 1)
            c1 = std::max(0.f, c1);
            c2 = std::max(0.f, c2);
            if (c1 == 0.0f || c2 == 0.0f)
                return 0.0f;
            return al * INV_TWOPI * .5f * c1 * c2 / (c1 + c2);
        }

        float scalarSmoothStep(float lo, float hi, float value)
        {
            const float v =
                std::min(std::max((value - lo) / (hi - lo), 0.f), 1.f);
            return v * v * (-2.f * v + 3.f);
        }

        float scalarRoc(float u, float umaxMod, float kappa, float width,
                        float length)
        {
            const float rhat = 1.0f + kappa * (1.0f + 1.0f / std::tan(umaxMod));
            const float a = 0.5f * width;
            if (rhat == 1.0f)
                return 0.5f * length / std::sin(umaxMod) - a;
            if (rhat > 0.0f)
            {
                const float tmax = std::atan(rhat * std::tan(umaxMod));
                const float bhat =
                    (0.5f * length - a * std::sin(umaxMod)) / std::sin(tmax);
                const float ahat = bhat / rhat;
                const float t = std::atan(rhat * std::tan(u));
                return std::pow(bhat * bhat * std::cos(t) * std::cos(t) +
                                    ahat * ahat * std::sin(t) * std::sin(t),
                                1.5f) /
                       (ahat * bhat);
            }
            if (rhat < 0.0f)
            {
                const float tmax = -std::atanh(rhat * std::tan(umaxMod));
                const float bhat =
                    (0.5f * length - a * std::sin(umaxMod)) / std::sinh(tmax);
                const float ahat = bhat / rhat;
                const float t = -std::atanh(rhat * std::tan(u));
                return -std::pow(bhat * bhat * std::cosh(t) * std::cosh(t) +
                                     ahat * ahat * std::sinh(t) * std::sinh(t),
                                 1.5f) /
                       (ahat * bhat);
            }
            const float tmax = std::tan(umaxMod);
            const float ahat =
                (0.5f * length - a * std::sin(umaxMod)) / (2.f * tmax);
            const float t = std::tan(u);
            return 2.f * ahat * std::pow(1.f + t * t, 1.5f);
        }

        using ScalarYarn = ClothMaterial::Yarn;

        float scalarFilament(const ClothMaterial::WeaveData &w, float omix,
                             float omiy, float omiz, float omrx, float omry,
                             float omrz, float u, float v, float umaxMod,
                             const ScalarYarn &y)
        {
            if (w.ss < 0.0f || w.ss >= 1.0f)
                return 0.0f;
            if (y.width * std::sin(umaxMod) >= y.length)
                return 0.0f;
            if (y.kappa < -1.0f)
                return 0.0f;

            float hx = omrx + omix, hy = omry + omiy, hz = omrz + omiz;
            const float hl = std::sqrt(hx * hx + hy * hy + hz * hz);
            if (hl == 0.f)
                return 0.f;
            hx /= hl;
            hy /= hl;
            hz /= hl;

            const float u_of_v = std::atan2(hy, hz);
            if (std::fabs(u_of_v) >= umaxMod)
                return 0.f;
            const float delta_u = umaxMod * w.hWidth;
            if (std::fabs(u_of_v - u) >= delta_u)
                return 0.f;

            const float nx = std::sin(v), ny = std::sin(u_of_v) * std::cos(v),
                        nz = std::cos(u_of_v) * std::cos(v);
            const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            const float nnx = nx / nl, nny = ny / nl, nnz = nz / nl;
            // t = normalize((0, cos(u_of_v), -sin(u_of_v)))
            const float tx = 0.f, ty = std::cos(u_of_v), tz = -std::sin(u_of_v);

            const float R = scalarRoc(std::min(std::fabs(u_of_v),
                                               (1.f - w.ss) * umaxMod),
                                      (1.f - w.ss) * umaxMod, y.kappa, y.width,
                                      y.length);
            const float a = 0.5f * y.width;
            // t x h
            const float chx = ty * hz - tz * hy;
            const float oirx = omix + omrx, oiry = omiy + omry,
                        oirz = omiz + omrz;
            const float oirl = std::sqrt(oirx * oirx + oiry * oiry + oirz * oirz);
            const float Gu =
                a * (R + a * std::cos(v)) / (oirl * std::fabs(chx));
            const float dotIi = omix * omrx + omiy * omry + omiz * omrz;
            const float fc = w.alpha + scalarVonMises(-dotIi, w.beta);
            float As = scalarSeeliger(nnx * omix + nny * omiy + nnz * omiz,
                                      nnx * omrx + nny * omry + nnz * omrz);
            if (w.ss > 0.0f)
                As *= scalarSmoothStep(
                    0.f, 1.f,
                    (umaxMod - std::fabs(u_of_v)) / (w.ss * umaxMod));
            const float fs = Gu * fc * As;
            return fs * M_PI / w.hWidth;
        }

        float scalarStaple(const ClothMaterial::WeaveData &w, float omix,
                           float omiy, float omiz, float omrx, float omry,
                           float omrz, float u, float v, float umaxMod,
                           const ScalarYarn &y)
        {
            if (y.width * std::sin(umaxMod) >= y.length)
                return 0.0f;
            if (y.kappa < -1.0f)
                return 0.0f;

            float hx = omix + omrx, hy = omiy + omry, hz = omiz + omrz;
            const float hl = std::sqrt(hx * hx + hy * hy + hz * hz);
            if (hl == 0.f)
                return 0.f;
            hx /= hl;
            hy /= hl;
            hz /= hl;

            const float den =
                std::sqrt(hx * hx + std::pow(hy * std::sin(u) + hz * std::cos(u),
                                             2.0f)) *
                std::tan(y.psi);
            const float D = (hy * std::cos(u) - hz * std::sin(u)) / den;
            if (!(std::fabs(D) < 1.f))
                return 0.f;
            const float v_of_u =
                std::atan2(-hy * std::sin(u) - hz * std::cos(u), hx) +
                std::acos(D);

            const float delta_v = .5f * M_PI * w.hWidth;
            if (std::fabs(v_of_u - v) >= delta_v)
                return 0.f;

            const float nx = std::sin(v_of_u),
                        ny = std::sin(u) * std::cos(v_of_u),
                        nz = std::cos(u) * std::cos(v_of_u);
            const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            const float nnx = nx / nl, nny = ny / nl, nnz = nz / nl;

            const float R =
                scalarRoc(std::fabs(u), umaxMod, y.kappa, y.width, y.length);
            const float a = 0.5f * y.width;
            const float oirx = omix + omrx, oiry = omiy + omry,
                        oirz = omiz + omrz;
            const float oirl = std::sqrt(oirx * oirx + oiry * oiry + oirz * oirz);
            const float nh = nnx * hx + nny * hy + nnz * hz;
            const float Gv =
                a * (R + a * std::cos(v_of_u)) /
                (oirl * nh * std::fabs(std::sin(y.psi)));
            const float dotIi = omix * omrx + omiy * omry + omiz * omrz;
            const float fc = w.alpha + scalarVonMises(-dotIi, w.beta);
            const float A = scalarSeeliger(nnx * omix + nny * omiy + nnz * omiz,
                                           nnx * omrx + nny * omry + nnz * omrz);
            const float fs = Gv * fc * A;
            return fs * 2.0f * umaxMod / w.hWidth;
        }

        void scalarGetUV(const ClothMaterial::WeaveData &w, const ScalarYarn &y,
                         float centerX, float centerY, float xyx, float xyy,
                         float *uvx, float *uvy, float *umaxMod)
        {
            *umaxMod = y.umax;
            if (w.period > 0.f)
            {
                const float random1 = scalarPerlin1(
                    (centerX * (w.tileHeight * w.repeatV +
                                scalarTeaFloat(uint32_t(centerX),
                                               uint32_t(2.f * centerY),
                                               int(TEA_ROUNDS))) +
                     centerY) /
                    w.period);
                const float random2 = scalarPerlin1(
                    (centerY * (w.tileWidth * w.repeatU +
                                scalarTeaFloat(uint32_t(centerX),
                                               uint32_t(2.f * centerY + 1.f),
                                               int(TEA_ROUNDS))) +
                     centerX) /
                    w.period);
                if (y.warp)
                    *umaxMod += random1 * w.dWarpUmaxOverDWarp +
                                random2 * w.dWarpUmaxOverDWeft;
                else
                    *umaxMod += random1 * w.dWeftUmaxOverDWarp +
                                random2 * w.dWeftUmaxOverDWeft;
            }
            if (y.warp)
            {
                *uvx = xyy * 2.f * *umaxMod / y.length;
                *uvy = xyx * M_PI / y.width;
            }
            else
            {
                *uvx = xyx * 2.f * *umaxMod / y.length;
                *uvy = -xyy * M_PI / y.width;
            }
        }

        float scalarEvalIntegrand(const ClothMaterial::WeaveData &w,
                                  const ScalarYarn &y, float uvx, float uvy,
                                  float umaxMod, float omix, float omiy,
                                  float omiz, float omrx, float omry,
                                  float omrz)
        {
            if (!y.warp)
            {
                // Rotate pi/2 about z: (x, y) -> (y, -x).
                float t;
                t = omix;
                omix = omiy;
                omiy = -t;
                t = omrx;
                omrx = omry;
                omry = -t;
            }
            float base;
            if (y.psi != 0.0f)
                base = scalarStaple(w, omix, omiy, omiz, omrx, omry, omrz, uvx,
                                    uvy, umaxMod, y);
            else
                base = scalarFilament(w, omix, omiy, omiz, omrx, omry, omrz,
                                      uvx, uvy, umaxMod, y);
            const float area =
                y.warp ? (w.warpArea + w.weftArea) / w.warpArea
                       : (w.warpArea + w.weftArea) / w.weftArea;
            return base * area;
        }

        // Legacy evalSpecular: flip both directions to the +z hemisphere.
        float scalarEvalSpecular(const ClothMaterial::WeaveData &w,
                                 const ScalarYarn &y, float uvx, float uvy,
                                 float umaxMod, float wox, float woy, float woz,
                                 float wix, float wiy, float wiz)
        {
            if (wiz < 0.f)
            {
                wix = -wix;
                wiy = -wiy;
                wiz = -wiz;
            }
            if (woz < 0.f)
            {
                wox = -wox;
                woy = -woy;
                woz = -woz;
            }
            return scalarEvalIntegrand(w, y, uvx, uvy, umaxMod, wix, wiy, wiz,
                                       wox, woy, woz);
        }

        const ScalarYarn *scalarGetYarn(const ClothMaterial::WeaveData &w,
                                        float u_i, float v_i, float *uvx,
                                        float *uvy, float *umax, float *scale,
                                        float *centerX, float *centerY)
        {
            const float u = u_i * w.repeatU;
            const int bu = int(std::floor(u));
            const float ou = u - bu;
            const float v = v_i * w.repeatV;
            const int bv = int(std::floor(v));
            const float ov = v - bv;
            const int lx = std::min(w.tileWidth - 1, int(std::floor(ou * w.tileWidth)));
            const int ly = w.tileHeight - 1 -
                           std::min(w.tileHeight - 1,
                                    int(std::floor(ov * w.tileHeight)));
            const int yarnID = w.pattern[lx + w.tileWidth * ly] - 1;
            const ScalarYarn &y = w.yarns[yarnID];

            const float cx = (bu + y.centerU) * w.tileWidth;
            const float cy = (bv + y.centerV) * w.tileHeight;
            const float xyx = (ou - y.centerU) * w.tileWidth;
            const float xyy = (ov - y.centerV) * w.tileHeight;
            scalarGetUV(w, y, cx, cy, xyx, xyy, uvx, uvy, umax);
            if (centerX)
                *centerX = cx + xyx;
            if (centerY)
                *centerY = cy + xyy;

            if (w.fineness > 0.0f)
            {
                const uint32_t index1 = uint32_t((cx + xyx) * w.fineness);
                const uint32_t index2 = uint32_t((cy + xyy) * w.fineness);
                const float xi =
                    scalarTeaFloat(index1, index2, int(TEA_ROUNDS));
                *scale *= std::min(-std::log(xi), 10.0f);
            }
            return &y;
        }

        // Legacy cosine sample (scalar) about +z.
        void scalarCosineSample(float u1, float u2, float *x, float *y, float *z)
        {
            const float sx = 2.f * u1 - 1.f, sy = 2.f * u2 - 1.f;
            float r, theta;
            if (sx >= -sy)
            {
                if (sx > sy)
                {
                    r = sx;
                    theta = sy > 0.f ? sy / r : 8.f + sy / r;
                }
                else
                {
                    r = sy;
                    theta = 2.f - sx / r;
                }
            }
            else
            {
                if (sx <= sy)
                {
                    r = -sx;
                    theta = 4.f - sy / r;
                }
                else
                {
                    r = -sy;
                    theta = 6.f + sx / r;
                }
            }
            theta *= float(M_PI) * 0.25f;
            if (sx == 0.f && sy == 0.f)
            {
                r = 0.f;
                theta = 0.f;
            }
            *x = r * std::cos(theta);
            *y = r * std::sin(theta);
            *z = std::sqrt(std::max(0.f, 1.f - (*x) * (*x) - (*y) * (*y)));
        }

        float estimateSpecularNormalization(const ClothMaterial::WeaveData &w)
        {
            ScalarTaus rng(1);
            const int nSamples = 100000;
            double result = 0.0;
            for (int i = 0; i < nSamples; ++i)
            {
                float wx, wy, wz, ox, oy, oz;
                scalarCosineSample(rng.floatValue(), rng.floatValue(), &wx,
                                   &wy, &wz);
                scalarCosineSample(rng.floatValue(), rng.floatValue(), &ox, &oy,
                                   &oz);
                float uvx, uvy, umax, scale = 1.f, cx, cy;
                const ScalarYarn *y =
                    scalarGetYarn(w, rng.floatValue(), rng.floatValue(), &uvx,
                                  &uvy, &umax, &scale, &cx, &cy);
                result += double(scalarEvalSpecular(w, *y, uvx, uvy, umax, ox,
                                                    oy, oz, wx, wy, wz)) *
                          double(scale);
            }
            return result > 0.f ? float(nSamples / result) : 0.f;
        }

        // =================================================================
        // Vectorised helpers
        // =================================================================
        struct Frame
        {
            Vector3fP sn, tn, nn;
            Vector3fP toLocal(const Vector3fP &w) const
            {
                return Vector3fP(dot(w, sn), dot(w, tn), dot(w, nn));
            }
            Vector3fP toWorld(const Vector3fP &v) const
            {
                return fmadd(sn, v.x(), fmadd(tn, v.y(), nn * v.z()));
            }
        };

        inline Frame makeFrame(const DifferentialGeometryP &dg)
        {
            return {Vector3fP(dg.dp_ds.x(), dg.dp_ds.y(), dg.dp_ds.z()),
                    Vector3fP(dg.dp_dt.x(), dg.dp_dt.y(), dg.dp_dt.z()),
                    Vector3fP(dg.n.x(), dg.n.y(), dg.n.z())};
        }

        inline Int32P gatherHash(const Int32P &idx)
        {
            return gather<Int32P>(PERLIN_HASH, idx);
        }

        FloatP vecPerlin1(const FloatP &x)
        {
            const FloatP fx = floor(x);
            const Int32P X = Int32P(fx) & PERLIN_MASK;
            const FloatP xf = x - fx;
            const FloatP uf = xf * xf * xf * (xf * (xf * 6.f - 15.f) + 10.f);
            const Int32P A = gatherHash(X);
            const Int32P AA = gatherHash(A);
            const Int32P B = gatherHash((X + 1) & PERLIN_MASK);
            const Int32P BA = gatherHash(B);
            const Int32P h0 = gatherHash(AA) & 15;
            const Int32P h1 = gatherHash(BA) & 15;
            // grad(h, xf, 0, 0): u = h<8 ? xf : 0 ; v = (h==12||h==14) ? xf : 0
            const FloatP g0u = select(h0 < 8, xf, FloatP(0.f));
            const FloatP g0v =
                select((h0 == 12) || (h0 == 14), xf, FloatP(0.f));
            const FloatP g0 = select((h0 & 1) == 0, g0u, -g0u) +
                              select((h0 & 2) == 0, g0v, -g0v);
            const FloatP xm = xf - FloatP(1.f);
            const FloatP g1u = select(h1 < 8, xm, FloatP(0.f));
            const FloatP g1v =
                select((h1 == 12) || (h1 == 14), xm, FloatP(0.f));
            const FloatP g1 = select((h1 & 1) == 0, g1u, -g1u) +
                              select((h1 & 2) == 0, g1v, -g1v);
            return fmadd(uf, g1 - g0, g0);
        }

        UInt32P vecTea(UInt32P v0, UInt32P v1, int rounds)
        {
            UInt32P sum(0u);
            for (int i = 0; i < rounds; ++i)
            {
                sum += UInt32P(0x9e3779b9u);
                v0 += ((v1 << 4) + UInt32P(0xA341316Cu)) ^
                      (v1 + sum) ^
                      ((v1 >> 5) + UInt32P(0xC8013EA4u));
                v1 += ((v0 << 4) + UInt32P(0xAD90777Du)) ^
                      (v0 + sum) ^
                      ((v0 >> 5) + UInt32P(0x7E95761Eu));
            }
            // Legacy returns (v1<<32)+v0; teaFloat keeps only the low v0 word.
            return v0;
        }

        FloatP vecTeaFloat(const UInt32P &v0, const UInt32P &v1, int rounds)
        {
            const UInt32P r = (vecTea(v0, v1, rounds) >> 9) | UInt32P(0x3f800000u);
            return enoki::reinterpret_array<FloatP>(r) - FloatP(1.f);
        }

        // Numeric float -> uint32 (truncation) where legacy (uint32_t) casts.
        inline UInt32P floatToU32(const FloatP &v)
        {
            return UInt32P(Int32P(v));
        }

        FloatP vecVonMises(const FloatP &cosX, float b)
        {
            const FloatP factor = exp(FloatP(b) * cosX) * INV_TWOPI;
            const float absB = std::fabs(b);
            if (absB <= 3.75f)
            {
                const float t0 = absB / 3.75f;
                const float t = t0 * t0;
                return factor / (1.0f + t * (3.5156229f + t * (3.0899424f +
                                                               t * (1.2067492f + t * (0.2659732f +
                                                                                      t * (0.0360768f + t * 0.0045813f))))));
            }
            const float t = 3.75f / absB;
            return factor * std::sqrt(absB) /
                   (std::exp(absB) * (0.39894228f + t * (0.01328592f +
                                                         t * (0.00225319f +
                                                              t * (-0.00157565f +
                                                                   t * (0.00916281f +
                                                                        t * (-0.02057706f +
                                                                             t * (0.02635537f +
                                                                                  t * (-0.01647633f + t * 0.00392377f)))))))));
        }

        FloatP vecSeeliger(const FloatP &c1In, const FloatP &c2In)
        {
            const FloatP c1 = max(c1In, FloatP(0.f));
            const FloatP c2 = max(c2In, FloatP(0.f));
            const FloatP val =
                INV_TWOPI * .5f * c1 * c2 / max(c1 + c2, EPS_DENOM);
            return select((c1 > FloatP(0.f)) && (c2 > FloatP(0.f)), val,
                          FloatP(0.f));
        }

        FloatP vecSmoothStep(float lo, float hi, const FloatP &value)
        {
            const FloatP v = clamp((value - FloatP(lo)) / FloatP(hi - lo),
                                   FloatP(0.f), FloatP(1.f));
            return v * v * (-FloatP(2.f) * v + FloatP(3.f));
        }

        FloatP vecRoc(const FloatP &u, const FloatP &umaxMod,
                      const FloatP &kappa, const FloatP &width,
                      const FloatP &length)
        {
            const FloatP rhat =
                FloatP(1.f) + kappa * (FloatP(1.f) + rcp(tan(umaxMod)));
            const FloatP a = FloatP(0.5f) * width;
            const FloatP sinUmax = sin(umaxMod);

            // circle
            const FloatP rCircle = FloatP(0.5f) * length * rcp(sinUmax) - a;

            // ellipse
            const FloatP tmaxE = atan(rhat * tan(umaxMod));
            const FloatP bhatE =
                (FloatP(0.5f) * length - a * sinUmax) * rcp(sin(tmaxE));
            const FloatP ahatE = bhatE * rcp(rhat);
            const FloatP tE = atan(rhat * tan(u));
            const FloatP rocE =
                pow(sqr(bhatE) * sqr(cos(tE)) + sqr(ahatE) * sqr(sin(tE)),
                    FloatP(1.5f)) *
                rcp(ahatE * bhatE);

            // hyperbola
            const FloatP argH = clamp(rhat * tan(umaxMod), FloatP(-0.999999f),
                                      FloatP(0.999999f));
            const FloatP tmaxH = -atanh(argH);
            const FloatP bhatH =
                (FloatP(0.5f) * length - a * sinUmax) * rcp(sinh(tmaxH));
            const FloatP ahatH = bhatH * rcp(rhat);
            const FloatP argHu = clamp(rhat * tan(u), FloatP(-0.999999f),
                                       FloatP(0.999999f));
            const FloatP tH = -atanh(argHu);
            const FloatP rocH =
                -pow(sqr(bhatH) * sqr(cosh(tH)) + sqr(ahatH) * sqr(sinh(tH)),
                     FloatP(1.5f)) *
                rcp(ahatH * bhatH);

            // parabola
            const FloatP tmaxP = tan(umaxMod);
            const FloatP ahatP =
                (FloatP(0.5f) * length - a * sinUmax) *
                rcp(FloatP(2.f) * tmaxP + copysign(EPS_DENOM, tmaxP));
            const FloatP tP = tan(u);
            const FloatP rocP =
                FloatP(2.f) * ahatP * pow(FloatP(1.f) + sqr(tP), FloatP(1.5f));

            const MaskP isCircle = eq(rhat, FloatP(1.f));
            const MaskP isEllipse = !isCircle && (rhat > FloatP(0.f));
            const MaskP isHyper = (rhat < FloatP(0.f));
            return select(isCircle, rCircle,
                          select(isEllipse, rocE,
                                 select(isHyper, rocH, rocP)));
        }

        // Irawan filament integrand. om_i/om_r already +z.
        FloatP vecFilament(const ClothMaterial::WeaveData &w,
                           const Vector3fP &omI, const Vector3fP &omR,
                           const FloatP &u, const FloatP &v,
                           const FloatP &umaxMod, const FloatP &kappa,
                           const FloatP &width, const FloatP &length)
        {
            const MaskP guard = (w.ss >= 0.f) && (w.ss < 1.f);
            Vector3fP h = omR + omI;
            const FloatP hl2 = dot(h, h);
            enoki::masked(h, hl2 > FloatP(0.f)) =
                h * rsqrt(max(hl2, EPS_DENOM));
            const FloatP u_of_v = atan2(h.y(), h.z());
            const FloatP delta_u = umaxMod * FloatP(w.hWidth);

            const FloatP nx = sin(v), ny = sin(u_of_v) * cos(v),
                         nz = cos(u_of_v) * cos(v);
            const FloatP nl = rsqrt(max(sqr(nx) + sqr(ny) + sqr(nz), EPS_DENOM));
            const Vector3fP n(nx * nl, ny * nl, nz * nl);
            const Vector3fP tRaw(FloatP(0.f), cos(u_of_v), -sin(u_of_v));
            const FloatP tl = rsqrt(max(sqr(tRaw.y()) + sqr(tRaw.z()), EPS_DENOM));
            const Vector3fP t(FloatP(0.f), tRaw.y() * tl, tRaw.z() * tl);

            const FloatP R = vecRoc(min(abs(u_of_v), (FloatP(1.f) - FloatP(w.ss)) * umaxMod),
                                    (FloatP(1.f) - FloatP(w.ss)) * umaxMod,
                                    kappa, width, length);
            const FloatP a = FloatP(0.5f) * width;
            const Vector3fP ch = enoki::cross(t, h);
            const Vector3fP oir = omI + omR;
            const FloatP Gu = a * (R + a * cos(v)) /
                              (max(norm(oir), EPS_DENOM) * max(abs(ch.x()), EPS_DENOM));
            const FloatP fc =
                FloatP(w.alpha) + vecVonMises(-dot(omI, omR), w.beta);
            FloatP As = vecSeeliger(dot(n, omI), dot(n, omR));
            if (w.ss > 0.f)
                As *= vecSmoothStep(0.f, 1.f,
                                    (umaxMod - abs(u_of_v)) /
                                        (FloatP(w.ss) * umaxMod));
            const FloatP fs = Gu * fc * As;
            const FloatP val = fs * FloatP(M_PI) / FloatP(w.hWidth);
            const MaskP ok = guard && (width * sin(umaxMod) < length) &&
                             (kappa >= FloatP(-1.f)) && (hl2 > FloatP(0.f)) &&
                             (abs(u_of_v) < umaxMod) &&
                             (abs(u_of_v - u) < delta_u);
            return select(ok, val, FloatP(0.f));
        }

        FloatP vecStaple(const ClothMaterial::WeaveData &w,
                         const Vector3fP &omI, const Vector3fP &omR,
                         const FloatP &u, const FloatP &v,
                         const FloatP &umaxMod, const FloatP &psi,
                         const FloatP &kappa, const FloatP &width,
                         const FloatP &length)
        {
            Vector3fP h = omI + omR;
            const FloatP hl2 = dot(h, h);
            enoki::masked(h, hl2 > FloatP(0.f)) =
                h * rsqrt(max(hl2, EPS_DENOM));

            const FloatP sinU = sin(u), cosU = cos(u);
            const FloatP den =
                sqrt(sqr(h.x()) + sqr(h.y() * sinU + h.z() * cosU)) * tan(psi);
            const FloatP D = (h.y() * cosU - h.z() * sinU) /
                             (den + copysign(EPS_DENOM, den));
            const FloatP v_of_u =
                atan2(-h.y() * sinU - h.z() * cosU, h.x()) + acos(clamp(D, FloatP(-1.f), FloatP(1.f)));
            const FloatP delta_v = FloatP(.5f) * FloatP(M_PI) * FloatP(w.hWidth);

            const FloatP nx = sin(v_of_u), ny = sin(u) * cos(v_of_u),
                         nz = cos(u) * cos(v_of_u);
            const FloatP nl = rsqrt(max(sqr(nx) + sqr(ny) + sqr(nz), EPS_DENOM));
            const Vector3fP n(nx * nl, ny * nl, nz * nl);

            const FloatP R = vecRoc(abs(u), umaxMod, kappa, width, length);
            const FloatP a = FloatP(0.5f) * width;
            const Vector3fP oir = omI + omR;
            const FloatP nh = dot(n, h);
            const FloatP Gv = a * (R + a * cos(v_of_u)) /
                              (max(norm(oir), EPS_DENOM) * max(abs(nh), EPS_DENOM) *
                               max(abs(sin(psi)), EPS_DENOM));
            const FloatP fc =
                FloatP(w.alpha) + vecVonMises(-dot(omI, omR), w.beta);
            const FloatP A = vecSeeliger(dot(n, omI), dot(n, omR));
            const FloatP fs = Gv * fc * A;
            const FloatP val = fs * FloatP(2.0f) * umaxMod / FloatP(w.hWidth);
            const MaskP ok = (width * sin(umaxMod) < length) &&
                             (kappa >= FloatP(-1.f)) && (hl2 > FloatP(0.f)) &&
                             (abs(D) < FloatP(1.f)) &&
                             (abs(v_of_u - v) < delta_v);
            return select(ok, val, FloatP(0.f));
        }

        FloatP vecEvalIntegrand(const ClothMaterial::WeaveData &w,
                                const Vector3fP &omIIn, const Vector3fP &omRIn,
                                const FloatP &uvx, const FloatP &uvy,
                                const FloatP &umaxMod, const FloatP &psi,
                                const FloatP &kappa, const FloatP &width,
                                const FloatP &length, const MaskP &isWarp)
        {
            // Weft rotates directions pi/2 about z: (x, y) -> (y, -x).
            auto rot = [](const Vector3fP &v)
            {
                return Vector3fP(v.y(), -v.x(), v.z());
            };
            const Vector3fP omI = select(isWarp, omIIn, rot(omIIn));
            const Vector3fP omR = select(isWarp, omRIn, rot(omRIn));

            const FloatP fil =
                vecFilament(w, omI, omR, uvx, uvy, umaxMod, kappa, width, length);
            const FloatP stap = vecStaple(w, omI, omR, uvx, uvy, umaxMod, psi,
                                          kappa, width, length);
            const FloatP base = select(neq(psi, FloatP(0.f)), stap, fil);
            const FloatP areaWarp =
                FloatP((w.warpArea + w.weftArea) / w.warpArea);
            const FloatP areaWeft =
                FloatP((w.warpArea + w.weftArea) / w.weftArea);
            return base * select(isWarp, areaWarp, areaWeft);
        }

        // Legacy evalSpecular flips both directions to the +z hemisphere.
        FloatP vecEvalSpecular(const ClothMaterial::WeaveData &w,
                               const Vector3fP &woL, const Vector3fP &wiL,
                               const FloatP &uvx, const FloatP &uvy,
                               const FloatP &umaxMod, const FloatP &psi,
                               const FloatP &kappa, const FloatP &width,
                               const FloatP &length, const MaskP &isWarp)
        {
            Vector3fP omI = wiL, omR = woL;
            enoki::masked(omI, omI.z() < FloatP(0.f)) = -omI;
            enoki::masked(omR, omR.z() < FloatP(0.f)) = -omR;
            return vecEvalIntegrand(w, omI, omR, uvx, uvy, umaxMod, psi, kappa,
                                    width, length, isWarp);
        }
    } // namespace

    // =====================================================================
    // ClothMaterial
    // =====================================================================

    ClothMaterial::ClothMaterial(std::shared_ptr<ColorTexture> warpKd,
                                 std::shared_ptr<ColorTexture> warpKs,
                                 std::shared_ptr<ColorTexture> weftKd,
                                 std::shared_ptr<ColorTexture> weftKs,
                                 WeaveData weave,
                                 std::shared_ptr<FloatTexture> bumpMap,
                                 float energyCap)
        : m_warpKd(std::move(warpKd)), m_warpKs(std::move(warpKs)),
          m_weftKd(std::move(weftKd)), m_weftKs(std::move(weftKs)),
          m_weave(std::move(weave)), m_bumpMap(std::move(bumpMap)),
          m_energyCap(energyCap)
    {
        // Flatten the yarn table for gather-based per-lane lookup.
        const size_t ny = m_weave.yarns.size();
        m_yPsi.resize(ny);
        m_yUmax.resize(ny);
        m_yKappa.resize(ny);
        m_yWidth.resize(ny);
        m_yLength.resize(ny);
        m_yCenterU.resize(ny);
        m_yCenterV.resize(ny);
        m_yWarp.resize(ny);
        for (size_t i = 0; i < ny; ++i)
        {
            const Yarn &y = m_weave.yarns[i];
            m_yPsi[i] = y.psi;
            m_yUmax[i] = y.umax;
            m_yKappa[i] = y.kappa;
            m_yWidth[i] = y.width;
            m_yLength[i] = y.length;
            m_yCenterU[i] = y.centerU;
            m_yCenterV[i] = y.centerV;
            m_yWarp[i] = y.warp ? 1.f : 0.f;
        }

        m_specularNormalization = estimateSpecularNormalization(m_weave);
    }

    namespace
    {
        // Resolved yarn record gathered from the pattern tables.
        struct YarnLane
        {
            FloatP uvx, uvy, umaxMod, scale;
            FloatP psi, kappa, width, length;
            MaskP isWarp;
        };

        // Vectorised WeavePattern::GetYarn.
        YarnLane lookupYarn(const ClothMaterial::WeaveData &w,
                            const std::vector<float> &yPsi,
                            const std::vector<float> &yUmax,
                            const std::vector<float> &yKappa,
                            const std::vector<float> &yWidth,
                            const std::vector<float> &yLength,
                            const std::vector<float> &yCenterU,
                            const std::vector<float> &yCenterV,
                            const std::vector<float> &yWarp,
                            const FloatP &uIn, const FloatP &vIn)
        {
            const FloatP u = uIn * FloatP(w.repeatU);
            const FloatP bu = floor(u);
            const FloatP ou = u - bu;
            const FloatP v = vIn * FloatP(w.repeatV);
            const FloatP bv = floor(v);
            const FloatP ov = v - bv;

            // Clamp both to [0, size-1].
            const Int32P lx =
                max(Int32P(0),
                    min(Int32P(w.tileWidth - 1),
                        enoki::floor2int<Int32P>(ou * FloatP(w.tileWidth))));
            const Int32P ly =
                max(Int32P(0),
                    min(Int32P(w.tileHeight - 1),
                        Int32P(w.tileHeight - 1) -
                            enoki::floor2int<Int32P>(
                                ov * FloatP(w.tileHeight))));
            const Int32P yarnID =
                max(Int32P(0),
                    min(Int32P(int(yPsi.size()) - 1),
                        gather<Int32P>(
                            w.pattern.data(),
                            lx + Int32P(w.tileWidth) * ly) -
                            Int32P(1)));

            YarnLane Y;
            const FloatP centerU = gather<FloatP>(yCenterU.data(), yarnID);
            const FloatP centerV = gather<FloatP>(yCenterV.data(), yarnID);
            Y.psi = gather<FloatP>(yPsi.data(), yarnID);
            const FloatP umax = gather<FloatP>(yUmax.data(), yarnID);
            Y.kappa = gather<FloatP>(yKappa.data(), yarnID);
            Y.width = gather<FloatP>(yWidth.data(), yarnID);
            Y.length = gather<FloatP>(yLength.data(), yarnID);
            Y.isWarp = gather<FloatP>(yWarp.data(), yarnID) > FloatP(0.5f);

            const FloatP cx = (bu + centerU) * FloatP(w.tileWidth);
            const FloatP cy = (bv + centerV) * FloatP(w.tileHeight);
            const FloatP xyx = (ou - centerU) * FloatP(w.tileWidth);
            const FloatP xyy = (ov - centerV) * FloatP(w.tileHeight);

            // GetUV umaxMod with optional correlated noise, then uv.
            Y.umaxMod = umax;
            if (w.period > 0.f)
            {
                const UInt32P s0 = floatToU32(cx);
                const UInt32P s1 = floatToU32(FloatP(2.f) * cy);
                const FloatP random1 = vecPerlin1(
                    (cx * (FloatP(w.tileHeight * w.repeatV) +
                           vecTeaFloat(s0, s1, int(TEA_ROUNDS))) +
                     cy) /
                    FloatP(w.period));
                const UInt32P s1b = floatToU32(FloatP(2.f) * cy + FloatP(1.f));
                const FloatP random2 = vecPerlin1(
                    (cy * (FloatP(w.tileWidth * w.repeatU) +
                           vecTeaFloat(s0, s1b, int(TEA_ROUNDS))) +
                     cx) /
                    FloatP(w.period));
                Y.umaxMod += select(Y.isWarp,
                                    random1 * FloatP(w.dWarpUmaxOverDWarp) +
                                        random2 * FloatP(w.dWarpUmaxOverDWeft),
                                    random1 * FloatP(w.dWeftUmaxOverDWarp) +
                                        random2 * FloatP(w.dWeftUmaxOverDWeft));
            }
            Y.uvx = select(Y.isWarp, xyy * FloatP(2.f) * Y.umaxMod / Y.length,
                           xyx * FloatP(2.f) * Y.umaxMod / Y.length);
            Y.uvy = select(Y.isWarp, xyx * FloatP(M_PI) / Y.width,
                           -xyy * FloatP(M_PI) / Y.width);

            // fineness scale.
            Y.scale = FloatP(1.f);
            if (w.fineness > 0.f)
            {
                const UInt32P i1 = floatToU32((cx + xyx) * FloatP(w.fineness));
                const UInt32P i2 = floatToU32((cy + xyy) * FloatP(w.fineness));
                const FloatP xi = vecTeaFloat(i1, i2, int(TEA_ROUNDS));
                Y.scale *= min(-log(max(xi, EPS_DENOM)), FloatP(10.f));
            }
            return Y;
        }
    } // namespace

    void ClothMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                const Vector3fP &wo,
                                const DifferentialGeometryP &dg,
                                const FloatP &u0, const FloatP &u1,
                                const FloatP &u2, BSDFSampleP *sample,
                                TransportMode mode, uint32_t typeMask,
                                MaskP active) const
    {
        if (none(active))
            return;

        const bool diffuseIn =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        const bool glossyIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        // A mask matching neither lobe must still write pdf == 0.
        const int n = int(diffuseIn) + int(glossyIn);

        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);

        // Both lobes cosine sample the hemisphere about the unflipped shading
        // normal and flip on wo's side (legacy Lambertian/Irawan SampleF).
        const Vector3fP wi = cosineSampleHemisphere(dg.n, wo, u0, u1);
        const Vector3fP wiL = fr.toLocal(wi);
        const MaskP sameHemi = sameHemisphere(wo, wi, dg.n);

        // Weave lookup at the hit UV.
        const YarnLane Y =
            lookupYarn(m_weave, m_yPsi, m_yUmax, m_yKappa, m_yWidth, m_yLength,
                       m_yCenterU, m_yCenterV, m_yWarp, dg.uv_u, dg.uv_v);

        // Yarn colour, warp and weft texture, clamped to [0,1].
        const SWCSpectrumP kdW = m_warpKd->Evaluate(dg, sw, active);
        const SWCSpectrumP kdE = m_weftKd->Evaluate(dg, sw, active);
        const SWCSpectrumP ksW = m_warpKs->Evaluate(dg, sw, active);
        const SWCSpectrumP ksE = m_weftKs->Evaluate(dg, sw, active);
        const SWCSpectrumP R =
            min(max(select(Y.isWarp, kdW, kdE), FloatP(0.f)), FloatP(1.f));
        const SWCSpectrumP Ks =
            min(max(select(Y.isWarp, ksW, ksE), FloatP(0.f)), FloatP(1.f));
        const FloatP specNorm =
            FloatP(m_specularNormalization) * Y.scale;

        // Shared lobe pdf (BxDF::Pdf) |wi.z|/pi on the same hemisphere.
        const FloatP pdfLobe =
            select(sameHemi, abs(wiL.z()) * INVPI, FloatP(0.f));

        // Selection u2 *= totalWeight then scan add order [Lambert, Irawan].
        // max(n, 1) keeps the product well defined when n == 0.
        const FloatP a = u2 * FloatP(std::max(n, 1));
        const MaskP pickL = (a < FloatP(1.f)) && diffuseIn;
        const MaskP pickI = (!pickL) && glossyIn;

        // The Irawan integrand is symmetric in its two directions.
        const FloatP scale = vecEvalSpecular(m_weave, woL, wiL, Y.uvx, Y.uvy,
                                             Y.umaxMod, Y.psi, Y.kappa,
                                             Y.width, Y.length, Y.isWarp);

        // Picked lobe's folded value (lobe SampleF, before *pdf).
        const bool rad = mode == TransportMode::Radiance;
        const FloatP fLamb =
            rad ? R : R * abs(woL.z() / max(abs(wiL.z()), EPS_DENOM));
        const SWCSpectrumP fIrawan = Ks * (scale * specNorm);
        const SWCSpectrumP fLobe = select(pickL, fLamb, fIrawan);

        // Other lobe F at (slotA = legacy wo, slotB = legacy wi).
        const Vector3fP slotA = rad ? wiL : woL;
        const SWCSpectrumP F_lamb_other = R * (INVPI * abs(slotA.z()));
        const SWCSpectrumP F_irawan_other =
            Ks * (scale * specNorm * abs(slotA.z()) * INVPI);

        SWCSpectrumP f;
        FloatP pdf;
        if (n == 2)
        {
            // MultiBSDF mixture-correction branch (matchingComps > 1).
            const SWCSpectrumP sumOther =
                select(pickL, F_irawan_other, F_lamb_other);
            f = (fLobe * pdfLobe + sumOther) / max(pdfLobe, EPS_DENOM);
            pdf = pdfLobe;
        }
        else
        {
            f = fLobe;
            pdf = pdfLobe;
        }

        const FloatP st = sideTest(wo, wi, dg);
        const MaskP ok = active && (n > 0) && sameHemi && (st > FloatP(0.f)) &&
                         (pdf > FloatP(0.f));
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            select(pickL, UInt32P(uint32_t(BSDFType::DiffuseReflection)),
                   UInt32P(uint32_t(BSDFType::GlossyReflection)));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP ClothMaterial::Pdf(const SpectrumWavelengthsP &, const Vector3fP &wi,
                              const Vector3fP &wo,
                              const DifferentialGeometryP &dg,
                              uint32_t typeMask, TransportMode,
                              MaskP active) const
    {
        // Both lobes share BxDF::Pdf; the weight normalised mixture equals it.
        const bool any = (typeMask & (uint32_t(BSDFType::DiffuseReflection) |
                                      uint32_t(BSDFType::GlossyReflection))) != 0u;
        if (!any)
            return FloatP(0.f);
        const Frame fr = makeFrame(dg);
        const Vector3fP wiL = fr.toLocal(wi);
        const MaskP sameHemi = sameHemisphere(wo, wi, dg.n);
        return select(active && sameHemi, abs(wiL.z()) * INVPI, FloatP(0.f));
    }

    void ClothMaterial::Eval(const SpectrumWavelengthsP &sw,
                             const Vector3fP &wi, const Vector3fP &wo,
                             const DifferentialGeometryP &dg,
                             TransportMode mode, BSDFEvalP *out,
                             uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        const bool diffuseIn =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        const bool glossyIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const int n = int(diffuseIn) + int(glossyIn);

        // Legacy NEE MultiBSDF::F(sw, woW = light, wiW = eye, reverse=true).
        const Frame fr = makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi), eyeL = fr.toLocal(wo);

        const YarnLane Y =
            lookupYarn(m_weave, m_yPsi, m_yUmax, m_yKappa, m_yWidth, m_yLength,
                       m_yCenterU, m_yCenterV, m_yWarp, dg.uv_u, dg.uv_v);
        const SWCSpectrumP kdW = m_warpKd->Evaluate(dg, sw, active);
        const SWCSpectrumP kdE = m_weftKd->Evaluate(dg, sw, active);
        const SWCSpectrumP ksW = m_warpKs->Evaluate(dg, sw, active);
        const SWCSpectrumP ksE = m_weftKs->Evaluate(dg, sw, active);
        const SWCSpectrumP R =
            min(max(select(Y.isWarp, kdW, kdE), FloatP(0.f)), FloatP(1.f));
        const SWCSpectrumP Ks =
            min(max(select(Y.isWarp, ksW, ksE), FloatP(0.f)), FloatP(1.f));
        const FloatP specNorm =
            FloatP(m_specularNormalization) * Y.scale;

        SWCSpectrumP f(0.f);
        if (diffuseIn)
            f = f + R * (INVPI * abs(lightL.z()));
        if (glossyIn)
        {
            const FloatP scale = vecEvalSpecular(m_weave, lightL, eyeL, Y.uvx,
                                                 Y.uvy, Y.umaxMod, Y.psi,
                                                 Y.kappa, Y.width, Y.length,
                                                 Y.isWarp);
            f = f + Ks * (scale * specNorm * abs(lightL.z()) * INVPI);
        }

        const FloatP st = sideTest(wi, wo, dg);
        f = select(active && (st > FloatP(0.f)), f * modeJacobian(mode, st),
                   SWCSpectrumP(0.f));
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);

        const MaskP sameHemi = sameHemisphere(wo, wi, dg.n);
        const FloatP pdfFwd =
            (n > 0) ? select(sameHemi, abs(dot(wi, dg.n)) * INVPI, FloatP(0.f))
                    : FloatP(0.f);
        const FloatP pdfRev =
            (n > 0) ? select(sameHemi, abs(dot(wo, dg.n)) * INVPI, FloatP(0.f))
                    : FloatP(0.f);

        enoki::masked(out->f, active) = f;
        enoki::masked(out->pdf, active) = pdfFwd;
        enoki::masked(out->pdfRev, active) = pdfRev;
    }

    namespace
    {
        // -----------------------------------------------------------------
        // Weave presets
        // -----------------------------------------------------------------
        using Yarn = ClothMaterial::Yarn;
        using WeaveData = ClothMaterial::WeaveData;

        WeaveData makeWeave(const char *name, int tileW, int tileH, float alpha,
                            float beta, float ss, float hWidth, float warpArea,
                            float weftArea, float fineness, float repeatU,
                            float repeatV, float dWUDW, float dWUDwE,
                            float dWeUDW, float dWeUDwE, float period,
                            const std::vector<int> &pattern,
                            std::vector<Yarn> yarns)
        {
            WeaveData w;
            (void)name;
            w.alpha = alpha;
            w.beta = beta;
            w.ss = ss;
            w.hWidth = hWidth;
            w.warpArea = warpArea;
            w.weftArea = weftArea;
            w.tileWidth = tileW;
            w.tileHeight = tileH;
            w.dWarpUmaxOverDWarp = toRadians(dWUDW);
            w.dWarpUmaxOverDWeft = toRadians(dWUDwE);
            w.dWeftUmaxOverDWarp = toRadians(dWeUDW);
            w.dWeftUmaxOverDWeft = toRadians(dWeUDwE);
            w.fineness = fineness;
            w.period = period;
            w.repeatU = repeatU;
            w.repeatV = repeatV;
            w.pattern = pattern;
            w.yarns = std::move(yarns);
            return w;
        }

        inline Yarn warp(float psi, float umax, float kappa, float width,
                         float length, float cu, float cv)
        {
            return {toRadians(psi), toRadians(umax), kappa, width, length, cu,
                    cv, true};
        }
        inline Yarn weft(float psi, float umax, float kappa, float width,
                         float length, float cu, float cv)
        {
            return {toRadians(psi), toRadians(umax), kappa, width, length, cu,
                    cv, false};
        }

        WeaveData denim(float ru, float rv)
        {
            return makeWeave("Cotton denmim", 3, 6, 0.01f, 4.0f, 0.0f, 0.5f,
                             5.0f, 1.0f, 3.0f, ru, rv, 0.f, 0.f, 0.f, 0.f, 0.f,
                             {1, 3, 8, 1, 3, 5, 1, 7, 5, 1, 4, 5, 6, 4, 5, 2, 4, 5},
                             {warp(-30, 12, 0, 1, 5, 0.1667f, 0.75f),
                              warp(-30, 12, 0, 1, 5, 0.1667f, -0.25f),
                              warp(-30, 12, 0, 1, 5, 0.5f, 1.0833f),
                              warp(-30, 12, 0, 1, 5, 0.5f, 0.0833f),
                              warp(-30, 12, 0, 1, 5, 0.8333f, 0.4167f),
                              weft(-30, 38, 0, 1, 1, 0.1667f, 0.25f),
                              weft(-30, 38, 0, 1, 1, 0.5f, 0.5833f),
                              weft(-30, 38, 0, 1, 1, 0.8333f, 0.9167f)});
        }

        WeaveData silkCharmeuse(float ru, float rv)
        {
            return makeWeave("Silk charmeuse", 5, 10, 0.02f, 7.3f, 0.5f, 0.5f,
                             9.0f, 1.0f, 3.0f, ru, rv, 0.f, 0.f, 0.f, 0.f, 0.f,
                             {10, 2, 4, 6, 8, 1, 2, 4, 6, 8, 1, 2, 4, 13, 8,
                              1, 2, 4, 7, 8, 1, 11, 4, 7, 8, 1, 3, 4, 7, 8,
                              1, 3, 4, 7, 14, 1, 3, 4, 7, 9, 1, 3, 12, 7, 9,
                              1, 3, 5, 7, 9},
                             {warp(0, 40, 2, 1, 9, 0.1f, 0.45f),
                              warp(0, 40, 2, 1, 9, 0.3f, 1.05f),
                              warp(0, 40, 2, 1, 9, 0.3f, 0.05f),
                              warp(0, 40, 2, 1, 9, 0.5f, 0.65f),
                              warp(0, 40, 2, 1, 9, 0.5f, -0.35f),
                              warp(0, 40, 2, 1, 9, 0.7f, 1.25f),
                              warp(0, 40, 2, 1, 9, 0.7f, 0.25f),
                              warp(0, 40, 2, 1, 9, 0.9f, 0.85f),
                              warp(0, 40, 2, 1, 9, 0.9f, -0.15f),
                              weft(0, 60, 0, 1, 1, 0.1f, 0.95f),
                              weft(0, 60, 0, 1, 1, 0.3f, 0.55f),
                              weft(0, 60, 0, 1, 1, 0.5f, 0.15f),
                              weft(0, 60, 0, 1, 1, 0.7f, 0.75f),
                              weft(0, 60, 0, 1, 1, 0.9f, 0.35f)});
        }

        WeaveData cottonTwill(float ru, float rv)
        {
            return makeWeave("Cotton twill", 4, 8, 0.01f, 4.0f, 0.0f, 0.5f,
                             6.0f, 2.0f, 4.0f, ru, rv, 0.f, 0.f, 0.f, 0.f, 0.f,
                             {7, 2, 4, 6, 7, 2, 4, 6, 1, 8, 4, 6, 1, 8, 4, 6,
                              1, 3, 9, 6, 1, 3, 9, 6, 1, 3, 5, 10, 1, 3, 5, 10},
                             {warp(-30, 24, 0, 1, 6, 0.125f, 0.375f),
                              warp(-30, 24, 0, 1, 6, 0.375f, 1.125f),
                              warp(-30, 24, 0, 1, 6, 0.375f, 0.125f),
                              warp(-30, 24, 0, 1, 6, 0.625f, 0.875f),
                              warp(-30, 24, 0, 1, 6, 0.625f, -0.125f),
                              warp(-30, 24, 0, 1, 6, 0.875f, 0.625f),
                              weft(-30, 36, 0, 2, 1, 0.125f, 0.875f),
                              weft(-30, 36, 0, 2, 1, 0.375f, 0.625f),
                              weft(-30, 36, 0, 2, 1, 0.625f, 0.375f),
                              weft(-30, 36, 0, 2, 1, 0.875f, 0.125f)});
        }

        WeaveData woolGabardine(float ru, float rv)
        {
            return makeWeave("Wool gabardine", 6, 9, 0.01f, 4.0f, 0.0f, 0.5f,
                             12.0f, 6.0f, 0.0f, ru, rv, 0.f, 0.f, 0.f, 0.f, 0.f,
                             {1, 1, 2, 2, 7, 7, 1, 1, 2, 2, 7, 7, 1, 1, 2, 2,
                              7, 7, 1, 1, 6, 6, 4, 4, 1, 1, 6, 6, 4, 4, 1, 1,
                              6, 6, 4, 4, 5, 5, 3, 3, 4, 4, 5, 5, 3, 3, 4, 4,
                              5, 5, 3, 3, 4, 4},
                             {warp(30, 30, 0, 2, 6, 0.167f, 0.667f),
                              warp(30, 30, 0, 2, 6, 0.5f, 1.0f),
                              warp(30, 30, 0, 2, 6, 0.5f, 0.0f),
                              warp(30, 30, 0, 2, 6, 0.833f, 0.333f),
                              weft(30, 30, 0, 3, 2, 0.167f, 0.167f),
                              weft(30, 30, 0, 3, 2, 0.5f, 0.5f),
                              weft(30, 30, 0, 3, 2, 0.833f, 0.833f)});
        }

        WeaveData polyesterLining(float ru, float rv)
        {
            return makeWeave("Polyester lining cloth", 2, 2, 0.015f, 4.0f, 0.5f,
                             0.5f, 1.0f, 1.0f, 0.0f, ru, rv, 8.f, 8.f, 6.f, 6.f,
                             50.f,
                             {3, 2, 1, 4},
                             {warp(0, 22, -0.7f, 1, 1, 0.25f, 0.25f),
                              warp(0, 22, -0.7f, 1, 1, 0.75f, 0.75f),
                              weft(0, 16, -0.7f, 1, 1, 0.25f, 0.75f),
                              weft(0, 16, -0.7f, 1, 1, 0.75f, 0.25f)});
        }

        WeaveData silkShantung(float ru, float rv)
        {
            return makeWeave("Silk Shantung", 6, 8, 0.02f, 1.5f, 0.5f, 0.5f,
                             8.0f, 16.0f, 0.0f, ru, rv, 20.f, 20.f, 10.f, 10.f,
                             500.f,
                             {3, 3, 3, 3, 2, 2, 3, 3, 3, 3, 2, 2, 3, 3, 3, 3,
                              2, 2, 3, 3, 3, 3, 2, 2, 4, 1, 1, 5, 5, 5, 4, 1,
                              1, 5, 5, 5, 4, 1, 1, 5, 5, 5, 4, 1, 1, 5, 5, 5},
                             {warp(0, 50, -0.5f, 2, 4, 0.3333f, 0.25f),
                              warp(0, 50, -0.5f, 2, 4, 0.8333f, 0.75f),
                              weft(0, 23, -0.3f, 4, 4, 0.3333f, 0.75f),
                              weft(0, 23, -0.3f, 4, 4, -0.1667f, 0.25f),
                              weft(0, 23, -0.3f, 4, 4, 0.8333f, 0.25f)});
        }
    } // namespace

    std::shared_ptr<Material>
    ClothMaterial::CreateMaterial(const PluginContext &ctx)
    {
        const ParamSet &params = ctx.Params();
        const std::string presetname =
            params.FindOneString("presetname", "denim");

        auto warpKd = getColorTex(ctx, "warp_Kd", RGBColor(0.f));
        auto warpKs = getColorTex(ctx, "warp_Ks", RGBColor(0.f));
        auto weftKd = getColorTex(ctx, "weft_Kd", RGBColor(0.f));
        auto weftKs = getColorTex(ctx, "weft_Ks", RGBColor(0.f));
        const float repeatU = params.FindOneFloat("repeat_u", 100.f);
        const float repeatV = params.FindOneFloat("repeat_v", 100.f);

        WeaveData weave;
        if (presetname == "silk_charmeuse")
            weave = silkCharmeuse(repeatU, repeatV);
        else if (presetname == "cotton_twill")
            weave = cottonTwill(repeatU, repeatV);
        else if (presetname == "wool_gabardine")
            weave = woolGabardine(repeatU, repeatV);
        else if (presetname == "polyester_lining_cloth")
            weave = polyesterLining(repeatU, repeatV);
        else if (presetname == "silk_shantung")
            weave = silkShantung(repeatU, repeatV);
        else
            weave = denim(repeatU, repeatV);

        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = params.FindOneFloat("energycap", 0.f);
        return std::make_shared<ClothMaterial>(std::move(warpKd),
                                               std::move(warpKs),
                                               std::move(weftKd),
                                               std::move(weftKs),
                                               std::move(weave),
                                               std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(ClothMaterial, "cloth");

} // namespace lux2
