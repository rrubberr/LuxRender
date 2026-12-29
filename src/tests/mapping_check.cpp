/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 *                                                                         *
 ***************************************************************************/

// Verifies the shared 2D/3D texture-coordinate machinery in
// core/texture_mapping.{h,cpp} (Final-Doc §7). Covers:
//   1. UV identity (scale + delta) against hand-computed lanes.
//   2. Spherical values (catches the historical 2*pi double-scale bug).
//   3. Spherical wrap continuity across phi = +/-pi (no NaN, ~su jump).
//   4. Cylindrical values + on-axis finiteness.
//   5. Planar projection with arbitrary v1/v2.
//   6. MapDuv Jacobian vs central differences, all kinds, |q| in {0.5,1,3}.
//   7. Pole/origin lanes stay finite.
//   8. 3D transform direction (D1): Scale(2) => Map(p) == 2p.
//   9. 3D options order: S(1/s)*Rx*Ry*Rz*T(-t).
//  10. GlobalNormal uses the inverse-transpose under non-uniform scale.
//  11. Inactive lanes (garbage p/uv/n) don't perturb active lanes.
//  12. Scalar x packet: every lane agrees with per-lane scalar evaluation.

#include "core/texture_mapping.h"
#include "core/geom_xform.h"
#include "core/math/math.h"
#include "core/math/transform.h"
#include "core/math/vecp.h"
#include "core/paramset.h"
#include "core/mipmap.h"
#include "core/noise.h"
#include "textures/imagemap.h"
#include "textures/uv.h"
#include "textures/checkerboard.h"
#include "textures/uvmask.h"
#include "textures/dots.h"
#include "textures/brick.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace lux2;

namespace
{

int g_failures = 0;

void
Check(bool cond, const char *what)
{
    if (!cond)
        {
            std::cerr << "  FAIL: " << what << std::endl;
            ++g_failures;
        }
    else
        {
            std::cout << "  ok:   " << what << std::endl;
        }
}

bool
Close(float a, float b, float tol = 1e-3f)
{
    return std::fabs(a - b)
           <= tol * std::max(1.f, std::max(std::fabs(a), std::fabs(b)));
}

// A DG with broadcast scalars; per-lane fields are filled by callers.
DifferentialGeometryP
MakeDG()
{
    DifferentialGeometryP dg;
    dg.p = Point3fP(FloatP(0.f), FloatP(0.f), FloatP(0.f));
    dg.n = Normal3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f));
    dg.uv_u = FloatP(0.f);
    dg.uv_v = FloatP(0.f);
    dg.dp_du = Vector3fP(FloatP(1.f), FloatP(0.f), FloatP(0.f));
    dg.dp_dv = Vector3fP(FloatP(0.f), FloatP(1.f), FloatP(0.f));
    return dg;
}

ParamSet &
AddStr(ParamSet &ps, const char *name, const std::string &v)
{
    ps.AddString(name, &v, 1);
    return ps;
}
ParamSet &
AddF(ParamSet &ps, const char *name, float v)
{
    ps.AddFloat(name, &v, 1);
    return ps;
}
ParamSet &
AddV(ParamSet &ps, const char *name, const Vector3f &v)
{
    ps.AddVector(name, &v, 1);
    return ps;
}

// -----------------------------------------------------------------------
// 1. UV identity.
// -----------------------------------------------------------------------
void
CheckUVIdentity()
{
    TextureMapping2D m = TextureMapping2D::UV(2.f, 3.f, 0.1f, 0.2f);
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = float(i) * 0.05f;
            dg.uv_v[i] = float(i) * 0.10f;
        }
    FloatP s, t;
    m.Map(dg, &s, &t);
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float u = float(i) * 0.05f, v = float(i) * 0.10f;
            if (!Close(s[i], 2.f * u + 0.1f))
                ok = false;
            if (!Close(t[i], 3.f * v + 0.2f))
                ok = false;
        }
    Check(ok, "UV mapping: s=su*u+du, t=sv*v+dv per lane");
}

// -----------------------------------------------------------------------
// 2. Spherical values (catches the 2*pi double-scale bug).
// -----------------------------------------------------------------------
void
CheckSphericalValues()
{
    ParamSet ps;
    AddStr(ps, "mapping", "spherical");
    AddF(ps, "uscale", 1.7f);
    AddF(ps, "vscale", 0.9f);
    AddF(ps, "udelta", 0.25f);
    AddF(ps, "vdelta", -0.1f);
    // tex2world = identity => worldToTexture = identity.
    TextureMapping2D m = TextureMapping2D::FromParams(Transform(), ps);

    DifferentialGeometryP dg = MakeDG();
    // A point at phi=225deg, theta=72.5deg, radius 1.3 (|q| != 1).
    const double phi = 225.0 * M_PI / 180.0;
    const double theta = 72.5 * M_PI / 180.0;
    const double r = 1.3;
    const float px = float(r * std::sin(theta) * std::cos(phi));
    const float py = float(r * std::sin(theta) * std::sin(phi));
    const float pz = float(r * std::cos(theta));
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = px;
            dg.p.y()[i] = py;
            dg.p.z()[i] = pz;
        }
    FloatP s, t;
    m.Map(dg, &s, &t);

    // Expected in double: s = phi/(2pi)*su + du (phi already in [0,2pi)),
    //                    t = theta/pi*sv + dv.
    const double expS = (phi / (2.0 * M_PI)) * 1.7 + 0.25;
    const double expT = (theta / M_PI) * 0.9 - 0.1;
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!Close(s[i], float(expS), 1e-4f))
                ok = false;
            if (!Close(t[i], float(expT), 1e-4f))
                ok = false;
        }
    Check(ok, "Spherical s,t match atan2/acos reference (no 2pi double-scale)");
}

// -----------------------------------------------------------------------
// 3. Spherical wrap continuity across phi = +/-pi.
// -----------------------------------------------------------------------
void
CheckSphericalWrap()
{
    TextureMapping2D m = TextureMapping2D::FromParams(
        Transform(),
        []
            {
                ParamSet ps;
                AddStr(ps, "mapping", "spherical");
                return ps;
            }());

    DifferentialGeometryP dg = MakeDG();
    const float eps = 1e-4f;
    // The azimuth wraps at phi=0 (positive x-axis): atan2 returns +eps just
    // above and -eps (-> +2pi-eps after wrapping) just below.
    dg.p.x()[0] = 1.f;
    dg.p.y()[0] = +eps;
    dg.p.z()[0] = 0.f;
    dg.p.x()[1] = 1.f;
    dg.p.y()[1] = -eps;
    dg.p.z()[1] = 0.f;
    FloatP s, t;
    m.Map(dg, &s, &t);
    const float jump = std::fabs(s[0] - s[1]); // ~ su (== 1) across the seam
    bool finite = std::isfinite(s[0]) && std::isfinite(s[1]);
    Check(finite, "Spherical wrap: s finite at the phi=0 seam");
    Check(Close(jump, 1.f, 5e-2f),
          "Spherical wrap: s jumps by ~su across the phi=0 seam");
}

// -----------------------------------------------------------------------
// 4. Cylindrical values + on-axis finiteness.
// -----------------------------------------------------------------------
void
CheckCylindrical()
{
    ParamSet ps;
    AddStr(ps, "mapping", "cylindrical");
    AddF(ps, "uscale", 2.f);
    AddF(ps, "udelta", 0.3f);
    TextureMapping2D m = TextureMapping2D::FromParams(Transform(), ps);

    DifferentialGeometryP dg = MakeDG();
    // lane0: p=(1,0,0) -> phi=0 -> s=du; t=0.5-0.5z=0.5
    dg.p.x()[0] = 1.f;
    dg.p.y()[0] = 0.f;
    dg.p.z()[0] = 0.f;
    // lane1: p=(-1,0,0) -> phi=pi -> s=0.5*su+du=1.3; t=0.5
    dg.p.x()[1] = -1.f;
    dg.p.y()[1] = 0.f;
    dg.p.z()[1] = 0.f;
    // lane2: on-axis (0,0,0.4) -> atan2(0,0)=0 -> s=du; t=0.5-0.2=0.3
    dg.p.x()[2] = 0.f;
    dg.p.y()[2] = 0.f;
    dg.p.z()[2] = 0.4f;
    FloatP s, t;
    m.Map(dg, &s, &t);
    Check(Close(s[0], 0.3f), "Cylindrical p=(1,0,0): s==udelta");
    Check(Close(t[0], 0.5f), "Cylindrical p=(1,0,0): t==0.5-0.5z");
    Check(Close(s[1], 1.3f), "Cylindrical p=(-1,0,0): s==0.5*su+du");
    Check(std::isfinite(s[2]) && std::isfinite(t[2]),
          "Cylindrical on-axis lane is finite");
    Check(Close(s[2], 0.3f), "Cylindrical on-axis: s==udelta (atan2(0,0)=0)");
}

