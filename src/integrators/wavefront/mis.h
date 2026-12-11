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

// Wavefront vector MIS VCM-style recursion.
//
// Math. Vertices y_0 (light origin) .. y_k (camera). Strategy i = #light
// vertices. pL[j]/pE[j] are the area densities of y_j from the light/eye walk;
// pD0 the density of y_0 when sampled directly from y_1 (NEE). Mis(x) = x^k is
// applied to EVERY pdf (not to sums) via pw().
//
//   1/w(s,t) = wLight + 1 + wCam
//   light endpoint m = s-1 :  wLight = Mis(pE_m) * (A[m] + Mis(pE_{m-1}) * B[m])
//   eye   endpoint   s     :  wCam   = Mis(pL_s) * (AE[s] + Mis(pL_{s+1}) * BE[s])
//
// Per vertex, built while the walk proceeds (v = vertex being written):
//   A[v] = gate(v-1) * f / Mis(pFwd[v])   f = Mis(pD0)/Mis(pL0) at light v==1, else 1
//   B[v] = (A[v-1]*gate(v-1) + Mis(pRev[v-2]) * B[v-1]) / Mis(pFwd[v])
// A is stored without the specular gate ("Ans").

#ifndef LUX2_INTEGRATORS_WF_MIS_H
#define LUX2_INTEGRATORS_WF_MIS_H

#include "integrators/debug/integrator_debug.h"
#include "integrators/wavefront/lane/math.h"
#include "integrators/wavefront/storage.h"
#include "integrators/wavefront/types.h"

#include "core/math/math.h"

#include <enoki/array.h>

namespace lux2
{
    namespace wf
    {
        // Per-vertex recursion step.
        template <class Lanes>
        struct MisStep
        {
            static void Run(const WalkCtx &c, Lanes &L, const MaskP &writeV,
                            const FloatP &pFwdArea, const MaskP &specNow,
                            const FloatP &revPrevArea, const FloatP &f,
                            FloatP *outAns, FloatP *outB)
            {
                const float k = c.cfg.misPower;
                const FloatP inv = divp(FloatP(1.f), pw(pFwdArea, k));
                // Gate of vertex v-1.
                const FloatP gatePrev =
                    select(L.specPrev, FloatP(0.f), FloatP(1.f));
                const FloatP Ans = gatePrev * f * inv;
                // B(v) needs A(v-1) with its gate. Same register.
                const FloatP B =
                    (L.misAns * gatePrev + L.misRevPrev * L.misB) * inv;
                *outAns = Ans;
                *outB = B;
                L.misAns = select(writeV, Ans, L.misAns);
                L.misB = select(writeV, B, L.misB);
                L.misRevPrev = select(writeV, pw(revPrevArea, k), L.misRevPrev);
                L.specPrev = select(writeV, specNow, L.specPrev);
            }
        };

        // One connection endpoint read from MIS record.
        struct MisEnd
        {
            FloatP Ans, B, gPrev;
            MaskP bitSpec;
        };

        // Load the endpoint MIS record.
        inline MisEnd LoadMisEnd(const PathStore &ps, const UInt32P &path,
                                 const Int32P &idx, const MaskP &m)
        {
            const UInt32P rec = RecIdx(ps, path, idx, m);
            const uint32_t *w = ps.arena->misWords.data();
            MisEnd e;
            e.Ans = reinterpret_array<FloatP>(
                LoadWord(w, RecWord<MIS_WORDS>(rec, MisTag::A::Word), m));
            e.B = reinterpret_array<FloatP>(
                LoadWord(w, RecWord<MIS_WORDS>(rec, MisTag::B::Word), m));
            e.gPrev = reinterpret_array<FloatP>(
                LoadWord(w, RecWord<MIS_WORDS>(rec, MisTag::gPrev::Word), m));
            e.bitSpec = neq(LoadWord(w, RecWord<MIS_WORDS>(rec,
                                                           MisTag::bits::Word),
                                     m) &
                                UInt32P(1u),
                            UInt32P(0u));
            return e;
        }

        // The four connection densities for a general join.
        //   pE_m   = ef.pdf    * lcoso * invD2   (extend light toward eye)
        //   pE_mm1 = lpdfR     * L.gPrev
        //   pL_s   = lpdf      * ecosi * invD2   (extend eye toward light)
        //   pL_sp1 = ef.pdfRev * E.gPrev
        struct Trans4
        {
            FloatP pE_m, pE_mm1, pL_s, pL_sp1;
        };

