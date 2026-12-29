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

// Heterogeneous volume verification:
//   1. Texture ranges: sampled values never leave the reported range.
//   2. GridField::Eval / densitygrid vs a scalar trilinear reference, in all
//      four wrap modes, including points outside [0,1).
//   3. Medium with a global majorant: a constant grid matches the analytic
//      transmittance; a linear ramp has an analytic optical depth.
//   4. Majorant grid converges to the global-majorant image (same mean
//      transmittance within Monte-Carlo error).
// Built and run as the lux2heterogeneouscheck target / ctest. When built with
// LUX2_MEDIUM_CAP_COUNTERS the majorant-violation counter must stay zero.

#include "core/lux2.h"
#include "core/dynload.h"
#include "core/paramset.h"
#include "core/rng.h"
#include "core/texture.h"
#include "core/texture_mapping.h"
#include "core/volumefield.h"
#include "core/math/ray.h"
#include "core/math/transform.h"
#include "media/heterogeneous.h"
#include "textures/densitygrid.h"
#include "textures/scale.h"

#include <cmath>
#include <cstdint>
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
Close(float a, float b, float eps = 1e-4f)
{
    const float d = std::fabs(a - b);
    const float m = std::max(1.f, std::max(std::fabs(a), std::fabs(b)));
    return d <= eps * m;
}

SpectrumWavelengthsP
MakeSW()
{
    SpectrumWavelengthsP sw;
    sw.FromWavelength(FloatP(550.f));
    return sw;
}

RayP
MakeRay(const Point3fP &o, const Vector3fP &d)
{
    return RayP(o, d, FloatP(0.f),
                FloatP(std::numeric_limits<float>::infinity()), FloatP(0.f));
}

// Instantiate the registered "densitygrid" float-texture plugin.
std::shared_ptr<FloatTexture> CreateDensityGrid(const PluginContext &ctx);

// ---------------------------------------------------------------------------
// 1. Texture ranges: sampled values stay inside Range().
// ---------------------------------------------------------------------------
void
CheckTextureRanges()
{
    std::cout << "[range] texture Range() bounds sampled values" << std::endl;
    const SpectrumWavelengthsP sw = MakeSW();
    std::mt19937 rng(0xC0FFEEu);
    std::uniform_real_distribution<float> U(-0.5f, 1.5f);

    // Constant float texture: degenerate range.
    {
        ConstantTexture<FloatP> t(FloatP(0.37f));
        const auto r = t.Range();
        Check(r.has_value() && Close(r->lo, 0.37f) && Close(r->hi, 0.37f),
              "ConstantTexture range is the constant");
        bool ok = true;
        for (int i = 0; i < 64; ++i)
            {
                DifferentialGeometryP dg;
                dg.xformSlot = UInt32P(0);
                dg.p = Point3fP(FloatP(U(rng)), FloatP(U(rng)), FloatP(U(rng)));
                const float v = t.Evaluate(dg, sw)[0];
                ok = ok && (v >= r->lo - 1e-6f) && (v <= r->hi + 1e-6f);
            }
        Check(ok, "ConstantTexture samples inside range");
    }

    // Constant color texture: Smits table min/max.
    {
        ConstantColorTexture t(RGBColorP(0.2f, 0.8f, 0.5f), true);
        const auto r = t.Range();
        Check(r.has_value() && r->lo <= r->hi,
              "ConstantColorTexture range ordered");
        bool ok = true;
        for (int i = 0; i < 64; ++i)
            {
                DifferentialGeometryP dg;
                dg.xformSlot = UInt32P(0);
                dg.p = Point3fP(FloatP(U(rng)), FloatP(U(rng)), FloatP(U(rng)));
                const float v = t.Evaluate(dg, sw)[0];
                ok = ok && (v >= r->lo - 1e-5f) && (v <= r->hi + 1e-5f);
            }
        Check(ok, "ConstantColorTexture samples inside range");
    }

    // Scale of two constants: exact product range.
    {
        auto a = std::make_shared<ConstantTexture<FloatP>>(FloatP(2.f));
        auto b = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.5f));
        ScaleTexture s(a, b);
        const auto r = s.Range();
        Check(r.has_value() && Close(r->lo, 1.f) && Close(r->hi, 1.f),
              "Scale(constant,constant) range is the product");
    }

    // Scale with a negative factor: interval product handles sign.
    {
        auto a = std::make_shared<ConstantTexture<FloatP>>(FloatP(-2.f));
        auto b = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.5f));
        ScaleTexture s(a, b);
        const auto r = s.Range();
        Check(r.has_value() && Close(r->lo, -1.f) && Close(r->hi, -1.f),
              "Scale(negative,constant) range handles sign");
    }
}