// -----------------------------------------------------------------------
// 5. Planar projection with arbitrary v1/v2.
// -----------------------------------------------------------------------
void
CheckPlanar()
{
    ParamSet ps;
    AddStr(ps, "mapping", "planar");
    AddV(ps, "v1", Vector3f(1.f, 0.f, 0.f));
    AddV(ps, "v2", Vector3f(0.f, 0.f, 1.f));
    AddF(ps, "udelta", 0.5f);
    AddF(ps, "vdelta", -0.25f);
    TextureMapping2D m = TextureMapping2D::FromParams(Transform(), ps);

    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = float(i) * 0.3f - 1.f;
            dg.p.y()[i] = 7.f; // ignored by v1/v2
            dg.p.z()[i] = float(i) * -0.2f + 0.5f;
        }
    FloatP s, t;
    m.Map(dg, &s, &t);
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float x = float(i) * 0.3f - 1.f;
            float z = float(i) * -0.2f + 0.5f;
            if (!Close(s[i], x + 0.5f))
                ok = false;
            if (!Close(t[i], z - 0.25f))
                ok = false;
        }
    Check(ok, "Planar: s=x+du, t=z+dv with v1=(1,0,0),v2=(0,0,1)");
}

// -----------------------------------------------------------------------
// 6. MapDuv Jacobian vs central differences (all kinds).
// -----------------------------------------------------------------------
void
CheckMapDuvFiniteDiff()
{
    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> dir(-1.f, 1.f);

    auto makeMapping = [](const char *kind)
        {
            ParamSet ps;
            AddStr(ps, "mapping", kind);
            AddF(ps, "uscale", 1.7f);
            AddF(ps, "vscale", 0.9f);
            AddF(ps, "udelta", 0.25f);
            AddF(ps, "vdelta", -0.1f);
            if (std::string(kind) == "planar")
                {
                    AddV(ps, "v1", Vector3f(0.6f, 0.8f, 0.f));
                    AddV(ps, "v2", Vector3f(0.f, 0.5f, 0.866f));
                }
            return TextureMapping2D::FromParams(Transform(), ps);
        };

    const char *kinds[] = { "uv", "spherical", "cylindrical", "planar" };
    for (const char *kind : kinds)
        {
            TextureMapping2D m = makeMapping(kind);
            // Build a packet of distinct surface points with tangents that have
            // a z-component (a purely horizontal step hides the dt/du sign
            // bug).
            DifferentialGeometryP dg = MakeDG();
            float baseX[PACKET_WIDTH], baseY[PACKET_WIDTH], baseZ[PACKET_WIDTH];
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    // Random direction, radius in {0.5,1,3} cycled. Keep the
                    // direction well-conditioned for spherical/cylindrical:
                    // away from the poles
                    // (|z|/r <= 0.7) and off the z-axis (xy-radius/r >= 0.4),
                    // so the analytic Jacobian and central differences both
                    // stay finite and agree. (Pole/axis finiteness is checked
                    // separately.)
                    float radii[] = { 0.5f, 1.f, 3.f };
                    float r = radii[i % 3];
                    Vector3f d;
                    baseX[i] = r * 0.6f;
                    baseY[i] = r * 0.6f;
                    baseZ[i] = r * 0.5f;
                    for (int attempt = 0; attempt < 64; ++attempt)
                        {
                            d = Vector3f(dir(rng), dir(rng), dir(rng));
                            float len = std::sqrt(d.x() * d.x() + d.y() * d.y()
                                                  + d.z() * d.z());
                            if (len < 1e-3f)
                                continue;
                            const float nz = std::fabs(d.z()) / len;
                            const float nxy
                                = std::sqrt(d.x() * d.x() + d.y() * d.y())
                                  / len;
                            if (nz <= 0.7f && nxy >= 0.4f)
                                {
                                    baseX[i] = r * d.x() / len;
                                    baseY[i] = r * d.y() / len;
                                    baseZ[i] = r * d.z() / len;
                                    break;
                                }
                        }
                    dg.p.x()[i] = baseX[i];
                    dg.p.y()[i] = baseY[i];
                    dg.p.z()[i] = baseZ[i];
                }
            // Tangent steps: include a z-component (a purely horizontal step
            // hides the dt/du sign bug). Shared with the perturbation below so
            // they cannot drift apart.
            const float tu[3] = { 0.3f, 0.1f, 0.25f };
            const float tv[3] = { -0.2f, 0.4f, 0.15f };
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    dg.dp_du.x()[i] = tu[0];
                    dg.dp_du.y()[i] = tu[1];
                    dg.dp_du.z()[i] = tu[2];
                    dg.dp_dv.x()[i] = tv[0];
                    dg.dp_dv.y()[i] = tv[1];
                    dg.dp_dv.z()[i] = tv[2];
                }

            FloatP s, t, dsdu, dtdu, dsdv, dtdv;
            m.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);

            // Central differences. The UV mapping reads dg.uv_u/uv_v, not dg.p,
            // so perturb the parameter the kind actually consumes; perturbing p
            // for a uv mapping would give an FD of 0 against a correct analytic
            // su/sv.
            const bool isUV = std::string(kind) == "uv";
            const float h = 1e-3f;
            auto perturb = [&](float sign, const float step[3])
                {
                    DifferentialGeometryP d = dg;
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        {
                            if (isUV)
                                {
                                    // step[0] selects the u or v axis of the
                                    // (u,v) domain.
                                    if (step == tu)
                                        d.uv_u[i] += sign * h;
                                    else
                                        d.uv_v[i] += sign * h;
                                }
                            else
                                {
                                    const float k = sign * h;
                                    d.p.x()[i] = baseX[i] + k * step[0];
                                    d.p.y()[i] = baseY[i] + k * step[1];
                                    d.p.z()[i] = baseZ[i] + k * step[2];
                                }
                        }
                    return d;
                };

            DifferentialGeometryP dgUp = perturb(+1.f, tu);
            DifferentialGeometryP dgUm = perturb(-1.f, tu);
            DifferentialGeometryP dgVp = perturb(+1.f, tv);
            DifferentialGeometryP dgVm = perturb(-1.f, tv);
            FloatP sUp, tUp, sUm, tUm, sVp, tVp, sVm, tVm;
            m.Map(dgUp, &sUp, &tUp);
            m.Map(dgUm, &sUm, &tUm);
            m.Map(dgVp, &sVp, &tVp);
            m.Map(dgVm, &sVm, &tVm);

            bool ok = true;
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    const float fd_dsdu = (sUp[i] - sUm[i]) / (2.f * h);
                    const float fd_dtdu = (tUp[i] - tUm[i]) / (2.f * h);
                    const float fd_dsdv = (sVp[i] - sVm[i]) / (2.f * h);
                    const float fd_dtdv = (tVp[i] - tVm[i]) / (2.f * h);
                    if (!Close(dsdu[i], fd_dsdu, 1e-2f))
                        ok = false;
                    if (!Close(dtdu[i], fd_dtdu, 1e-2f))
                        ok = false;
                    if (!Close(dsdv[i], fd_dsdv, 1e-2f))
                        ok = false;
                    if (!Close(dtdv[i], fd_dtdv, 1e-2f))
                        ok = false;
                }
            Check(ok, "MapDuv full Jacobian matches central differences");
        }
}

