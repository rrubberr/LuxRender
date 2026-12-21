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

#ifndef LUX2_BSDF_H
#define LUX2_BSDF_H

#include "core/math/vecp.h"
#include "core/math/geometry.h"
#include "core/color/spectrum.h"
#include "core/color/color.h"
#include "core/bsdf_type.h"

#include <cstdint>

namespace lux2
{

    // ---------------------------------------------------------------------------
    // TransportMode
    // ---------------------------------------------------------------------------

    // Direction convention at a BSDF interaction.
    // 1. Radiance == reverse=true (wo toward the eye, eye path and NEE).
    // 2. Importance == reverse=false (wo toward the light, light path).
    enum class TransportMode
    {
        Radiance,
        Importance
    };

    // ---------------------------------------------------------------------------
    // BSDFSampleP sample record
    // ---------------------------------------------------------------------------

    // Result of sampling a BSDF lobe for one packet of lanes.
    template <typename Value>
    struct BSDFSample
    {
        using FloatP       = Value;
        using UInt32P      = enoki::uint32_array_t<Value>;
        using MaskP        = enoki::mask_t<Value>;
        using Vector3fP    = Vector<Value, 3>;
        using SWCSpectrumP = Value;

        Vector3fP wi;   // Sampled direction for the next ray.
        SWCSpectrumP f; // Folded multiplier.

        FloatP pdf;          // Mixture selection density.
        FloatP eta;          // IOR ratio.
        UInt32P sampledType; // BSDFType of the lobe chosen.
        MaskP specular;      // True where sampledType is delta/specular.

        ENOKI_STRUCT(BSDFSample, wi, f, pdf, eta, sampledType, specular)
    };

    using BSDFSampleP = BSDFSample<FloatP>;

    // ---------------------------------------------------------------------------
    // BSDFEvalP evaluation record
    // ---------------------------------------------------------------------------

    // Result of evaluating a BSDF at (wi, wo).
    template <typename Value>
    struct BSDFEval
    {
        using FloatP       = Value;
        using SWCSpectrumP = Value;

        SWCSpectrumP f; // f(wi,wo) * |cos(0ᵢ)|; NEE divides by light pdf
        FloatP pdf;     // pdf(wi | wo) the eye-walk forward
        FloatP pdfRev;  // pdf(wo | wi) the reverse pdf

        ENOKI_STRUCT(BSDFEval, f, pdf, pdfRev)
    };

    using BSDFEvalP = BSDFEval<FloatP>;

    // ---------------------------------------------------------------------------
    // DifferentialGeometryP shading record
    // ---------------------------------------------------------------------------

    // The integrator fills this from the tracer's HitP.
    template <typename Value>
    struct DifferentialGeometry
    {
        using FloatP    = Value;
        using MaskP     = enoki::mask_t<Value>;
        using UInt32P   = enoki::uint32_array_t<Value>;
        using Point3fP  = Point<Value, 3>;
        using Normal3fP = Normal<Value, 3>;
        using Vector3fP = Vector<Value, 3>;

        // GeomXformTable slot for local texture coordinates.
        UInt32P xformSlot = UInt32P(0);

        Point3fP p;      // worldspace hit position
        Normal3fP n;     // shading normal (cosine terms only)
        Normal3fP ng;    // geometric normal (ray offset / side tests)
        MaskP entering;  // true where the ray crosses into the surface
        FloatP uv_u;     // texture u coordinate
        FloatP uv_v;     // texture v coordinate
        Vector3fP dp_du; // d(position)/d(u) for texture mip selection
        Vector3fP dp_dv; // d(position)/d(v)
        Vector3fP dp_ds; // shading tangent for anisotropy
        Vector3fP dp_dt; // shading bitangent (unit, orthogonal to dp_ds and n)

        // Texture filter footprint width for mip selection.
        FloatP footprint = FloatP(0.f);

        ENOKI_STRUCT(DifferentialGeometry, xformSlot, p, n, ng, entering, uv_u,
                     uv_v, dp_du, dp_dv, dp_ds, dp_dt, footprint)
    };

    using DifferentialGeometryP = DifferentialGeometry<FloatP>;

    // ---------------------------------------------------------------------------
    // BSDF abstract interface
    // ---------------------------------------------------------------------------

    // A Material returns one of these from GetBSDF();
    // the integrator calls SampleF/Pdf.
    class BSDF
    {
    public:
        virtual ~BSDF() = default;

        // Union of lobe types this BSDF can produce.
        virtual uint32_t flags() const = 0;

        // Sample an outgoing direction wi given wo (wo = -incidentDir).
        // typeMask restricts the candidate lobes (BSDFType bitmask).
        virtual void SampleF(const SpectrumWavelengthsP &sw,
                             const Vector3fP &wo,
                             const DifferentialGeometryP &dg,
                             const FloatP &u0, const FloatP &u1, const FloatP &u2,
                             BSDFSampleP *sample,
                             TransportMode mode, uint32_t typeMask,
                             MaskP active) const = 0;

        // Solid angle of wi<->wo for lobes selected by typeMask.
        virtual FloatP Pdf(const SpectrumWavelengthsP &sw,
                           const Vector3fP &wi, const Vector3fP &wo,
                           const DifferentialGeometryP &dg,
                           uint32_t typeMask,
                           TransportMode mode,
                           MaskP active) const = 0;

        // Evaluate f(wi,wo)*|cos(0ᵢ)| and both directional pdfs writing into
        // *out masked by active. typeMask restricts the lobes included in the
        // evaluation.
        
        // ENOKI_CALL_SUPPORT_METHOD treats the final argument as the lane activity mask!
        virtual void Eval(const SpectrumWavelengthsP &sw,
                          const Vector3fP &wi, const Vector3fP &wo,
                          const DifferentialGeometryP &dg,
                          TransportMode mode, BSDFEvalP *out,
                          uint32_t typeMask, MaskP active) const = 0;

        // Perturb dg->n in place from a bump/normal map.
        virtual void ApplyBump(DifferentialGeometryP *dg, MaskP active) const
        {
            (void)dg;
            (void)active;
        }

        // True only for materials that resolve to one child per hit.
        virtual bool MayResolve() const { return false; }

        // Hit choice of a child material id.
        virtual UInt32P PickChildID(const DifferentialGeometryP &dg,
                                    const SpectrumWavelengthsP &sw,
                                    const FloatP &u, MaskP active) const
        {
            (void)dg;
            (void)sw;
            (void)u;
            (void)active;
            return UInt32P(LUX2_INVALID_MATID);
        }

        // Called once after the BsdfPtrTable is populated.
        virtual void BindChildren(const class MaterialIdMap &ids)
        {
            (void)ids;
        }

        ENOKI_CALL_SUPPORT_FRIEND()
    };

    // Used with enoki::call for material dispatch.
    using BSDFPtr = PtrArray<BSDF>;

} // namespace lux2

// ---------------------------------------------------------------------------
// Enoki struct support.
// ---------------------------------------------------------------------------
ENOKI_STRUCT_SUPPORT(lux2::BSDFSample, wi, f, pdf, eta, sampledType, specular)
ENOKI_STRUCT_SUPPORT(lux2::BSDFEval, f, pdf, pdfRev)
ENOKI_STRUCT_SUPPORT(lux2::DifferentialGeometry, xformSlot, p, n, ng, entering,
                     uv_u, uv_v, dp_du, dp_dv, dp_ds, dp_dt, footprint)

#endif // LUX2_BSDF_H
