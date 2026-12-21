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

#ifndef LUX2_COLOR_H
#define LUX2_COLOR_H

#include "core/math/vecp.h"
#include "core/color/spectrum.h"

#include <enoki/array.h>

namespace lux2
{

    // ---------------------------------------------------------------------------
    // Wavelength sampling range and SPD table
    // ---------------------------------------------------------------------------

    constexpr Float WAVELENGTH_START = 380.f;
    constexpr Float WAVELENGTH_END = 720.f;

    // Both the reflectant (E) and illuminant (D65) tables share this range.
    constexpr int SMITS_BINS = 32;
    constexpr Float SMITS_DELTA = (WAVELENGTH_END - WAVELENGTH_START) /
                                  Float(SMITS_BINS - 1);
    constexpr Float INV_SMITS_DELTA = 1.f / SMITS_DELTA;

    // CIE matching function table.
    constexpr int CIE_START = 360;
    constexpr int CIE_END = 830;
    constexpr int CIE_BINS = CIE_END - CIE_START + 1; // 471, delta == 1nm

    // ---------------------------------------------------------------------------
    // SpectrumWavelengthsP
    // ---------------------------------------------------------------------------

    // Sensor shaped wavelength importance sampling pdf.
    FloatP WavelengthPdf(const FloatP &wl);

    // Wavelength importance sampling envelope.
    namespace detail
    {
        inline constexpr Float WL_K = 0.0072f;
        inline constexpr Float WL_MU = 538.f;
        inline const Float WL_TA = std::tanh(WL_K * (WAVELENGTH_START - WL_MU));
        inline const Float WL_TB = std::tanh(WL_K * (WAVELENGTH_END - WL_MU));
    } // namespace detail

    // A set of wavelengths. Monochromatic SWA w/ one wavelength per lane.
    template <typename Value>
    struct SpectrumWavelengths
    {
        using FloatP  = Value;
        using Int32P  = enoki::int32_array_t<Value>;

        FloatP w; // nm, one per lane.
        FloatP pdf; // Sampling pdf p(w); see WavelengthPdf.

        Int32P binRGB; // Smits basis bin for w.
        FloatP offsetRGB;
        Int32P binXYZ; // CIE bin for w.
        FloatP offsetXYZ;

        ENOKI_STRUCT(SpectrumWavelengths, w, pdf, binRGB, offsetRGB, binXYZ,
                     offsetXYZ)

        // Importance sample a wavelength from a uniform [0,1) sample.
        void Sample(const FloatP &u1)
        {
            // Inverse CDF of the normalized cosh^-2 envelope over [START, END).
            const FloatP t = detail::WL_TA + u1 * (detail::WL_TB - detail::WL_TA);
            FromWavelength(detail::WL_MU + enoki::atanh(t) / detail::WL_K);
        }

        // Populate the wavelength, pdf and precomputed bins from an explicit wl.
        void FromWavelength(const FloatP &wl)
        {
            w = wl;
            // The pdf is a pure function of w.
            pdf = WavelengthPdf(wl);

            // Smits RGB basis bins.
            const FloatP xRGB = (wl - FloatP(WAVELENGTH_START)) *
                                FloatP(INV_SMITS_DELTA);
            binRGB = enoki::floor2int<Int32P>(xRGB);
            offsetRGB = xRGB - FloatP(binRGB);

            // CIE bins.
            const FloatP xCIE = wl - FloatP(CIE_START);
            binXYZ = enoki::floor2int<Int32P>(xCIE);
            offsetXYZ = xCIE - FloatP(binXYZ);
        }
    };

    using SpectrumWavelengthsP = SpectrumWavelengths<FloatP>;

    // ---------------------------------------------------------------------------
    // Regular SPD sampling
    // ---------------------------------------------------------------------------

    // Gather a regularly-sampled table at a single precomputed bin/offset.
    FloatP SampleRegular1(const float *table, const Int32P &bin,
                          const FloatP &offset);

    // ---------------------------------------------------------------------------
    // Smits RGB -> SWCSpectrum reconstruction
    // ---------------------------------------------------------------------------

    // Reconstruct a spectrum from an RGB color at the wavelength in sw.
    SWCSpectrumP RGBToSmitsSPD(const RGBColorP &rgb,
                               const SpectrumWavelengthsP &sw,
                               bool illuminant);

    // Precompute a constant color's Smits reconstruction.
    void BuildSmitsTable(const RGBColorP &rgb, bool illuminant,
                         float out[SMITS_BINS]);

    // ---------------------------------------------------------------------------
    // CIE luminance / tristimulus
    // ---------------------------------------------------------------------------

    // Photometric luminance of a spectrum.
    FloatP SWCY(const SWCSpectrumP &s, const SpectrumWavelengthsP &sw);

    // CIE XYZ tristimulus of a spectrum at the wavelengths in sw.
    XYZColorP SWCToXYZ(const SWCSpectrumP &s, const SpectrumWavelengthsP &sw);

    // CIE luminance Y of an illuminant basis Smits RGB color.
    float RGBIlluminanceY(const RGBColor &rgb);

    // ---------------------------------------------------------------------------
    // Blackbody
    // ---------------------------------------------------------------------------

    // Blackbody SPD cache grid.
    constexpr int BLACKBODY_SAMPLES = 256;

    // Fill a clamped Planck curve over [WAVELENGTH_START, WAVELENGTH_END].
    void BuildBlackbodySPD(float tempK, float out[BLACKBODY_SAMPLES]);

    // CIE XYZ of a blackbody at the given temperature (Kelvin).
    XYZColor BlackbodyToXYZ(float tempK);

} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::SpectrumWavelengths, w, pdf, binRGB, offsetRGB,
                     binXYZ, offsetXYZ)

#endif // LUX2_COLOR_H