// -----------------------------------------------------------------------
// 7. Pole/origin lanes stay finite.
// -----------------------------------------------------------------------
void
CheckPoleOriginFinite()
{
    TextureMapping2D sph = TextureMapping2D::FromParams(
        Transform(),
        []
            {
                ParamSet ps;
                AddStr(ps, "mapping", "spherical");
                return ps;
            }());
    DifferentialGeometryP dg = MakeDG();
    dg.p.x()[0] = 0.f;
    dg.p.y()[0] = 0.f;
    dg.p.z()[0] = 1.f; // +pole
    dg.p.x()[1] = 0.f;
    dg.p.y()[1] = 0.f;
    dg.p.z()[1] = -1.f; // -pole
    dg.p.x()[2] = 0.f;
    dg.p.y()[2] = 0.f;
    dg.p.z()[2] = 0.f; // origin
    FloatP s, t, dsdu, dtdu, dsdv, dtdv;
    sph.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
    bool ok = true;
    for (size_t i = 0; i < 3; ++i)
        {
            if (!std::isfinite(s[i]) || !std::isfinite(t[i]))
                ok = false;
            if (!std::isfinite(dsdu[i]) || !std::isfinite(dtdu[i]))
                ok = false;
        }
    Check(ok, "Spherical MapDuv finite at poles and origin");
}

// -----------------------------------------------------------------------
// 8. 3D transform direction (D1): Scale(2) => Map(p) == 2p.
// -----------------------------------------------------------------------
void
Check3DDirection()
{
    TextureMapping3D m = TextureMapping3D::FromParams(
        Transform::scale(Vector3f(2.f, 2.f, 2.f)), ParamSet());
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = float(i) - 4.f;
            dg.p.y()[i] = 0.5f * float(i);
            dg.p.z()[i] = -0.25f * float(i);
        }
    Point3fP q = m.Map(dg);
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!Close(q.x()[i], 2.f * dg.p.x()[i]))
                ok = false;
            if (!Close(q.y()[i], 2.f * dg.p.y()[i]))
                ok = false;
            if (!Close(q.z()[i], 2.f * dg.p.z()[i]))
                ok = false;
        }
    Check(ok, "3D Global: tex2world=Scale(2) => Map(p)==2p (legacy asymmetry)");
}

// -----------------------------------------------------------------------
// 9. 3D options order: S(1/s)*Rx*Ry*Rz*T(-t).
// -----------------------------------------------------------------------
void
Check3DOptionsOrder()
{
    ParamSet ps;
    AddV(ps, "scale", Vector3f(2.f, 4.f, 8.f));
    AddV(ps, "rotate", Vector3f(0.f, 90.f, 0.f)); // about Y
    AddV(ps, "translate", Vector3f(1.f, 2.f, 3.f));
    TextureMapping3D m = TextureMapping3D::FromParams(Transform(), ps);

    DifferentialGeometryP dg = MakeDG();
    const float px = 1.f, py = 0.f, pz = 0.f;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = px;
            dg.p.y()[i] = py;
            dg.p.z()[i] = pz;
        }
    Point3fP q = m.Map(dg);

    // Reference: p' = S(1/s) * Ry(90) * T(-t) applied as
    //   texXform = Scale(1/s)*Rx*Ry*Rz*Translate(-t), then Map = texXform*p.
    // Compose in double using the same column-major convention as Transform.
    // Start from p, apply Translate(-t): p - t
    double x0 = px - 1.0, y0 = py - 2.0, z0 = pz - 3.0;
    // Ry(90): about Y (right-handed): x' = cos*x + sin*z ; z' = -sin*x + cos*z
    const double a = 90.0 * M_PI / 180.0;
    const double c = std::cos(a), s = std::sin(a);
    double x1 = c * x0 + s * z0;
    double y1 = y0;
    double z1 = -s * x0 + c * z0;
    // Scale(1/s): divide by scale
    double xr = x1 / 2.0, yr = y1 / 4.0, zr = z1 / 8.0;

    bool ok = Close(q.x()[0], float(xr), 1e-3f)
              && Close(q.y()[0], float(yr), 1e-3f)
              && Close(q.z()[0], float(zr), 1e-3f);
    Check(ok, "3D options compose as S(1/s)*Rx*Ry*Rz*T(-t)");
}

// -----------------------------------------------------------------------
// 10. GlobalNormal uses inverse-transpose under non-uniform scale.
// -----------------------------------------------------------------------
void
CheckGlobalNormal()
{
    // tex2world = Scale(2,1,1). For a normal (0,1,1), the inverse-transpose
    // of Scale(2,1,1) is Scale(1/2,1,1): result (0,1,1) -> (0,1,1) scaled x by
    // 1/2. A plain matrix multiply would leave x unchanged; here x stays 0 so
    // use a normal with a nonzero x to distinguish.
    ParamSet ps;
    AddStr(ps, "coordinates", "globalnormal");
    TextureMapping3D m = TextureMapping3D::FromParams(
        Transform::scale(Vector3f(2.f, 1.f, 1.f)), ps);
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.n.x()[i] = 1.f;
            dg.n.y()[i] = 1.f;
            dg.n.z()[i] = 1.f;
        }
    Point3fP q = m.Map(dg);
    // inverse-transpose of Scale(2,1,1) == Scale(0.5,1,1): (1,1,1)->(0.5,1,1).
    Check(Close(q.x()[0], 0.5f) && Close(q.y()[0], 1.f) && Close(q.z()[0], 1.f),
          "GlobalNormal applies inverse-transpose (not plain matrix)");
}

// -----------------------------------------------------------------------
// 11. Inactive lanes (garbage p/uv/n) don't perturb active lanes.
// -----------------------------------------------------------------------
void
CheckInactiveLanes()
{
    TextureMapping2D sph = TextureMapping2D::FromParams(
        Transform(),
        []
            {
                ParamSet ps;
                AddStr(ps, "mapping", "spherical");
                return ps;
            }());
    // Two DGs: one with garbage in inactive lanes, one clean. Active lane 0
    // must produce identical output in both.
    DifferentialGeometryP a = MakeDG(), b = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            a.p.x()[i] = 1.3f;
            a.p.y()[i] = -0.7f;
            a.p.z()[i] = 0.9f;
            b.p.x()[i] = 1.3f;
            b.p.y()[i] = -0.7f;
            b.p.z()[i] = 0.9f;
        }
    // Poison inactive lanes (1..N) in 'a' with huge/NaN-ish but finite values.
    for (size_t i = 1; i < PACKET_WIDTH; ++i)
        {
            a.p.x()[i] = 1e20f;
            a.p.y()[i] = -1e20f;
            a.p.z()[i] = 1e-20f;
        }
    FloatP sa, ta, sb, tb;
    sph.Map(a, &sa, &ta);
    sph.Map(b, &sb, &tb);
    Check(Close(sa[0], sb[0]) && Close(ta[0], tb[0]),
          "Inactive-lane garbage does not change active lane 0");
}

// -----------------------------------------------------------------------
// 12. Scalar x packet: every lane agrees with per-lane scalar evaluation.
// -----------------------------------------------------------------------
void
CheckScalarMatchesPacket()
{
    TextureMapping2D cyl = TextureMapping2D::FromParams(
        Transform(),
        []
            {
                ParamSet ps;
                AddStr(ps, "mapping", "cylindrical");
                AddF(ps, "uscale", 1.5f);
                AddF(ps, "udelta", 0.1f);
                return ps;
            }());
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float ang = float(i) * 0.4f;
            dg.p.x()[i] = std::cos(ang);
            dg.p.y()[i] = std::sin(ang);
            dg.p.z()[i] = 0.2f * float(i) - 1.f;
        }
    FloatP s, t;
    cyl.Map(dg, &s, &t);
    // Recompute each lane by broadcasting that lane's p into a fresh DG.
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            DifferentialGeometryP one = MakeDG();
            one.p.x() = FloatP(dg.p.x()[i]);
            one.p.y() = FloatP(dg.p.y()[i]);
            one.p.z() = FloatP(dg.p.z()[i]);
            FloatP s1, t1;
            cyl.Map(one, &s1, &t1);
            if (!Close(s[i], s1[0]) || !Close(t[i], t1[0]))
                ok = false;
        }
    Check(ok, "Cylindrical: per-lane result == broadcast single-lane result");
}