// ---------------------------------------------------------------------------
// 2. GridField::Eval vs a scalar trilinear reference, all wrap modes.
// ---------------------------------------------------------------------------
// Independent scalar model of the documented GridField::Eval semantics:
// unit box, trilinear with +1 neighbour clamped to the grid, wrap applied.
float
ScalarGrid(const std::vector<float> &d, int nx, int ny, int nz,
           GridField::WrapMode w, float u, float v, float t)
{
    auto axis = [&](float x, int n, int &i0, int &i1, float &f)
        {
            if (w == GridField::WRAP_CLAMP)
                x = std::clamp(x, 0.f, 1.f);
            const float q = x * float(n);
            int iv = int(std::floor(q));
            if (w == GridField::WRAP_CLAMP)
                iv = std::min(iv, n - 1);
            f = q - float(iv);
            if (w == GridField::WRAP_REPEAT)
                {
                    iv = ((iv % n) + n) % n;
                }
            i0 = std::clamp(iv, 0, n - 1);
            i1 = std::clamp(iv + 1, 0, n - 1);
        };
    int x0, x1, y0, y1, z0, z1;
    float fx, fy, fz;
    axis(u, nx, x0, x1, fx);
    axis(v, ny, y0, y1, fy);
    axis(t, nz, z0, z1, fz);

    auto at
        = [&](int x, int y, int z) { return d[size_t(z * ny + y) * nx + x]; };
    auto mix = [](float a, float b, float k) { return a + (b - a) * k; };
    float r = mix(mix(mix(at(x0, y0, z0), at(x1, y0, z0), fx),
                      mix(at(x0, y1, z0), at(x1, y1, z0), fx), fy),
                  mix(mix(at(x0, y0, z1), at(x1, y0, z1), fx),
                      mix(at(x0, y1, z1), at(x1, y1, z1), fx), fy),
                  fz);

    if (w == GridField::WRAP_BLACK || w == GridField::WRAP_WHITE)
        {
            const bool in = u >= 0.f && u < 1.f && v >= 0.f && v < 1.f
                            && t >= 0.f && t < 1.f;
            if (!in)
                r = (w == GridField::WRAP_WHITE) ? 1.f : 0.f;
        }
    return r;
}

