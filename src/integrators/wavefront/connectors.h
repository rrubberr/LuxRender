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

// Wavefront connector stages.

#ifndef LUX2_INTEGRATORS_WF_CONNECTORS_H
#define LUX2_INTEGRATORS_WF_CONNECTORS_H

#include "integrators/core/vertex.h"
#include "integrators/debug/integrator_debug.h"
#include "integrators/wavefront/lane/direct.h"
#include "integrators/wavefront/lane/keys.h"
#include "integrators/wavefront/lane/math.h"
#include "integrators/wavefront/lane/occlusion.h"
#include "integrators/wavefront/mis.h"
#include "integrators/wavefront/pool_view.h"
#include "integrators/wavefront/sample_table.h"
#include "integrators/wavefront/storage.h"
#include "integrators/wavefront/types.h"

#include "core/light.h"
#include "core/math/math.h"

#include <enoki/array.h>

namespace lux2
{
    namespace wf
    {
        // RNG dimension bases live in lane/keys.h (frozen chain).

        // Per-connection identity gathered from the sample table by slot.
        struct ConnIdent
        {
            SpectrumWavelengthsP sw;
            UInt32P seed, sampleIdx;
        };
        inline ConnIdent LoadIdent(const SampleTable &tbl, const UInt32P &sample)
        {
            const MaskP all = true;
            ConnIdent id;
            id.sw.FromWavelength(
                enoki::gather<FloatP>(tbl.w.data(), sample, all));
            id.seed = enoki::gather<UInt32P>(tbl.seed.data(), sample, all);
            id.sampleIdx = enoki::gather<UInt32P>(tbl.sidx.data(), sample, all);
            return id;
        }

        // One connection per live lane at (t,s).
        struct GenConnector
        {
            UInt32P ePath, lPath, sample;
            Int32P nE, nL, t, s;
            MaskP alive;

            const WalkCtx &c;
            SampleTable &tbl;
            const PathStore &eyePs;
            const PathStore &lightPs;
            UInt32P slot; // per-lane light list index for ConnKey RNG

            GenConnector(const WalkCtx &cc, SampleTable &t, const PathStore &ePs,
                         const PathStore &lPs)
                : c(cc), tbl(t), eyePs(ePs), lightPs(lPs)
            {
            }

            // One connection per live lane. s >= 2, t >= 2, s + t <= vMax.
            void Run()
            {
                WfStatGenStep(enoki::count(alive));
                const MaskP cap = (s + t) <= Int32P(c.vMax);
                const MaskP base = alive && (nE >= Int32P(2)) &&
                                   (nL >= Int32P(2)) && cap;
                if (any(base))
                    Connect(base);
                WfStatGenPacket(1);
            }

        private:
            void Connect(const MaskP &base)
            {
                const ConnIdent cid = LoadIdent(tbl, sample);
                const SpectrumWavelengthsP &sw = cid.sw;
                const UInt32P &seed = cid.seed, &sampleIdx = cid.sampleIdx;
                const Int32P ei = t - Int32P(1);
                const Int32P li = s - Int32P(1);

                const VertexData E =
                    LoadVertex(c, eyePs, ePath, ei, base, WF_LOAD_GEN);
                const VertexData L0 =
                    LoadVertex(c, lightPs, lPath, li, base, WF_LOAD_GEN);

                const Vector3fP dRaw = L0.p - E.p;
                const FloatP d2 = dot(dRaw, dRaw);
                const Vector3fP ewi = dRaw * enoki::sqrt(divp(FloatP(1.f), d2));
                const Vector3fP lwi = -ewi;

                // Endpoint is phase on scatter lanes, BSDF on surface lanes.
                VertexP evx;
                evx.valid = base;
                evx.isMedium = E.isMed;
                evx.p = E.p;
                evx.dg = E.dg;
                evx.wo = E.wb;
                evx.k = E.k;
                evx.bsdf = E.bsdf;
                evx.med = E.med;
                BSDFEvalP ef = ZeroEval();
                FloatP ecosiV(0.f);
                EvalVertex(evx, sw, ewi, &ef, &ecosiV, base);

                // Light endpoint is BSDF on surface lanes, phase on scatter lanes.
                BSDFEvalP lf = ZeroEval();
                L0.bsdf->Eval(sw, L0.wb, lwi, L0.dg, TransportMode::Importance, &lf,
                              uint32_t(BSDFType::All), base && !L0.isMed);
                const FloatP ph = select(
                    L0.isMed,
                    L0.med->PhasePdf(sw, L0.p, L0.wb, lwi, base && L0.isMed),
                    FloatP(0.f));
                const FloatP lfv = select(L0.isMed, ph, lf.f);
                const FloatP lpdf = select(L0.isMed, ph, lf.pdfRev);
                const FloatP lpdfR = select(L0.isMed, ph, lf.pdf);

                const SWCSpectrumP Lc0 = L0.flux * lfv * ef.f * E.flux;
                const MaskP preCont = base && (d2 > FloatP(EPS_DENOM)) &&
                                      (Lc0 > SWCSpectrumP(0.f));
                if (!any(preCont))
                    return;

                // Zero ng = no offset.
                const Point3fP shadowO = OffsetRay(E.p, E.dg.ng, ewi, FloatP(EPS_RAY));
                const FloatP dist = enoki::sqrt(d2);
                const FloatP tmax =
                    dist - enoki::max(FloatP(EPS_SHADOW_GAP),
                                      FloatP(EPS_SHADOW_GAP) * dist);
                const UInt32P startMed = StartMedium(E, ewi);
                const ShadowRng rng{seed, sampleIdx, t, Int32P(0),
                                    ConnKey(slot, t, s), BDPT_CONN_SALT};
                const Occlusion oc =
                    Occlude(c.shadow, shadowO, ewi, startMed, tmax, sw, rng, preCont);
                const SWCSpectrumP Tr = oc.Tr;
                // Degenerate connection!
                const MaskP cont = oc.ok && (tmax > FloatP(0.f));
                if (!any(cont))
                    return;
                const SWCSpectrumP Lc = Lc0 * divp(FloatP(1.f), d2) * Tr;

                const FloatP ecosi =
                    select(E.isMed, FloatP(1.f), abs(dot(ewi, E.dg.ng)));
                const FloatP lcoso =
                    select(L0.isMed, FloatP(1.f), abs(dot(lwi, L0.dg.ng)));
                const FloatP invD2 = divp(FloatP(1.f), d2);

                // Read each endpoint's recursion record.
                const MisEnd Lm = LoadMisEnd(lightPs, lPath, li, cont);
                const MisEnd Em = LoadMisEnd(eyePs, ePath, ei, cont);
                Trans4 t4;
                t4.pE_m = ef.pdf * lcoso * invD2;
                t4.pE_mm1 = lpdfR * Lm.gPrev;
                t4.pL_s = lpdf * ecosi * invD2;
                t4.pL_sp1 = ef.pdfRev * Em.gPrev;
                const FloatP w = WeightGen(c, Lm, Em, t4);
                AddToSample(tbl.L.data(), sample, Lc * w, cont);
            }
        };


    } // namespace wf
} // namespace lux2

#endif // LUX2_INTEGRATORS_WF_CONNECTORS_H