// -----------------------------------------------------------------------
// 13. (P2) UV filter-width bit-identity: the Jacobian-based width used by
//     imagemap's MapUV must reduce EXACTLY to the old footprint*max(|su|,|sv|)
//     for the UV kind (sqrt(x*x) == |x| in IEEE).
// -----------------------------------------------------------------------
void
CheckUVWidthBitIdentity()
{
    const float su = 2.5f, sv = -0.75f; // include a negative scale
    TextureMapping2D m = TextureMapping2D::UV(su, sv, 0.f, 0.f);
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = float(i) * 0.07f;
            dg.uv_v[i] = float(i) * -0.11f;
            dg.footprint[i] = 0.25f + 0.03f * float(i);
        }
    FloatP S, T, dsdu, dtdu, dsdv, dtdv;
    m.MapDuv(dg, &S, &T, &dsdu, &dtdu, &dsdv, &dtdv);

    // New (imagemap MapUV) formula.
    const FloatP stretch = max(enoki::sqrt(dsdu * dsdu + dtdu * dtdu),
                               enoki::sqrt(dsdv * dsdv + dtdv * dtdv));
    const FloatP widthNew = dg.footprint * stretch;

    // Old formula.
    const float widthScale = std::max(std::fabs(su), std::fabs(sv));
    const FloatP widthOld = dg.footprint * FloatP(widthScale);

    alignas(64) float a[PACKET_WIDTH], b[PACKET_WIDTH];
    enoki::store_unaligned(a, widthNew);
    enoki::store_unaligned(b, widthOld);
    Check(
        std::memcmp(a, b, sizeof(a)) == 0,
        "UV filter width: Jacobian formula is bit-identical to old max(|su|,|sv|)");
}

// -----------------------------------------------------------------------
// 14. (P2) GetDuv chain rule: for a linear-ramp image, du must scale with
//     uscale. Two textures sampled at the SAME mapped s (one su=1, one su=4)
//     must give du4 ~= 4*du1; the old code returned dH/ds and gave du4==du1.
// -----------------------------------------------------------------------
void
CheckGetDuvChainRule()
{
    // Synthetic single-channel linear ramp: red[i] = i/(xres-1), so H(s) ~= s
    // over [0,1] with bilinear+repeat; slope dH/ds ~= 1 away from the seam.
    const int xres = 64, yres = 8, ch = 1;
    std::vector<float> img(size_t(xres) * yres);
    for (int j = 0; j < yres; ++j)
        for (int i = 0; i < xres; ++i)
            img[size_t(j) * xres + i] = float(i) / float(xres - 1);

    auto mipmap
        = std::make_shared<MIPMap>(ImageFilterType::Bilinear, xres, yres, ch,
                                   img.data(), 8.f, ImageWrap::Repeat);

    // Sample at mapped s = 0.5 (well inside the ramp, away from the wrap seam).
    DifferentialGeometryP dg = MakeDG();
    dg.footprint = FloatP(0.f); // forces the small guarded step
    dg.uv_v = FloatP(0.5f);

    // su=1 at u=0.5 -> s=0.5.
    DifferentialGeometryP dg1 = dg;
    dg1.uv_u = FloatP(0.5f);
    ImageFloatTexture tex1(mipmap, 1.f, 1.f, TexChannel::Mean,
                           TextureMapping2D::UV(1.f, 1.f, 0.f, 0.f));
    FloatP du1, dv1;
    tex1.GetDuv(dg1, &du1, &dv1);

    // su=4 at u=0.125 -> s=0.5 (same ramp location).
    DifferentialGeometryP dg4 = dg;
    dg4.uv_u = FloatP(0.125f);
    ImageFloatTexture tex4(mipmap, 1.f, 1.f, TexChannel::Mean,
                           TextureMapping2D::UV(4.f, 1.f, 0.f, 0.f));
    FloatP du4, dv4;
    tex4.GetDuv(dg4, &du4, &dv4);

    // Chain rule: du = dH/ds * su. Same s => same dH/ds, so du4 ~= 4*du1.
    const float ratio = du4[0] / du1[0];
    Check(Close(ratio, 4.f, 2e-2f),
          "GetDuv chain rule: du scales with uscale (ratio ~= 4)");
    // Ramp is constant in t => dv ~= 0.
    Check(std::fabs(dv1[0]) < 1e-3f && std::fabs(dv4[0]) < 1e-3f,
          "GetDuv: dv ~= 0 for a ramp constant in v");
}

// -----------------------------------------------------------------------
// P1.5 local-coordinate channel (GeomXformTable).
// -----------------------------------------------------------------------

// Read back one float word of record `rec` (the table stores raw bits).
float
WordF(const GeomXformTable &t, size_t rec, int w)
{
    return reinterpret_cast<const float *>(
        t.Words())[rec * GeomXformTable::STRIDE + w];
}

// Scalar reference: inv(L2W) applied to a world point (record words 0-11).
Point3f
RefObject(const Transform &L2W, const Point3f &p)
{
    return L2W.inverse().transform_affine(p);
}

// -----------------------------------------------------------------------
// 15. Alignment: the table base is 64-byte aligned after Resize.
// -----------------------------------------------------------------------
void
CheckTableAlignment()
{
    GeomXformTable t;
    t.Resize(37); // arbitrary non-power-of-two count
    const auto addr = reinterpret_cast<std::uintptr_t>(t.Words());
    Check(addr % 64 == 0, "GeomXformTable: Words() is 64-byte aligned");
    Check(t.Records() == 38, "GeomXformTable: Records() == meshCount + 1");
}

// -----------------------------------------------------------------------
// 16. Index convention + identity defaults.
//     Set(0, L2W) writes record 1 and leaves record 0 identity; a mesh that
//     never got Set (record 3) stays identity.
// -----------------------------------------------------------------------
void
CheckIndexConvention()
{
    GeomXformTable t;
    t.Resize(3); // records 0..3
    const Transform L2W = Transform::translate(Vector3f(5.f, -2.f, 1.f));
    t.Set(0, L2W);

    Point3fP p(FloatP(1.f), FloatP(2.f), FloatP(3.f));
    const MaskP all(true);

    // Record 0 (slot 0) is identity: local == global.
    Point3fP r0 = t.ToObject(UInt32P(0u), p, all);
    Check(Close(r0.x()[0], 1.f) && Close(r0.y()[0], 2.f)
              && Close(r0.z()[0], 3.f),
          "Slot 0 is identity (local == global)");

    // Record 1 (slot 1 == mesh 0) holds inv(L2W).
    Point3fP r1 = t.ToObject(UInt32P(1u), p, all);
    const Point3f e1 = RefObject(L2W, Point3f(1.f, 2.f, 3.f));
    Check(Close(r1.x()[0], e1.x()) && Close(r1.y()[0], e1.y())
              && Close(r1.z()[0], e1.z()),
          "Set(0) writes record 1 = inv(L2W)");

    // Record 3 (mesh 2, never Set) is identity.
    Point3fP r3 = t.ToObject(UInt32P(3u), p, all);
    Check(Close(r3.x()[0], 1.f) && Close(r3.y()[0], 2.f)
              && Close(r3.z()[0], 3.f),
          "A mesh that never got Set stays identity");
}