void
CheckGridFieldEval()
{
    std::cout << "[grid] GridField::Eval vs scalar reference" << std::endl;
    const int nx = 5, ny = 4, nz = 3;
    std::vector<float> data(nx * ny * nz);
    std::mt19937 rng(0x1234u);
    std::uniform_real_distribution<float> U(0.f, 1.f);
    for (float &v : data)
        v = U(rng);

    const GridField::WrapMode modes[]
        = { GridField::WRAP_REPEAT, GridField::WRAP_BLACK,
            GridField::WRAP_WHITE, GridField::WRAP_CLAMP };
    const char *names[] = { "repeat", "black", "white", "clamp" };

    for (int mi = 0; mi < 4; ++mi)
        {
            GridField g(nx, ny, nz, data.data(),
                        BBox(Point3f(0.f), Point3f(1.f)), modes[mi]);
            std::uniform_real_distribution<float> P(-0.6f, 1.6f);
            // Fill a packet with random sample points, evaluate, compare per
            // lane.
            bool ok = true;
            const int kRounds = 200;
            for (int r = 0; r < kRounds; ++r)
                {
                    Point3fP p;
                    std::vector<float> us, vs, ts;
                    for (size_t l = 0; l < PACKET_WIDTH; ++l)
                        {
                            const float uu = P(rng), vv = P(rng), tt = P(rng);
                            us.push_back(uu);
                            vs.push_back(vv);
                            ts.push_back(tt);
                            p.x()[l] = uu;
                            p.y()[l] = vv;
                            p.z()[l] = tt;
                        }
                    const FloatP got = g.Eval(p, MaskP(true));
                    for (size_t l = 0; l < PACKET_WIDTH; ++l)
                        {
                            const float want
                                = ScalarGrid(data, nx, ny, nz, modes[mi], us[l],
                                             vs[l], ts[l]);
                            if (!Close(float(got[l]), want, 1e-5f))
                                ok = false;
                        }
                }
            char msg[128];
            snprintf(msg, sizeof(msg), "GridField::Eval matches reference (%s)",
                     names[mi]);
            Check(ok, msg);
        }

    // Range() widening for black/white wrap.
    {
        float lo = data[0], hi = data[0];
        for (float v : data)
            {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        // Build a densitygrid texture over each wrap and read Range(). Use a
        // fresh ParamSet per wrap: AddString does not override in place.
        auto rangeFor = [&](const std::string &w) -> std::optional<ValueRange>
            {
                ParamSet tp;
                tp.AddFloat("density", data.data(), nx * ny * nz);
                tp.AddInt("nx", &nx, 1);
                tp.AddInt("ny", &ny, 1);
                tp.AddInt("nz", &nz, 1);
                tp.AddString("wrap", &w, 1);
                PluginContext ctx;
                ctx.params = &tp;
                auto tex = CreateDensityGrid(ctx);
                return tex ? tex->Range() : std::nullopt;
            };
        {
            const auto r = rangeFor("black");
            Check(r.has_value() && r->lo <= std::min(lo, 0.f) + 1e-6f
                      && Close(r->hi, hi),
                  "densitygrid black range widens low to 0");
        }
        {
            const auto r = rangeFor("white");
            Check(r.has_value() && Close(r->lo, lo)
                      && r->hi >= std::max(hi, 1.f) - 1e-6f,
                  "densitygrid white range widens high to 1");
        }
    }
}

// Instantiate the registered "densitygrid" float-texture plugin.
std::shared_ptr<FloatTexture>
CreateDensityGrid(const PluginContext &ctx)
{
    auto &reg = DynamicLoader::registeredFloatTextures();
    auto it = reg.find("densitygrid");
    if (it == reg.end())
        return nullptr;
    return it->second(ctx);
}

// Build a densitygrid texture (unit box, given wrap) from a raw field.
std::shared_ptr<FloatTexture>
MakeGridTex(const std::vector<float> &data, int nx, int ny, int nz,
            const std::string &wrap)
{
    ParamSet tp;
    tp.AddFloat("density", data.data(), nx * ny * nz);
    tp.AddInt("nx", &nx, 1);
    tp.AddInt("ny", &ny, 1);
    tp.AddInt("nz", &nz, 1);
    tp.AddString("wrap", &wrap, 1);
    PluginContext ctx;
    ctx.params = &tp;
    return CreateDensityGrid(ctx);
}

// ---------------------------------------------------------------------------
// 3. Global majorant: constant grid matches analytic transmittance; a linear
//    ramp has an analytic optical depth.
// ---------------------------------------------------------------------------
void
CheckGlobalMajorantTransmittance()
{
    std::cout << "[medium] global majorant transmittance" << std::endl;
    const SpectrumWavelengthsP sw = MakeSW();
    const int n = 4;
    // Constant density field of value d.
    const float d = 0.8f;
    std::vector<float> ones(n * n * n, d);
    auto grid = MakeGridTex(ones, n, n, n, "black");

    const float ca = 0.3f, cs = 0.5f;
    auto sa = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(ca)), grid);
    auto ss = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(cs)), grid);
    const float sigBar = 1.001f * (ca + cs) * d; // max density at box interior
    HeterogeneousMedium med(sa, ss, nullptr, 0.f, sigBar);

    // Ray straight through the unit box along +z, fully inside [0,1].
    RNGP rng;
    rng.Seed(0xABCDULL);
    const RayP ray = MakeRay(Point3fP(FloatP(0.5f), FloatP(0.5f), FloatP(0.f)),
                             Vector3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f)));
    const float L = 1.f;
    const int kTrials = 40000;
    double sumT = 0.;
    for (int i = 0; i < kTrials; ++i)
        {
            const SWCSpectrumP T = med.Transmittance(
                sw, ray, FloatP(0.f), FloatP(L), rng, MaskP(true));
            for (size_t l = 0; l < PACKET_WIDTH; ++l)
                sumT += float(T[l]);
        }
    const double N = double(kTrials) * PACKET_WIDTH;
    const float exact = std::exp(-(ca + cs) * d * L);
    char msg[160];
    snprintf(msg, sizeof(msg),
             "constant grid T ~ e^{-st L} (got %.5f want %.5f)",
             float(sumT / N), exact);
    Check(std::fabs(float(sumT / N) - exact) < 4e-3f, msg);

    // Linear ramp along z: density = z/(n-1). The optical depth over [0,1] is
    // (ca+cs) * integral_0^1 g(z) dz where g is the trilinear profile. With
    // clamp wrap the last cell stays flat at 1, so the mean is above 1/2; use
    // the same scalar model as the field to get the exact reference.
    std::vector<float> ramp(n * n * n);
    for (int z = 0; z < n; ++z)
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                ramp[size_t(z * n + y) * n + x] = float(z) / float(n - 1);
    auto rgrid = MakeGridTex(ramp, n, n, n, "clamp");
    auto rsa = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(ca)), rgrid);
    auto rss = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(cs)), rgrid);
    // Max density is 1 at z=1 (clamp).
    HeterogeneousMedium rmed(rsa, rss, nullptr, 0.f, 1.001f * (ca + cs));
    RNGP rng2;
    rng2.Seed(0x9E37ULL);
    double sumR = 0.;
    for (int i = 0; i < kTrials; ++i)
        {
            const SWCSpectrumP T = rmed.Transmittance(
                sw, ray, FloatP(0.f), FloatP(L), rng2, MaskP(true));
            for (size_t l = 0; l < PACKET_WIDTH; ++l)
                sumR += float(T[l]);
        }
    // Numerically integrate the trilinear profile at x=y=0.5 (constant in x,y).
    double integ = 0.;
    const int kInt = 200000;
    for (int i = 0; i < kInt; ++i)
        {
            const float z = (float(i) + 0.5f) / float(kInt);
            integ += ScalarGrid(ramp, n, n, n, GridField::WRAP_CLAMP, 0.5f,
                                0.5f, z);
        }
    integ /= double(kInt);
    const float exactR = std::exp(-(ca + cs) * float(integ));
    snprintf(msg, sizeof(msg),
             "linear ramp T ~ e^{-(ca+cs)\\int g} (got %.5f want %.5f)",
             float(sumR / N), exactR);
    Check(std::fabs(float(sumR / N) - exactR) < 6e-3f, msg);
}

