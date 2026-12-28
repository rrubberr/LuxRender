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

#ifndef LUX2_MEDIA_HETEROGENEOUS_H
#define LUX2_MEDIA_HETEROGENEOUS_H

#include "core/math/ray.h"
#include "core/math/transform.h"
#include "core/medium.h"
#include "core/phase.h"
#include "core/texture.h"
#include "core/tracked.h"
#include "core/volumefield.h"

#include <algorithm>
#include <memory>

namespace lux2
{
    class ParamSet;
    struct PluginContext;

    // A medium point has no shading DG, so build one.
    inline DifferentialGeometryP PointDG(const Point3fP &p)
    {
        DifferentialGeometryP dg;
        dg.xformSlot = UInt32P(0);
        dg.p = p;
        dg.n = dg.ng = Normal3fP(0.f, 0.f, 1.f);
        dg.entering = MaskP(false);
        dg.uv_u = dg.uv_v = FloatP(0.f);
        dg.dp_du = dg.dp_dv = dg.dp_ds = dg.dp_dt = Vector3fP(0.f);
        dg.footprint = FloatP(0.f);
        return dg;
    }

    // Mitsuba 2 style heterogeneous medium.
    class HeterogeneousMedium : public TrackedMedium
    {
    public:
        HeterogeneousMedium(std::shared_ptr<ColorTexture> sa,
                            std::shared_ptr<ColorTexture> ss,
                            std::shared_ptr<ColorTexture> le, float g,
                            float sigBar)
            : m_sa(std::move(sa)), m_ss(std::move(ss)), m_le(std::move(le)),
              m_k(SchlickK(g)), m_sigBar(sigBar)
        {
        }

        uint32_t flags() const override
        {
            return MF_Tracked | (m_emissive ? MF_Emissive : 0u);
        }

        bool IsVacuum() const override { return !(m_sigBar > 0.f); }

        SWCSpectrumP SigmaA(const SpectrumWavelengthsP &sw, const Point3fP &p,
                            MaskP active) const override
        {
            return enoki::max(m_sa->Evaluate(PointDG(p), sw, active),
                              FloatP(0.f));
        }

        SWCSpectrumP SigmaS(const SpectrumWavelengthsP &sw, const Point3fP &p,
                            MaskP active) const override
        {
            return enoki::max(m_ss->Evaluate(PointDG(p), sw, active),
                              FloatP(0.f));
        }

        SWCSpectrumP Lve(const SpectrumWavelengthsP &sw, const Point3fP &p,
                         MaskP active) const override
        {
            if (!m_le)
                return SWCSpectrumP(0.f);
            return enoki::max(m_le->Evaluate(PointDG(p), sw, active),
                              FloatP(0.f));
        }

        FloatP PhaseK(const SpectrumWavelengthsP &, const Point3fP &,
                      const FloatP &, MaskP) const override
        {
            return FloatP(m_k);
        }

        FloatP PhasePdf(const SpectrumWavelengthsP &, const Point3fP &,
                        const Vector3fP &wo, const Vector3fP &wi,
                        MaskP active) const override
        {
            return enoki::select(active, SchlickPdf(FloatP(m_k), wo, wi),
                                 FloatP(0.f));
        }

        // One segment over the whole interval when no majorant grid is present.
        void MajorantBegin(const RayP &ray, const FloatP &t0, const FloatP &t1,
                           MajorantState &ms, MaskP active) const override
        {
            if (!m_grid.IsValid())
            {
                ms.tStart = t0;
                ms.tEnd = t1;
                ms.sigBar = FloatP(m_sigBar);
                return;
            }

            // Walk in grid space.
            const Transform w2l = m_w2t.inverse();
            const Point3fP o = w2l.transform_affine(ray.o);
            const Vector3fP d = w2l * ray.d;

            // Slab clip against the grid box, intersected with [t0, t1].
            FloatP tn = t0, tf = t1;
            MaskP ok = active;
            for (int a = 0; a < 3; ++a)
            {
                const FloatP od = a == 0 ? o.x() : (a == 1 ? o.y() : o.z());
                const FloatP dd = a == 0 ? d.x() : (a == 1 ? d.y() : d.z());
                const FloatP bmin =
                    a == 0 ? m_grid.bound.pMin.x()
                    : a == 1 ? m_grid.bound.pMin.y()
                             : m_grid.bound.pMin.z();
                const FloatP bmax =
                    a == 0 ? m_grid.bound.pMax.x()
                    : a == 1 ? m_grid.bound.pMax.y()
                             : m_grid.bound.pMax.z();
                const MaskP par = enoki::eq(dd, FloatP(0.f));
                const MaskP parOk = (od >= bmin) && (od <= bmax);
                const FloatP inv = select(par, FloatP(0.f), enoki::rcp(dd));
                FloatP ta = (bmin - od) * inv;
                FloatP tb = (bmax - od) * inv;
                const MaskP swap = ta > tb;
                tn = select(par, tn, enoki::max(tn, select(swap, tb, ta)));
                tf = select(par, tf, enoki::min(tf, select(swap, ta, tb)));
                ok = ok && select(par, parOk, MaskP(true));
            }
            const MaskP hit = ok && (tn < tf) && (tf > t0);
            tn = enoki::clamp(tn, t0, t1);
            tf = enoki::clamp(tf, t0, t1);

            // Misses get an empty segment.
            ms.tStart = select(hit, tn, t1);
            ms.tEnd = select(hit, tn, t1);
            ms.sigBar = FloatP(0.f);
            enoki::masked(ms.dda.tExit, hit) = tf;
            if (any(hit))
                DDAInit(ms.dda, m_grid, o, d, tn, hit);
        }

        // Step the majorant grid one cell. Base returns false when no grid.
        MaskP MajorantNext(MajorantState &ms, MaskP active) const override
        {
            if (!m_grid.IsValid())
                return Medium::MajorantNext(ms, active);

            MajorantDDA &a = ms.dda;
            const MaskP ok = active && a.inside && ms.tEnd < a.tExit;
            if (none(ok))
                return MaskP(false);
            const FloatP tNext =
                enoki::min(a.tMaxX, enoki::min(a.tMaxY, a.tMaxZ));
            const UInt32P idx((a.iz * m_grid.ny + a.iy) * m_grid.nx + a.ix);
            const FloatP cell =
                enoki::gather<FloatP>(m_grid.maxDensity.data(), idx, ok);
            enoki::masked(ms.tEnd, ok) = enoki::min(tNext, a.tExit);
            enoki::masked(ms.sigBar, ok) = cell * m_sigScale;
            a.Advance(m_grid, ok);
            return ok;
        }

        // Set by the factory when an emission texture is present.
        void SetEmissive(bool e) { m_emissive = e; }

        // Enable the cell majorant grid.
        void SetMajorantGrid(const MajorantGrid &grid, const Transform &w2t,
                             float sigScale)
        {
            m_grid = grid;
            m_w2t = w2t;
            m_sigScale = sigScale;
        }

        static std::shared_ptr<Medium> CreateMedium(const PluginContext &ctx);

    private:
        std::shared_ptr<ColorTexture> m_sa, m_ss, m_le;
        float m_k, m_sigBar;
        bool m_emissive = false;

        // Optional cell majorant grid.
        MajorantGrid m_grid;
        Transform m_w2t;
        float m_sigScale = 0.f;
    };

} // namespace lux2

#endif // LUX2_MEDIA_HETEROGENEOUS_H