// -----------------------------------------------------------------------
// 17. Normal-word content: words 12-20 == transpose(L2W 3x3) row-major, for a
//     non-uniform-scale + rotated L2W (guards the localnormal layout).
// -----------------------------------------------------------------------
void
CheckNormalWords()
{
    GeomXformTable t;
    t.Resize(1);
    const Transform L2W = Transform::scale(Vector3f(2.f, 3.f, 4.f))
                          * Transform::rotate(Vector3f(0.f, 0.f, 1.f), 30.f);
    t.Set(0, L2W);

    bool ok = true;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            {
                // transpose(L2W3x3)(r,c) == L2W.matrix(c, r).
                const float want = L2W.matrix(c, r);
                if (WordF(t, 1, 12 + r * 3 + c) != want)
                    ok = false;
            }
    Check(ok, "Table words 12-20 == transpose(L2W 3x3)");
}

// -----------------------------------------------------------------------
// 18. Uniform fast path: all active lanes share one slot -> broadcast scalar
//     multiply; must match the per-lane scalar reference.
// -----------------------------------------------------------------------
void
CheckUniformPath()
{
    GeomXformTable t;
    t.Resize(2);
    const Transform L2W = Transform::rotate(Vector3f(1.f, 0.f, 0.f), 45.f)
                          * Transform::translate(Vector3f(-1.f, 0.5f, 2.f));
    t.Set(0, L2W); // record 1

    Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            p.x()[i] = 0.3f * float(i) - 1.f;
            p.y()[i] = -0.2f * float(i) + 0.5f;
            p.z()[i] = 0.1f * float(i);
        }
    // All lanes slot 1 -> uniform branch.
    Point3fP r = t.ToObject(UInt32P(1u), p, MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const Point3f e
                = RefObject(L2W, Point3f(p.x()[i], p.y()[i], p.z()[i]));
            if (!Close(r.x()[i], e.x()) || !Close(r.y()[i], e.y())
                || !Close(r.z()[i], e.z()))
                ok = false;
        }
    Check(ok, "Uniform fast path matches scalar inv(L2W) reference");
}

// -----------------------------------------------------------------------
// 19. Incoherent packet: mixed slots across lanes -> transposed LoadRecords
//     path; each lane uses its own record.
// -----------------------------------------------------------------------
void
CheckIncoherentPacket()
{
    GeomXformTable t;
    t.Resize(3); // records 0..3
    const Transform A = Transform::translate(Vector3f(1.f, 0.f, 0.f));
    const Transform B = Transform::scale(Vector3f(2.f, 2.f, 2.f));
    const Transform C = Transform::rotate(Vector3f(0.f, 1.f, 0.f), 90.f);
    t.Set(0, A); // record 1
    t.Set(1, B); // record 2
    t.Set(2, C); // record 3

    Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
    UInt32P slot(0u);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            p.x()[i] = 1.5f;
            p.y()[i] = -0.7f;
            p.z()[i] = 0.4f;
            const uint32_t rec = 1u + uint32_t(i % 3u); // cycle slots 1,2,3
            slot[i] = rec;
        }
    Point3fP r = t.ToObject(slot, p, MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const Transform &L = (i % 3u == 0) ? A : (i % 3u == 1) ? B : C;
            const Point3f e = RefObject(L, Point3f(1.5f, -0.7f, 0.4f));
            if (!Close(r.x()[i], e.x()) || !Close(r.y()[i], e.y())
                || !Close(r.z()[i], e.z()))
                ok = false;
        }
    Check(ok, "Incoherent packet: each lane uses its own record");
}

// -----------------------------------------------------------------------
// 20. Bad slots: an inactive lane with a huge slot (masked out) and an active
//     lane with an out-of-range slot under the default all-true mask are both
//     clamped to identity; other lanes unaffected, no fault.
// -----------------------------------------------------------------------
void
CheckBadSlots()
{
    GeomXformTable t;
    t.Resize(2); // records 0..2
    const Transform L2W = Transform::translate(Vector3f(3.f, 0.f, 0.f));
    t.Set(0, L2W); // record 1

    Point3fP p(FloatP(1.f), FloatP(1.f), FloatP(1.f));
    UInt32P slot(1u);
    // Lane 5: huge slot but INACTIVE.
    slot[5] = 0xFFFFFFFFu;
    MaskP act(true);
    act[5] = false;
    Point3fP r = t.ToObject(slot, p, act);
    // Active lanes still resolve correctly (lane 0 -> inv(L2W)).
    const Point3f e = RefObject(L2W, Point3f(1.f, 1.f, 1.f));
    Check(Close(r.x()[0], e.x()) && Close(r.y()[0], e.y())
              && Close(r.z()[0], e.z()),
          "Inactive huge slot does not disturb active lanes");

    // Now an out-of-range slot on an ACTIVE lane with the default all-true
    // mask: clamped to record 0 (identity), so that lane returns p unchanged.
    UInt32P slot2(1u);
    slot2[7] = 999999u;
    Point3fP r2 = t.ToObject(slot2, p, MaskP(true));
    Check(Close(r2.x()[7], 1.f) && Close(r2.y()[7], 1.f)
              && Close(r2.z()[7], 1.f),
          "Active out-of-range slot clamps to identity (returns p)");
    // Neighbour lane 6 unaffected (still inv(L2W)).
    Check(Close(r2.x()[6], e.x()),
          "Out-of-range clamp leaves neighbours intact");
}

// -----------------------------------------------------------------------
// 21. Two objects share one local-mapped texture: patterns differ per object
//     and follow each object's own toWorld (the Option A silent-global bug is
//     that they would not).
// -----------------------------------------------------------------------
void
CheckTwoObjectsLocal()
{
    GeomXformTable t;
    t.Resize(2);
    const Transform W0 = Transform(); // mesh 0: identity
    const Transform W1
        = Transform::translate(Vector3f(5.f, 0.f, 0.f)); // mesh 1
    t.Set(0, W0);
    t.Set(1, W1);

    ParamSet ps;
    AddStr(ps, "coordinates", "local");
    TextureMapping3D m = TextureMapping3D::FromParams(Transform(), ps, &t);
    Check(m.Kind() == Map3DKind::Local,
          "Local kind survives construction when a table is supplied");

    // Same world point on both objects.
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = 1.f;
            dg.p.y()[i] = 2.f;
            dg.p.z()[i] = 3.f;
        }
    dg.xformSlot[0] = 1u; // object 0
    dg.xformSlot[1] = 2u; // object 1
    Point3fP q = m.Map(dg);

    const Point3f e0 = RefObject(W0, Point3f(1.f, 2.f, 3.f));
    const Point3f e1 = RefObject(W1, Point3f(1.f, 2.f, 3.f));
    Check(Close(q.x()[0], e0.x()) && Close(q.y()[0], e0.y())
              && Close(q.z()[0], e0.z()),
          "Object 0 local coord follows its own toWorld");
    Check(Close(q.x()[1], e1.x()) && Close(q.y()[1], e1.y())
              && Close(q.z()[1], e1.z()),
          "Object 1 local coord follows its own toWorld");
    // The two objects must differ (else the mapping is silently global).
    Check(std::fabs(q.x()[0] - q.x()[1]) > 1e-3f,
          "Two transformed objects get different local coords");
}

// -----------------------------------------------------------------------
// 22. Null table: coordinates "local" with a null table degrades to Global.
// -----------------------------------------------------------------------
void
CheckNullTableLocal()
{
    ParamSet ps;
    AddStr(ps, "coordinates", "local");
    TextureMapping3D m = TextureMapping3D::FromParams(Transform(), ps, nullptr);
    Check(m.Kind() == Map3DKind::Global,
          "Local with a null table falls back to Global");

    // And it evaluates as global: Map(p) == texXform * p (identity here).
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = 7.f;
            dg.p.y()[i] = -3.f;
            dg.p.z()[i] = 2.f;
            dg.xformSlot[i] = 123u; // ignored once degraded to Global
        }
    Point3fP q = m.Map(dg);
    Check(Close(q.x()[0], 7.f) && Close(q.y()[0], -3.f) && Close(q.z()[0], 2.f),
          "Null-table Local evaluates as Global (ignores xformSlot)");
}