// ---------------------------------------------------------------------------
// 4. Majorant grid converges to the global-majorant mean transmittance.
// ---------------------------------------------------------------------------
void
CheckMajorantGridConvergence()
{
    std::cout << "[medium] majorant grid ~ global majorant" << std::endl;
    const SpectrumWavelengthsP sw = MakeSW();
    const int n = 8;
    std::vector<float> data(n * n * n);
    std::mt19937 rng(0x5A17u);
    std::uniform_real_distribution<float> U(0.f, 1.f);
    for (float &v : data)
        v = U(rng);
    const float gmax = *std::max_element(data.begin(), data.end());

    const float ca = 0.4f, cs = 0.6f;
    auto grid = MakeGridTex(data, n, n, n, "clamp");
    auto sa = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(ca)), grid);
    auto ss = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(cs)), grid);
    const float sigBarGlobal = 1.001f * (ca + cs) * gmax;

    // Global-majorant medium.
    HeterogeneousMedium global(sa, ss, nullptr, 0.f, sigBarGlobal);

    // Same medium with a cell majorant grid attached.
    HeterogeneousMedium gridded(sa, ss, nullptr, 0.f, sigBarGlobal);
    MajorantGrid mg;
    // Rebuild the field to extract a grid; reuse via the texture's grid.
    const GridField *gf = nullptr;
    const Transform *w2t = nullptr;
    bool got = GetDensityGrid(grid, &gf, &w2t);
    Check(got && gf && w2t, "GetDensityGrid exposes field + transform");
    if (got)
        {
            gf->BuildMajorantGrid(mg, 16);
            gridded.SetMajorantGrid(mg, *w2t, ca + cs);
        }

    // Average transmittance over a fan of rays crossing the box.
    auto meanT = [&](HeterogeneousMedium &m)
        {
            RNGP r;
            r.Seed(0xBEEF01ULL);
            std::normal_distribution<float> Nz(0.f, 0.3f);
            const int kTrials = 20000;
            double sum = 0.;
            for (int i = 0; i < kTrials; ++i)
                {
                    // Random origin on the z=0 plane near the box, direction +z
                    // with slight jitter.
                    const float ox = U(rng) * 0.9f + 0.05f;
                    const float oy = U(rng) * 0.9f + 0.05f;
                    const Vector3fP dir(FloatP(Nz(rng) * 0.f), FloatP(0.f),
                                        FloatP(1.f));
                    const RayP ray = MakeRay(
                        Point3fP(FloatP(ox), FloatP(oy), FloatP(0.f)), dir);
                    const SWCSpectrumP T = m.Transmittance(
                        sw, ray, FloatP(0.f), FloatP(1.f), r, MaskP(true));
                    for (size_t l = 0; l < PACKET_WIDTH; ++l)
                        sum += float(T[l]);
                }
            return sum / (double(kTrials) * PACKET_WIDTH);
        };
    const double tGlobal = meanT(global);
    const double tGrid = meanT(gridded);
    char msg[160];
    snprintf(msg, sizeof(msg),
             "majorant grid mean T ~ global mean T (%.5f vs %.5f)",
             float(tGlobal), float(tGrid));
    Check(std::fabs(tGlobal - tGrid) < 8e-3, msg);

