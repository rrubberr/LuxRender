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

// Policies for how one (hitpoint, photon vertex) pair turns into a
// spectral contribution.

#ifndef LUX2_INTEGRATORS_SPPM_GATHER_POLICY_H
#define LUX2_INTEGRATORS_SPPM_GATHER_POLICY_H

#include "integrators/consumers/sppm_consumer.h"
#include "integrators/sppm/sppm_gather.h"

namespace lux2
{
    namespace sppm
    {
        // Shared state of pass wavelength, CIE weights, tables.
        struct PolicyBase
        {
            SpectrumWavelengthsP sw;
            FloatP cieX, cieY, cieZ;
            const BsdfPtrTable *bsdfTable = nullptr;
            const MediumPtrTable *mediumTable = nullptr;
            bool storeGlossy = false;
        };

        // Surface hitpoints (record = Hp, wf::HP_WORDS).
        struct SurfacePolicy : PolicyBase
        {
            static constexpr uint32_t kWords = wf::HP_WORDS;

            void Eval(const SimdVec hf[], const SimdVec pf[], const MaskP &ok,
                      MaskP &good, FloatP &s) const
            {
                using namespace wf;
                // Photon vertex p wi phi pad.
                const Vector3fP wiPhoton = recx::V3(pf, PhVtxTag::wi::Word);
                const SWCSpectrumP phiP = recx::F(pf, PhVtxTag::phi::Word);

                VertexP hv;
                hv.valid = ok;
                hv.isMedium = MaskP(false);
                hv.p = recx::V3(hf, HpTag::p::Word);
                const Vector3fP n = recx::V3(hf, HpTag::n::Word);
                const Vector3fP ng = recx::V3(hf, HpTag::ng::Word);
                hv.wo = recx::V3(hf, HpTag::wo::Word);
                hv.dg.p = hv.p;
                hv.dg.n = Normal3fP(n.x(), n.y(), n.z());
                hv.dg.ng = Normal3fP(ng.x(), ng.y(), ng.z());
                const UInt32P mw = recx::U(hf, HpTag::matID::Word);
                hv.dg.entering = neq(mw & UInt32P(0x10000u), UInt32P(0u));
                const Point2fP uv = recx::V2(hf, HpTag::uv::Word);
                hv.dg.uv_u = uv.x();
                hv.dg.uv_v = uv.y();
                hv.dg.dp_du = recx::V3(hf, HpTag::dp_du::Word);
                hv.dg.dp_dv = recx::V3(hf, HpTag::dp_dv::Word);
                hv.dg.dp_ds = recx::V3(hf, HpTag::dp_ds::Word);
                hv.dg.dp_dt = recx::V3(hf, HpTag::dp_dt::Word);
                hv.dg.xformSlot = recx::U(hf, HpTag::xformSlot::Word);
                hv.k = FloatP(0.f);
                hv.bsdf = bsdfTable->Gather(mw & UInt32P(0xFFFFu), ok);
                hv.med = MediumPtr(nullptr);

                const FloatP betaH = recx::F(hf, HpTag::beta::Word);

                BSDFEvalP ev2;
                FloatP cosT;
                // Eval.f includes |cos(theta_i)| for the photon direction.
                const uint32_t gatherMask =
                    storeGlossy ? uint32_t(BSDFType::All)
                                : uint32_t(BSDFType::DiffuseReflection);
                EvalVertex(hv, sw, wiPhoton, &ev2, &cosT, ok,
                           TransportMode::Radiance, gatherMask);
                good = ok && (cosT > FloatP(1e-6f));
                s = select(good, phiP * (ev2.f / cosT) * betaH, FloatP(0.f));
            }
        };

        // Volume hitpoints (record = Hv, wf::HV_WORDS).
        struct VolumePolicy : PolicyBase
        {
            static constexpr uint32_t kWords = wf::HV_WORDS;

            void Eval(const SimdVec hf[], const SimdVec pf[], const MaskP &ok,
                      MaskP &good, FloatP &s) const
            {
                using namespace wf;
                const Vector3fP wiPhoton = recx::V3(pf, PhVtxTag::wi::Word);
                const SWCSpectrumP phiP = recx::F(pf, PhVtxTag::phi::Word);

                VertexP hv;
                hv.valid = ok;
                hv.isMedium = ok;
                hv.p = recx::V3(hf, HvTag::p::Word);
                hv.wo = recx::V3(hf, HvTag::wo::Word);
                hv.k = FloatP(0.f);
                hv.bsdf = BSDFPtr(nullptr);
                hv.med = mediumTable->Gather(recx::U(hf, HvTag::med::Word), ok);
                const FloatP betaOverSigmaS =
                    recx::F(hf, HvTag::betaOverSigmaS::Word);

                BSDFEvalP e2;
                FloatP cosT;
                EvalVertex(hv, sw, wiPhoton, &e2, &cosT, ok,
                           TransportMode::Radiance);
                // For medium lanes EvalVertex returns f == phase AND
                // cosT == phase. Use f directly.
                good = ok && (e2.f > SWCSpectrumP(0.f));
                s = select(good, phiP * e2.f * betaOverSigmaS, FloatP(0.f));
            }
        };
    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_GATHER_POLICY_H
