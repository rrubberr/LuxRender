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
 *   noise.h is based on FastNoise2;                                       *
 *                           see <https://github.com/Auburn/FastNoise2/>   *
 ***************************************************************************/

#ifndef LUX2_CORE_NOISE_H
#define LUX2_CORE_NOISE_H

#include "core/math/vecp.h"
#include "core/math/math.h"
#include "core/math/geometry.h" // Point3fP

#include <enoki/array.h>

namespace lux2
{
    namespace noise
    {
        // -----------------------------------------------------------------
        // Prime multiply hash (based on FastNoise2, Utils.inl).
        // -----------------------------------------------------------------
        namespace primes
        {
            inline constexpr std::int32_t X = (std::int32_t)0xF797C5C7;
            inline constexpr std::int32_t Y = (std::int32_t)0x6C060C89;
            inline constexpr std::int32_t Z = (std::int32_t)0x465FD04F;
        } // namespace primes

        inline constexpr std::int32_t HASH_MUL = (std::int32_t)0xB7E0A5F5;

        // Fixed seed. One seed for all textures.
        inline constexpr std::int32_t NOISE_SEED = 0x51F2A0D3;

        inline Int32P HashPrimes(Int32P x, Int32P y, Int32P z)
        {
            const Int32P seed(NOISE_SEED);
            Int32P h = seed ^ x ^ y ^ z;
            h *= Int32P(HASH_MUL);
            return (h >> 15) ^ h; // arithmetic shift
        }

        inline Int32P HashPrimes(Int32P x, Int32P y)
        {
            const Int32P seed(NOISE_SEED);
            Int32P h = seed ^ x ^ y;
            h *= Int32P(HASH_MUL);
            return (h >> 15) ^ h;
        }

        // -----------------------------------------------------------------
        // Legacy gradient select.
        // -----------------------------------------------------------------
        inline FloatP Grad(Int32P h, FloatP dx, FloatP dy, FloatP dz)
        {
            const MaskP cU = (h < Int32P(8)) | eq(h, Int32P(12)) | eq(h, Int32P(13));
            const MaskP cV = (h < Int32P(4)) | eq(h, Int32P(12)) | eq(h, Int32P(13));
            const FloatP u = select(cU, dx, dy);
            const FloatP v = select(cV, dy, dz);
            const FloatP su = select(neq(h & Int32P(1), Int32P(0)), -u, u);
            const FloatP sv = select(neq(h & Int32P(2), Int32P(0)), -v, v);
            return su + sv;
        }

        // Legacy NoiseWeight == FastNoise2 InterpQuintic: 6t^5 - 15t^4 + 10t^3.
        inline FloatP InterpQuintic(FloatP t)
        {
            const FloatP t3 = t * t * t;
            return t3 * (FloatP(6.f) * (t * t) - FloatP(15.f) * t + FloatP(10.f));
        }

        // Lerp(t, a, b) = a + t(b - a), legacy argument order.
        inline FloatP Lerp(FloatP t, FloatP a, FloatP b)
        {
            return a + t * (b - a);
        }