#ifdef LUX2_MEDIUM_CAP_COUNTERS
    Check(TrackedMedium::g_trackMajorantViolations == 0,
          "zero majorant violations (grid + global)");
#endif
}

// ---------------------------------------------------------------------------
// 5. Factory: heterogeneous medium builds a majorant grid for a
//    constant-times-densitygrid pair and stays conservative.
// ---------------------------------------------------------------------------
void
CheckFactoryGrid()
{
    std::cout << "[factory] heterogeneous factory + cap counters" << std::endl;
    const SpectrumWavelengthsP sw = MakeSW();
    const int n = 6;
    std::vector<float> data(n * n * n);
    std::mt19937 rng(0x77Au);
    std::uniform_real_distribution<float> U(0.f, 1.f);
    for (float &v : data)
        v = U(rng);

    // Register the densitygrid + heterogeneous plugins are already linked into
    // liblux2; build via the medium factory with named float textures.
    auto gridTex = MakeGridTex(data, n, n, n, "clamp");
    const float gmax = *std::max_element(data.begin(), data.end());

    std::map<std::string, std::shared_ptr<FloatTexture>> fTex;
    // sigma_a = 0.4 * grid, sigma_s = 0.6 * grid, via scale textures.
    auto saTex = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(0.4f)), gridTex);
    auto ssTex = std::make_shared<ScaleTexture>(
        std::make_shared<ConstantTexture<FloatP>>(FloatP(0.6f)), gridTex);
    fTex["sa"] = saTex;
    fTex["ss"] = ssTex;

    ParamSet params;
    params.AddTexture("sigma_a", "sa");
    params.AddTexture("sigma_s", "ss");

    PluginContext ctx;
    ctx.params = &params;
    // ColorTexture and FloatTexture are both Texture<FloatP>, one table serves.
    ctx.floatTextures = &fTex;
    ctx.colorTextures = &fTex;
    auto med = HeterogeneousMedium::CreateMedium(ctx);
    Check(med != nullptr, "factory builds a heterogeneous medium");
    if (!med)
        return;

    // Exercise transmittance so the (possibly gridded) walk runs.
    RNGP r;
    r.Seed(0xC0FFEEULL);
    double sum = 0.;
    const int kTrials = 15000;
    for (int i = 0; i < kTrials; ++i)
        {
            const float ox = U(rng) * 0.9f + 0.05f;
            const float oy = U(rng) * 0.9f + 0.05f;
            const RayP ray
                = MakeRay(Point3fP(FloatP(ox), FloatP(oy), FloatP(0.f)),
                          Vector3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f)));
            const SWCSpectrumP T = med->Transmittance(
                sw, ray, FloatP(0.f), FloatP(1.f), r, MaskP(true));
            for (size_t l = 0; l < PACKET_WIDTH; ++l)
                sum += float(T[l]);
        }
    const double meanT = sum / (double(kTrials) * PACKET_WIDTH);
    // Mean density ~0.5, so tau ~ (0.4+0.6)*0.5 = 0.5, T ~ e^-0.5 ~ 0.607.
    char msg[160];
    snprintf(msg, sizeof(msg), "factory medium mean T in plausible band (%.4f)",
             float(meanT));
    Check(meanT > 0.3 && meanT < 0.9, msg);

#ifdef LUX2_MEDIUM_CAP_COUNTERS
    Check(TrackedMedium::g_trackMajorantViolations == 0,
          "factory medium: zero majorant violations");
#endif
}

} // namespace

int
main()
{
    std::cout << "== lux2heterogeneouscheck (PACKET_WIDTH=" << PACKET_WIDTH
              << ") ==" << std::endl;

    CheckTextureRanges();
    CheckGridFieldEval();
    CheckGlobalMajorantTransmittance();
    CheckMajorantGridConvergence();
    CheckFactoryGrid();

#ifdef LUX2_MEDIUM_CAP_COUNTERS
    // The violation counter is the hard invariant across every check above.
    if (TrackedMedium::g_trackMajorantViolations != 0)
        {
            std::cerr << "  FAIL: majorant violations = "
                      << TrackedMedium::g_trackMajorantViolations << std::endl;
            ++g_failures;
        }
#endif

    if (g_failures == 0)
        {
            std::cout << "ALL HETEROGENEOUS CHECKS PASSED" << std::endl;
            return 0;
        }
    std::cerr << g_failures << " HETEROGENEOUS CHECK(S) FAILED" << std::endl;
    return 1;
}