// -----------------------------------------------------------------------
// P3 consumers: uv test texture and checkerboard (2D + 3D).
// -----------------------------------------------------------------------

SpectrumWavelengthsP
MakeSW()
{
    SpectrumWavelengthsP sw;
    sw.Sample(FloatP(0.5f));
    return sw;
}

// -----------------------------------------------------------------------
// 23. UV test texture: r = fract(s), g = fract(t), b = 0, Smits-reconstructed.
// -----------------------------------------------------------------------
void
CheckUVTexture()
{
    UVTexture tex(TextureMapping2D::UV());
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = 1.25f + 0.05f * float(i);
            dg.uv_v[i] = 0.75f - 0.05f * float(i);
        }
    const SpectrumWavelengthsP sw = MakeSW();
    // Reconstruct the RGB by evaluating at the three Smits primary bins:
    // instead, compare against a ConstantColorTexture of the same fract color
    // lane-by-lane -- identical RGB => identical SPD.
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const float fr = dg.uv_u[i] - std::floor(dg.uv_u[i]);
            const float fg = dg.uv_v[i] - std::floor(dg.uv_v[i]);
            ConstantColorTexture ref(
                RGBColorP(FloatP(fr), FloatP(fg), FloatP(0.f)));
            DifferentialGeometryP one = MakeDG();
            one.uv_u = FloatP(dg.uv_u[i]);
            one.uv_v = FloatP(dg.uv_v[i]);
            if (!Close(tex.Evaluate(one, sw)[i], ref.Evaluate(one, sw)[i],
                       1e-4f))
                ok = false;
        }
    Check(ok, "UV texture SPD == Smits(fract(s), fract(t), 0) per lane");
}

// -----------------------------------------------------------------------
// 24. Checkerboard 2D float: parity (floor(s)+floor(t)) % 2 selects tex1/tex2.
// -----------------------------------------------------------------------
void
CheckCheckerboard2D()
{
    auto t1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.8f));
    auto t2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.2f));
    CheckerboardFloatTexture cb(TextureMapping2D::UV(),
                                TextureMapping3D::Global(Transform()), false,
                                t1, t2);
    DifferentialGeometryP dg = MakeDG();
    // Lane i: u in [i, i+1) region via integer part parity.
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = float(i) + 0.5f; // floor = i
            dg.uv_v[i] = 0.5f;            // floor = 0
        }
    FloatP v = cb.Evaluate(dg, MakeSW(), MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const bool first = ((int(i) + 0) % 2) == 0;
            const float want = first ? 0.8f : 0.2f;
            if (!Close(v[i], want))
                ok = false;
        }
    Check(ok, "Checkerboard 2D float: parity selects tex1/tex2");
}

// -----------------------------------------------------------------------
// 25. Checkerboard 3D float: exercises TextureMapping3D::Map (global). With
//     tex2world = Scale(2), floor(2p) drives the parity.
// -----------------------------------------------------------------------
void
CheckCheckerboard3D()
{
    auto t1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));
    auto t2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
    // coordinates "global" (default), tex2world = Scale(2,2,2).
    TextureMapping3D m3
        = TextureMapping3D::Global(Transform::scale(Vector3f(2.f, 2.f, 2.f)));
    CheckerboardFloatTexture cb(TextureMapping2D::UV(), m3, true, t1, t2);

    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = 0.3f;            // 2x -> 0.6, floor 0
            dg.p.y()[i] = 0.3f;            // floor 0
            dg.p.z()[i] = float(i) * 0.5f; // 2z = i, floor i
        }
    FloatP v = cb.Evaluate(dg, MakeSW(), MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const int ix = int(std::floor(0.6f)), iy = int(std::floor(0.6f));
            const int iz = int(std::floor(float(i))); // 2z
            const bool first = ((ix + iy + iz) % 2) == 0;
            const float want = first ? 1.f : 0.f;
            if (!Close(v[i], want))
                ok = false;
        }
    Check(ok, "Checkerboard 3D float: floor(texXform*p) parity selects tex");
}

// -----------------------------------------------------------------------
// 26. Checkerboard 3D local: two objects share one texture; the pattern
//     follows each object's own toWorld (exercises P1.5 through a consumer).
// -----------------------------------------------------------------------
void
CheckCheckerboard3DLocal()
{
    GeomXformTable table;
    table.Resize(2);
    const Transform W0 = Transform();
    const Transform W1 = Transform::translate(Vector3f(0.5f, 0.f, 0.f));
    table.Set(0, W0);
    table.Set(1, W1);

    ParamSet ps;
    AddStr(ps, "coordinates", "local");
    TextureMapping3D m3 = TextureMapping3D::FromParams(Transform(), ps, &table);

    auto t1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));
    auto t2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
    CheckerboardFloatTexture cb(TextureMapping2D::UV(), m3, true, t1, t2);

    // Same world point on both objects; object 1 is shifted by 0.5 in x, so
    // its local x differs -> different parity.
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = 0.75f;
            dg.p.y()[i] = 0.f;
            dg.p.z()[i] = 0.f;
        }
    dg.xformSlot[0] = 1u; // object 0: local x = 0.75 -> floor 0
    dg.xformSlot[1] = 2u; // object 1: local x = 0.25 -> floor 0 (same parity)
    FloatP v = cb.Evaluate(dg, MakeSW(), MaskP(true));
    // Both land in cell floor 0 here -> both tex1.
    Check(Close(v[0], 1.f) && Close(v[1], 1.f),
          "Checkerboard 3D local: both objects resolve via their own inv(L2W)");

    // Now a point where the two objects diverge in parity.
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i]
                = 1.25f; // obj0 local x=1.25 floor 1; obj1 local x=0.75 floor 0
        }
    FloatP v2 = cb.Evaluate(dg, MakeSW(), MaskP(true));
    Check(v2[0] != v2[1],
          "Checkerboard 3D local: transformed objects get different parity");
}

// -----------------------------------------------------------------------
// 27. Checkerboard color: constant-RGB sub-textures Smits-reconstruct; the
//     output must equal the selected sub-texture's SPD (not a raw scalar).
// -----------------------------------------------------------------------
void
CheckCheckerboardColor()
{
    auto red = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(1.f), FloatP(0.f), FloatP(0.f)));
    auto blue = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.f), FloatP(0.f), FloatP(1.f)));
    CheckerboardColorTexture cb(TextureMapping2D::UV(),
                                TextureMapping3D::Global(Transform()), false,
                                red, blue);
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = float(i) + 0.5f; // floor = i
            dg.uv_v[i] = 0.5f;            // floor = 0
        }
    const SpectrumWavelengthsP sw = MakeSW();
    SWCSpectrumP out = cb.Evaluate(dg, sw, MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const bool first = (int(i) % 2) == 0;
            DifferentialGeometryP one = MakeDG();
            one.uv_u = FloatP(dg.uv_u[i]);
            one.uv_v = FloatP(dg.uv_v[i]);
            const SWCSpectrumP want
                = first ? red->Evaluate(one, sw) : blue->Evaluate(one, sw);
            if (!Close(out[i], want[i], 1e-4f))
                ok = false;
        }
    Check(ok,
          "Checkerboard color: SPD equals the selected constant's Smits SPD");
}