        // -----------------------------------------------------------------
        // Perlin noise 3D.
        // -----------------------------------------------------------------
        inline FloatP Noise(FloatP x, FloatP y, FloatP z)
        {
            const FloatP fx = enoki::floor(x), fy = enoki::floor(y), fz = enoki::floor(z);
            const Int32P ix = enoki::floor2int<Int32P>(fx);
            const Int32P iy = enoki::floor2int<Int32P>(fy);
            const Int32P iz = enoki::floor2int<Int32P>(fz);

            const Int32P x0 = ix * Int32P(primes::X), y0 = iy * Int32P(primes::Y),
                         z0 = iz * Int32P(primes::Z);
            const Int32P x1 = x0 + Int32P(primes::X), y1 = y0 + Int32P(primes::Y),
                         z1 = z0 + Int32P(primes::Z);

            const FloatP xf0 = x - fx, yf0 = y - fy, zf0 = z - fz;
            const FloatP xf1 = xf0 - FloatP(1.f), yf1 = yf0 - FloatP(1.f),
                         zf1 = zf0 - FloatP(1.f);

            const Int32P m15(15);
            const FloatP w000 = Grad(HashPrimes(x0, y0, z0) & m15, xf0, yf0, zf0);
            const FloatP w100 = Grad(HashPrimes(x1, y0, z0) & m15, xf1, yf0, zf0);
            const FloatP w010 = Grad(HashPrimes(x0, y1, z0) & m15, xf0, yf1, zf0);
            const FloatP w110 = Grad(HashPrimes(x1, y1, z0) & m15, xf1, yf1, zf0);
            const FloatP w001 = Grad(HashPrimes(x0, y0, z1) & m15, xf0, yf0, zf1);
            const FloatP w101 = Grad(HashPrimes(x1, y0, z1) & m15, xf1, yf0, zf1);
            const FloatP w011 = Grad(HashPrimes(x0, y1, z1) & m15, xf0, yf1, zf1);
            const FloatP w111 = Grad(HashPrimes(x1, y1, z1) & m15, xf1, yf1, zf1);

            const FloatP wx = InterpQuintic(xf0), wy = InterpQuintic(yf0),
                         wz = InterpQuintic(zf0);
            const FloatP x00 = Lerp(wx, w000, w100);
            const FloatP x10 = Lerp(wx, w010, w110);
            const FloatP x01 = Lerp(wx, w001, w101);
            const FloatP x11 = Lerp(wx, w011, w111);
            const FloatP y0v = Lerp(wy, x00, x10);
            const FloatP y1v = Lerp(wy, x01, x11);
            return Lerp(wz, y0v, y1v);
        }


        // -----------------------------------------------------------------
        // Perlin noise 2D.
        // -----------------------------------------------------------------
        inline FloatP Noise(FloatP x, FloatP y)
        {
            const FloatP fx = enoki::floor(x), fy = enoki::floor(y);
            const Int32P ix = enoki::floor2int<Int32P>(fx);
            const Int32P iy = enoki::floor2int<Int32P>(fy);
            const Int32P x0 = ix * Int32P(primes::X), y0 = iy * Int32P(primes::Y);
            const Int32P x1 = x0 + Int32P(primes::X), y1 = y0 + Int32P(primes::Y);
            const FloatP xf0 = x - fx, yf0 = y - fy;
            const FloatP xf1 = xf0 - FloatP(1.f), yf1 = yf0 - FloatP(1.f);
            const FloatP zf = FloatP(0.f);
            const Int32P m15(15);
            const FloatP w00 = Grad(HashPrimes(x0, y0) & m15, xf0, yf0, zf);
            const FloatP w10 = Grad(HashPrimes(x1, y0) & m15, xf1, yf0, zf);
            const FloatP w01 = Grad(HashPrimes(x0, y1) & m15, xf0, yf1, zf);
            const FloatP w11 = Grad(HashPrimes(x1, y1) & m15, xf1, yf1, zf);
            const FloatP wx = InterpQuintic(xf0), wy = InterpQuintic(yf0);
            return Lerp(wy, Lerp(wx, w00, w10), Lerp(wx, w01, w11));
        }

        // -----------------------------------------------------------------
        // Fractal sums.
        // -----------------------------------------------------------------
        inline FloatP FBm(const Point3fP &P, float omega, int maxOctaves)
        {
            const FloatP wOmega(omega);
            FloatP sum(0.f), lambda(1.f), o(1.f);
            for (int i = 0; i < maxOctaves; ++i)
            {
                sum += o * Noise(lambda * P.x(), lambda * P.y(), lambda * P.z());
                lambda *= FloatP(1.99f);
                o *= wOmega;
            }
            return sum;
        }

        inline FloatP Turbulence(const Point3fP &P, float omega, int maxOctaves)
        {
            const FloatP wOmega(omega);
            FloatP sum(0.f), lambda(1.f), o(1.f);
            for (int i = 0; i < maxOctaves; ++i)
            {
                sum += o * enoki::abs(
                             Noise(lambda * P.x(), lambda * P.y(), lambda * P.z()));
                lambda *= FloatP(1.99f);
                o *= wOmega;
            }
            // Legacy tail (maxOctaves - foctaves)*0.2f is identically 0 here
            // because zero derivatives force foctaves == maxOctaves.
            return sum;
        }

    } // namespace noise
} // namespace lux2

#endif // LUX2_CORE_NOISE_H