        // General connection weight (s >= 2, t >= 2).
        inline FloatP WeightGen(const WalkCtx &c, const MisEnd &L,
                                const MisEnd &E, const Trans4 &t)
        {
            if (c.cfg.noMis)
                return FloatP(1.f);
            const float k = c.cfg.misPower;
            const FloatP wl = pw(t.pE_m, k) * (L.Ans + pw(t.pE_mm1, k) * L.B);
            const FloatP wc = pw(t.pL_s, k) * (E.Ans + pw(t.pL_sp1, k) * E.B);
            return divp(FloatP(1.f), wl + FloatP(1.f) + wc);
        }

        // NEE at an eye vertex (s = 1, t >= 2). The light side is the virtual
        // direct sampled origin.
        //   pE0 = ef.pdf * cosL * invD2
        //   pD0 = ConvertDensity(vertex, li.pdfL, li.p, li.n)
        //   pL0 = pLP / area
        //   pL1 = (cosL * INVPI) * ecosi * invD2
        //   pL2 = ef.pdfRev * gPrev
        struct NeeArea
        {
            FloatP pE0, pD0, pL0, pL1, pL2;
        };
        inline FloatP WeightNee(const WalkCtx &c, const FloatP &Ans,
                                const FloatP &B, const NeeArea &n)
        {
            if (c.cfg.noMis)
                return FloatP(1.f);
            const float k = c.cfg.misPower;
            const FloatP pwD0 = pw(n.pD0, k);
            const FloatP wl = divp(pw(n.pE0, k), pwD0);
            const FloatP tail = pw(n.pL1, k) * (Ans + pw(n.pL2, k) * B);
            const FloatP wc = divp(pw(n.pL0, k), pwD0) * tail;
            return divp(FloatP(1.f), wl + FloatP(1.f) + wc);
        }

        // Camera-vertex NEE (s = 1, t = 1).
        //   pE0 = We * cosL * invD2
        //   pD0 = ConvertDensity(E0, li.pdfL, li.p, li.n)
        inline FloatP WeightCamNee(const WalkCtx &c, const FloatP &pE0,
                                   const FloatP &pD0)
        {
            if (c.cfg.noMis)
                return FloatP(1.f);
            const float k = c.cfg.misPower;
            return divp(FloatP(1.f),
                        divp(pw(pE0, k), pw(pD0, k)) + FloatP(1.f));
        }

        // Light vertex to camera (t = 1, s >= 2). TODO: The eye extension is empty
        // (the t=0 strategy is not implemented), so wc=0.
        //   pE_m   = We * lcoso * invD2
        //   pE_mm1 = lf.pdf * gPrev
        inline FloatP WeightLightCam(const WalkCtx &c, const FloatP &Ans,
                                     const FloatP &B, const FloatP &pE_m,
                                     const FloatP &pE_mm1)
        {
            if (c.cfg.noMis)
                return FloatP(1.f);
            const float k = c.cfg.misPower;
            const FloatP wl = pw(pE_m, k) * (Ans + pw(pE_mm1, k) * B);
            return divp(FloatP(1.f), wl + FloatP(1.f));
        }

        // s = 0 the eye path terminated on an emitter. The lane registers
        // describe the last written eye vertex y_1.
        //   pE0 = prevPdfR * cB / d2
        //   pD0 = pdfLightDirect
        //   pL0 = pLP / area
        //   pL1 = emitPdf * prevCosi / d2
        struct HitLightPdf
        {
            FloatP pE0, pD0, pL0, pL1;
        };
        inline FloatP WeightHitLight(const WalkCtx &c, const FloatP &misAns,
                                     const FloatP &misB,
                                     const FloatP &misRevPrev,
                                     const MaskP &specPrev,
                                     const HitLightPdf &n)
        {
            if (c.cfg.noMis)
                return FloatP(1.f);
            const float k = c.cfg.misPower;
            const FloatP gatePrev =
                select(specPrev, FloatP(0.f), FloatP(1.f));
            const FloatP pwE0 = pw(n.pE0, k);
            const FloatP pwL0 = pw(n.pL0, k);
            // f = Mis(pD0)/Mis(pL0) applies only at the camera vertex.
            const FloatP AE0 = gatePrev * divp(pw(n.pD0, k), pwL0) / pwE0;
            const FloatP BE0 =
                (misAns * gatePrev + misRevPrev * misB) / pwE0;
            return divp(FloatP(1.f),
                        FloatP(1.f) + pwL0 * (AE0 + pw(n.pL1, k) * BE0));
        }

    } // namespace wf
} // namespace lux2

#endif // LUX2_INTEGRATORS_WF_MIS_H