// -----------------------------------------------------------------------
// Checkerboard negative coordinates.
// -----------------------------------------------------------------------
void
CheckCheckerboardNegative()
{
    auto t1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.8f));
    auto t2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.2f));

    // Negative uscale.
    {
        CheckerboardFloatTexture cb(TextureMapping2D::UV(-1.f, 1.f, 0.f, 0.f),
                                    TextureMapping3D::Global(Transform()),
                                    false, t1, t2);
        DifferentialGeometryP dg = MakeDG();
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                dg.uv_u[i] = float(i) - float(PACKET_WIDTH / 2) + 0.5f;
                dg.uv_v[i] = -1.5f;
            }
        FloatP v = cb.Evaluate(dg, MakeSW(), MaskP(true));
        bool ok = true;
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                const float s = -dg.uv_u[i];
                const float t = dg.uv_v[i];
                const int cell = int(std::floor(s)) + int(std::floor(t));
                const bool first = (cell & 1) == 0;
                const float want = first ? 0.8f : 0.2f;
                if (!Close(v[i], want))
                    ok = false;
            }
        Check(ok, "Checkerboard 2D negative uscale: signed-floor parity");
    }

    // A point spanning negative x/y/z under an identity texXform.
    {
        CheckerboardFloatTexture cb(TextureMapping2D::UV(),
                                    TextureMapping3D::Global(Transform()), true,
                                    t1, t2);
        DifferentialGeometryP dg = MakeDG();
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                dg.p.x()[i] = float(i) - float(PACKET_WIDTH / 2) + 0.5f;
                dg.p.y()[i] = -0.5f;
                dg.p.z()[i] = -1.5f;
            }
        FloatP v = cb.Evaluate(dg, MakeSW(), MaskP(true));
        bool ok = true;
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
            {
                const int cell = int(std::floor(dg.p.x()[i]))
                                 + int(std::floor(dg.p.y()[i]))
                                 + int(std::floor(dg.p.z()[i]));
                const bool first = (cell & 1) == 0;
                const float want = first ? 0.8f : 0.2f;
                if (!Close(v[i], want))
                    ok = false;
            }
        Check(ok, "Checkerboard 3D negative coords: signed-floor parity");
    }
}

// -----------------------------------------------------------------------
// 28. UVMask float: inner when (s,t) in [0,1]^2, outer otherwise.
// -----------------------------------------------------------------------
void
CheckUVMask()
{
    auto inner = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.9f));
    auto outer = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.1f));
    UVMaskFloatTexture um(TextureMapping2D::UV(), inner, outer);
    DifferentialGeometryP dg = MakeDG();
    // u,v straddle the unit square: below, inside, above.
    std::vector<float> us(PACKET_WIDTH);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            us[i] = -0.25f + float(i) * (1.5f / float(PACKET_WIDTH - 1));
            dg.uv_u[i] = us[i];
            dg.uv_v[i] = 0.5f; // always inside t
        }
    FloatP v = um.Evaluate(dg, MakeSW(), MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const bool in = us[i] >= 0.f && us[i] <= 1.f;
            const float want = in ? 0.9f : 0.1f;
            if (!Close(v[i], want))
                ok = false;
        }
    Check(ok, "UVMask: inner inside unit square, outer outside");

    // t out of range forces outer even when s is inside.
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = 0.5f;
            dg.uv_v[i] = (i % 2 == 0) ? -0.1f : 1.1f;
        }
    FloatP v2 = um.Evaluate(dg, MakeSW(), MaskP(true));
    bool ok2 = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(v2[i], 0.1f))
            ok2 = false;
    Check(ok2, "UVMask: t outside [0,1] selects outer");
}

// -----------------------------------------------------------------------
// 29. Dots float: scalar-reference selection match over a (s,t) grid.
// -----------------------------------------------------------------------
namespace
{
float
Noise2Scalar(float x, float y)
{
    return float(lux2::noise::Noise(FloatP(x), FloatP(y))[0]);
}
float
DotSelectScalar(float s, float t, float insideVal, float outsideVal)
{
    const float sCell = std::floor(s + .5f);
    const float tCell = std::floor(t + .5f);
    if (Noise2Scalar(sCell + .5f, tCell + .5f) > 0.f)
        {
            const float radius = .35f;
            const float maxShift = 0.5f - radius;
            const float sCenter
                = sCell + maxShift * Noise2Scalar(sCell + 1.5f, tCell + 2.8f);
            const float tCenter
                = tCell + maxShift * Noise2Scalar(sCell + 4.5f, tCell + 9.8f);
            const float ds = s - sCenter, dt = t - tCenter;
            if (ds * ds + dt * dt < radius * radius)
                return insideVal;
        }
    return outsideVal;
}
} // namespace

void
CheckDots()
{
    auto in = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));
    auto out = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
    DotsFloatTexture dots(TextureMapping2D::UV(), in, out);
    DifferentialGeometryP dg = MakeDG();
    // Sweep s,t across several cells so both dot and non-dot lanes appear.
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.uv_u[i] = -1.3f + float(i) * 0.21f;
            dg.uv_v[i] = 0.7f + float(i) * 0.17f;
        }
    FloatP v = dots.Evaluate(dg, MakeSW(), MaskP(true));
    bool ok = true;
    int insideCount = 0;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const float want
                = DotSelectScalar(dg.uv_u[i], dg.uv_v[i], 1.f, 0.f);
            if (!Close(v[i], want))
                ok = false;
            if (want > 0.5f)
                ++insideCount;
        }
    Check(ok, "Dots: per-lane selection matches scalar reference");
    // Sanity: the sweep should hit at least one dot and one non-dot.
    Check(insideCount > 0 && insideCount < int(PACKET_WIDTH),
          "Dots: grid hits both dot and background lanes");
}

// -----------------------------------------------------------------------
// 30. Brick float: scalar-reference bond selection for every bond.
//     Constant sub-textures (brick=1, mortar=0, mod=1) make Evaluate
//     return 1 on brick lanes and 0 on mortar lanes.
// -----------------------------------------------------------------------
namespace
{
struct BrickParams
{
    float w, h, d, m, run, offX, offY, offZ;
};
// Independent transcription of the bond test (returns true == brick).
bool
BrickBondScalar(const BrickParams &bp, MasonryBond bond, float wx, float wy,
                float wz)
{
    const float offs = 1e-3f + bp.m;
    // Herringbone/Basket override the brick dims (legacy constructor), and
    // mortar ratios are derived from the overridden dimensions.
    float w = bp.w, h = bp.h, d = bp.d;
    float proportion = 1.f, invproportion = 1.f;
    if (bond == MasonryBond::Herringbone || bond == MasonryBond::Basket)
        {
            proportion = std::floor(w / h);
            invproportion = 1.f / proportion;
            d = h = w;
        }
    const float px = (wx + offs) / w + bp.offX;
    const float py = (wy + offs) / d + bp.offY; // note y/depth
    const float pz = (wz + offs) / h + bp.offZ; // note z/height
    const float mortarW = bp.m / w, mortarH = bp.m / h, mortarD = bp.m / d;
    float ix, iy, iz, bx, by, bz;
    switch (bond)
        {
        case MasonryBond::Running:
            iz = std::floor(pz);
            bx = px + iz * bp.run;
            by = py - iz * bp.run;
            ix = std::floor(bx);
            iy = std::floor(by);
            bz = pz - iz;
            bx -= ix;
            by -= iy;
            return bz > mortarH && by > mortarD && bx > mortarW;
        case MasonryBond::Flemish:
        case MasonryBond::Ketting:
            {
                const int nWhole = (bond == MasonryBond::Flemish) ? 1 : 2;
                const float sub = float(nWhole + 0.5f);
                const float rsub = std::ceil(sub);
                iz = std::floor(pz);
                bx = (px + iz * bp.run) / sub;
                by = (py + iz * bp.run) / sub;
                ix = std::floor(bx);
                iy = std::floor(by);
                bx = (bx - ix) * sub;
                by = (by - iy) * sub;
                bz = (pz - iz) * sub;
                ix += std::floor(bx) / rsub;
                iy += std::floor(by) / rsub;
                bx -= std::floor(bx);
                by -= std::floor(by);
                return bz > mortarH && by > mortarD && bx > mortarW;
            }
        case MasonryBond::English:
            {
                iz = std::floor(pz);
                bx = px + iz * bp.run;
                by = py - iz * bp.run;
                ix = std::floor(bx);
                iy = std::floor(by);
                bz = pz - iz;
                const float divider
                    = std::floor(std::fmod(std::fabs(iz), 2.f)) + 1.f;
                bx = (divider * bx - std::floor(divider * bx)) / divider;
                by = (divider * by - std::floor(divider * by)) / divider;
                return bz > mortarH && by > mortarD && bx > mortarW;
            }
        case MasonryBond::Herringbone:
            {
                iy = std::floor(proportion * py);
                const float ppx = px + iy * invproportion;
                ix = std::floor(ppx);
                bx = 0.5f * ppx - std::floor(ppx * 0.5f);
                bx *= 2.f;
                by = proportion * py - std::floor(proportion * py);
                by *= invproportion;
                if (bx > 1.f + invproportion)
                    {
                        bx = proportion * (bx - 1.f);
                        iy -= std::floor(bx - 1.f);
                        bx -= std::floor(bx);
                        bx *= invproportion;
                        by = 1.f;
                    }
                else if (bx > 1.f)
                    {
                        bx = proportion * (bx - 1.f);
                        iy -= std::floor(bx - 1.f);
                        bx -= std::floor(bx);
                        bx *= invproportion;
                    }
                return by > mortarH && bx > mortarW;
            }
        case MasonryBond::Basket:
            {
                ix = std::floor(px);
                iy = std::floor(py);
                bx = px - ix;
                by = py - iy;
                ix += iy - 2.f * std::floor(0.5f * iy);
                const bool split = (ix - 2.f * std::floor(0.5f * ix)) < 1.f;
                if (split)
                    {
                        bx = std::fmod(bx, invproportion);
                        ix = std::floor(proportion * px) * invproportion;
                    }
                else
                    {
                        by = std::fmod(by, invproportion);
                        iy = std::floor(proportion * py) * invproportion;
                    }
                return by > mortarD && bx > mortarW;
            }
        }
    return true;
}
} // namespace

void
CheckBrickBonds()
{
    auto brick = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));
    auto mortar = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
    auto mod = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));

    // (run, offset) per bond, matching the factory's BondFromString.
    struct Case
    {
        MasonryBond bond;
        float run, offX, offY, offZ;
        const char *name;
    };
    const Case cases[] = {
        { MasonryBond::Running, 0.75f, 0.f, -0.5f, 0.f, "running" },
        { MasonryBond::Flemish, 0.75f, 0.f, 0.f, 0.f, "flemish" },
        { MasonryBond::English, 0.25f, 0.f, 0.f, 0.f, "english" },
        { MasonryBond::Herringbone, 0.75f, 0.f, 0.f, 0.f, "herringbone" },
        { MasonryBond::Basket, 0.75f, 0.f, 0.f, 0.f, "basket" },
        { MasonryBond::Ketting, 1.25f, 0.25f, -1.f, 0.f, "ketting" },
    };
    const BrickParams bp{ 0.3f, 0.1f, 0.15f, 0.01f, 0.f, 0.f, 0.f, 0.f };

    for (const Case &c : cases)
        {
            // The reference must see the same run/offset the texture received.
            BrickParams ref = bp;
            ref.run = c.run;
            ref.offX = c.offX;
            ref.offY = c.offY;
            ref.offZ = c.offZ;
            BrickFloatTexture b(TextureMapping3D::Global(Transform()), brick,
                                mortar, mod, bp.w, bp.h, bp.d, bp.m, c.run,
                                c.bond, c.offX, c.offY, c.offZ);
            DifferentialGeometryP dg = MakeDG();
            // Sweep world positions across a few brick cells.
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    dg.p.x()[i] = -0.2f + float(i) * 0.13f;
                    dg.p.y()[i] = 0.05f + float(i) * 0.09f;
                    dg.p.z()[i] = 0.02f + float(i) * 0.07f;
                }
            FloatP v = b.Evaluate(dg, MakeSW(), MaskP(true));
            bool ok = true;
            int brickCount = 0;
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    const bool isBrick = BrickBondScalar(
                        ref, c.bond, dg.p.x()[i], dg.p.y()[i], dg.p.z()[i]);
                    const float want = isBrick ? 1.f : 0.f;
                    if (!Close(v[i], want))
                        ok = false;
                    if (isBrick)
                        ++brickCount;
                }
            char msg[128];
            std::snprintf(msg, sizeof(msg),
                          "Brick bond '%s': selection matches scalar reference",
                          c.name);
            Check(ok, msg);
            // Every bond should produce a mix of brick and mortar lanes here.
            char msg2[128];
            std::snprintf(msg2, sizeof(msg2),
                          "Brick bond '%s': hits both brick and mortar",
                          c.name);
            Check(brickCount > 0 && brickCount < int(PACKET_WIDTH), msg2);
        }
}

// -----------------------------------------------------------------------
// 31. Brick color: SPD equals the selected constant's Smits SPD.
// -----------------------------------------------------------------------
void
CheckBrickColor()
{
    auto brick = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.8f), FloatP(0.2f), FloatP(0.1f)));
    auto mortar = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.5f), FloatP(0.5f), FloatP(0.5f)));
    auto mod = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(1.f), FloatP(1.f), FloatP(1.f)));
    BrickColorTexture b(TextureMapping3D::Global(Transform()), brick, mortar,
                        mod, 0.3f, 0.1f, 0.15f, 0.01f, 0.75f,
                        MasonryBond::Running, 0.f, -0.5f, 0.f);
    DifferentialGeometryP dg = MakeDG();
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg.p.x()[i] = -0.2f + float(i) * 0.13f;
            dg.p.y()[i] = 0.05f + float(i) * 0.09f;
            dg.p.z()[i] = 0.02f + float(i) * 0.07f;
        }
    const SpectrumWavelengthsP sw = MakeSW();
    SWCSpectrumP out = b.Evaluate(dg, sw, MaskP(true));
    // Compare against a scalar-reference brick/mortar pick of the constants.
    // Must match the run/offset handed to the texture above.
    const BrickParams bp{ 0.3f, 0.1f, 0.15f, 0.01f, 0.75f, 0.f, -0.5f, 0.f };
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const bool isBrick
                = BrickBondScalar(bp, MasonryBond::Running, dg.p.x()[i],
                                  dg.p.y()[i], dg.p.z()[i]);
            DifferentialGeometryP one = MakeDG();
            one.p = Point3fP(FloatP(dg.p.x()[i]), FloatP(dg.p.y()[i]),
                             FloatP(dg.p.z()[i]));
            // brick path multiplies tex1*tex3 in SPD space.
            const SWCSpectrumP want
                = isBrick ? brick->Evaluate(one, sw) * mod->Evaluate(one, sw)
                          : mortar->Evaluate(one, sw);
            if (!Close(out[i], want[i], 1e-4f))
                ok = false;
        }
    Check(ok, "Brick color: SPD equals selected constant's Smits SPD");
}

} // namespace

int
main()
{
    std::cout << "lux2 mapping_check (PACKET_WIDTH=" << PACKET_WIDTH << ")\n";

    CheckUVIdentity();
    CheckSphericalValues();
    CheckSphericalWrap();
    CheckCylindrical();
    CheckPlanar();
    CheckMapDuvFiniteDiff();
    CheckPoleOriginFinite();
    Check3DDirection();
    Check3DOptionsOrder();
    CheckGlobalNormal();
    CheckInactiveLanes();
    CheckScalarMatchesPacket();
    CheckUVWidthBitIdentity();
    CheckGetDuvChainRule();
    CheckTableAlignment();
    CheckIndexConvention();
    CheckNormalWords();
    CheckUniformPath();
    CheckIncoherentPacket();
    CheckBadSlots();
    CheckTwoObjectsLocal();
    CheckNullTableLocal();
    CheckUVTexture();
    CheckCheckerboard2D();
    CheckCheckerboard3D();
    CheckCheckerboard3DLocal();
    CheckCheckerboardColor();
    CheckCheckerboardNegative();
    CheckUVMask();
    CheckDots();
    CheckBrickBonds();
    CheckBrickColor();

    if (g_failures == 0)
        {
            std::cout << "lux2mappingcheck: ALL CHECKS PASSED\n";
            return 0;
        }
    std::cerr << "lux2mappingcheck: " << g_failures << " FAILURE(S)\n";
    return 1;
}
