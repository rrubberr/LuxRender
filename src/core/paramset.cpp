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

// Table driven reimplementation of paramset.cpp.

#include "core/paramset.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

namespace lux2
{

    // ---------------------------------------------------------------------------
    // LookupType
    // ---------------------------------------------------------------------------
    bool LookupType(const char *token, ParamType *type, std::string &name)
    {
        *type = PARAM_TYPE_INT; // dummy init
        const char *strp = token;
        while (*strp && std::isspace(static_cast<unsigned char>(*strp)))
            ++strp;
        if (!*strp)
        {
            LOG(LUX_ERROR, LUX_SYNTAX) << "Parameter '" << token << "' doesn't have a type declaration?!";
            name = token;
            return false;
        }

#define TRY_DECODING_TYPE(keyword, mask)              \
    if (strncmp(keyword, strp, strlen(keyword)) == 0) \
    {                                                 \
        *type = mask;                                 \
        strp += strlen(keyword);                      \
    }
        TRY_DECODING_TYPE("float", PARAM_TYPE_FLOAT)
        else TRY_DECODING_TYPE("integer", PARAM_TYPE_INT) else TRY_DECODING_TYPE("bool", PARAM_TYPE_BOOL) else TRY_DECODING_TYPE("point", PARAM_TYPE_POINT) else TRY_DECODING_TYPE("vector", PARAM_TYPE_VECTOR) else TRY_DECODING_TYPE("normal", PARAM_TYPE_NORMAL) else TRY_DECODING_TYPE("string", PARAM_TYPE_STRING) else TRY_DECODING_TYPE("texture", PARAM_TYPE_TEXTURE) else TRY_DECODING_TYPE("color", PARAM_TYPE_COLOR) else
        {
            LOG(LUX_ERROR, LUX_SYNTAX) << "Unable to decode type for token '" << token << "'";
            name = token;
            return false;
        }
#undef TRY_DECODING_TYPE

        while (*strp && std::isspace(static_cast<unsigned char>(*strp)))
            ++strp;
        name = strp;
        return true;
    }

    // ---------------------------------------------------------------------------
    // Helpers to avoid duplication
    // ---------------------------------------------------------------------------
    template <class T>
    static bool EraseItem(std::vector<ParamSetItem<T> *> &v, const std::string &name)
    {
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i]->name == name)
            {
                delete v[i];
                v.erase(v.begin() + i);
                return true;
            }
        return false;
    }

    template <class T>
    static ParamSetItem<T> *FindItem(std::vector<ParamSetItem<T> *> &v, const std::string &name)
    {
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i]->name == name)
                return v[i];
        return nullptr;
    }

    template <class T>
    static const ParamSetItem<T> *FindItemConst(const std::vector<ParamSetItem<T> *> &v,
                                                const std::string &name)
    {
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i]->name == name)
                return v[i];
        return nullptr;
    }

    // ---------------------------------------------------------------------------
    // ParamSet methods
    // ---------------------------------------------------------------------------

    // Add methods.
    void ParamSet::AddFloat(const std::string &name, const float *v, std::uint32_t n)
    {
        floats.push_back(new ParamSetItem<float>(name, v, n));
    }
    void ParamSet::AddInt(const std::string &name, const int *v, std::uint32_t n)
    {
        ints.push_back(new ParamSetItem<int>(name, v, n));
    }
    void ParamSet::AddBool(const std::string &name, const bool *v, std::uint32_t n)
    {
        bools.push_back(new ParamSetItem<bool>(name, v, n));
    }
    void ParamSet::AddPoint(const std::string &name, const Point3f *v, std::uint32_t n)
    {
        points.push_back(new ParamSetItem<Point3f>(name, v, n));
    }
    void ParamSet::AddVector(const std::string &name, const Vector3f *v, std::uint32_t n)
    {
        vectors.push_back(new ParamSetItem<Vector3f>(name, v, n));
    }
    void ParamSet::AddNormal(const std::string &name, const Normal3f *v, std::uint32_t n)
    {
        normals.push_back(new ParamSetItem<Normal3f>(name, v, n));
    }
    void ParamSet::AddRGBColor(const std::string &name, const RGBColor *v, std::uint32_t n)
    {
        spectra.push_back(new ParamSetItem<RGBColor>(name, v, n));
    }
    void ParamSet::AddString(const std::string &name, const std::string *v, std::uint32_t n)
    {
        strings.push_back(new ParamSetItem<std::string>(name, v, n));
    }
    void ParamSet::AddTexture(const std::string &name, const std::string &value)
    {
        textures.push_back(new ParamSetItem<std::string>(name, &value, 1));
    }

    // ---------------------------------------------------------------------------
    // Legacy rule table
    // ---------------------------------------------------------------------------
    namespace
    {
        enum RuleKind
        {
            KIND_INT,
            KIND_BOOL,
            KIND_FLOAT,
            KIND_POINT,
            KIND_VECTOR,
            KIND_NORMAL,
            KIND_RGB,
            KIND_STRING,
            KIND_TEXTURE
        };

        // How an untyped legacy parameter derives its element count.
        enum CountSpec
        {
            COUNT_1,   // single element
            COUNT_4,   // fixed 4 (cropwindow, screenwindow)
            COUNT_PW,      // 4 * nu * nv
            COUNT_DENSITY, // nx * ny * nz
            COUNT_STUV,    // 2 * nvertices
            COUNT_UKNOTS,  // nu + uorder
            COUNT_VKNOTS,  // nv + vorder
            COUNT_N,       // nvertices
            COUNT_P        // nurbs: nu * nv, otherwise nvertices
        };

        struct Rule
        {
            const char *name;
            RuleKind kind;
            CountSpec spec;
            const char *plugin; // nullptr = matches any plugin name
        };

        struct RuleNameLess
        {
            bool operator()(const Rule &r, const char *n) const { return std::strcmp(r.name, n) < 0; }
            bool operator()(const char *n, const Rule &r) const { return std::strcmp(n, r.name) < 0; }
        };

        const Rule legacyRules[] = {
            {"B", KIND_FLOAT, COUNT_1, nullptr},
            {"C", KIND_FLOAT, COUNT_1, nullptr},
            {"Ka", KIND_TEXTURE, COUNT_1, nullptr},
            {"Kd", KIND_TEXTURE, COUNT_1, nullptr},
            {"Kr", KIND_TEXTURE, COUNT_1, nullptr},
            {"Ks", KIND_TEXTURE, COUNT_1, nullptr},
            {"Ks1", KIND_TEXTURE, COUNT_1, nullptr},
            {"Ks2", KIND_TEXTURE, COUNT_1, nullptr},
            {"Ks3", KIND_TEXTURE, COUNT_1, nullptr},
            {"Kt", KIND_TEXTURE, COUNT_1, nullptr},
            {"L", KIND_TEXTURE, COUNT_1, nullptr},
            {"L", KIND_RGB, COUNT_1, nullptr},
            {"Le", KIND_RGB, COUNT_1, nullptr},
            {"M1", KIND_TEXTURE, COUNT_1, nullptr},
            {"M2", KIND_TEXTURE, COUNT_1, nullptr},
            {"M3", KIND_TEXTURE, COUNT_1, nullptr},
            {"N", KIND_NORMAL, COUNT_N, nullptr},
            {"P", KIND_POINT, COUNT_P, nullptr},
            {"Pw", KIND_FLOAT, COUNT_PW, nullptr},
            {"Pz", KIND_FLOAT, COUNT_P, nullptr},
            {"R1", KIND_TEXTURE, COUNT_1, nullptr},
            {"R2", KIND_TEXTURE, COUNT_1, nullptr},
            {"R3", KIND_TEXTURE, COUNT_1, nullptr},
            {"a", KIND_FLOAT, COUNT_1, nullptr},
            {"aamode", KIND_STRING, COUNT_1, nullptr},
            {"abberation_amount", KIND_FLOAT, COUNT_1, nullptr},
            {"abberation_enabled", KIND_BOOL, COUNT_1, nullptr},
            {"acceltype", KIND_STRING, COUNT_1, nullptr},
            {"aconst", KIND_FLOAT, COUNT_1, nullptr},
            {"alpha", KIND_FLOAT, COUNT_1, nullptr},
            {"amount", KIND_TEXTURE, COUNT_1, nullptr},
            {"aperture", KIND_FLOAT, COUNT_1, nullptr},
            {"aperture_diameter", KIND_FLOAT, COUNT_1, nullptr},
            {"architectural", KIND_BOOL, COUNT_1, nullptr},
            {"autofocus", KIND_BOOL, COUNT_1, nullptr},
            {"b", KIND_FLOAT, COUNT_1, nullptr},
            {"baseflatness", KIND_FLOAT, COUNT_1, nullptr},
            {"basematerial", KIND_STRING, COUNT_1, nullptr},
            {"basesampler", KIND_STRING, COUNT_1, nullptr},
            {"bconst", KIND_FLOAT, COUNT_1, nullptr},
            {"blades", KIND_INT, COUNT_1, nullptr},
            {"bloom_enabled", KIND_BOOL, COUNT_1, nullptr},
            {"bloom_radius", KIND_FLOAT, COUNT_1, nullptr},
            {"bloom_weight", KIND_FLOAT, COUNT_1, nullptr},
            {"brickdepth", KIND_FLOAT, COUNT_1, nullptr},
            {"brickheight", KIND_FLOAT, COUNT_1, nullptr},
            {"bricktex", KIND_TEXTURE, COUNT_1, nullptr},
            {"brickwidth", KIND_FLOAT, COUNT_1, nullptr},
            {"bright", KIND_FLOAT, COUNT_1, nullptr},
            {"bumpmap", KIND_TEXTURE, COUNT_1, nullptr},
            {"bumpmapsampledistance", KIND_FLOAT, COUNT_1, nullptr},
            {"burn", KIND_FLOAT, COUNT_1, nullptr},
            {"cameraresponse", KIND_STRING, COUNT_1, nullptr},
            {"cauchyb", KIND_TEXTURE, COUNT_1, nullptr},
            {"causticphotons", KIND_INT, COUNT_1, nullptr},
            {"cconst", KIND_FLOAT, COUNT_1, nullptr},
            {"chainlength", KIND_INT, COUNT_1, nullptr},
            {"channel", KIND_STRING, COUNT_1, nullptr},
            {"coltype", KIND_INT, COUNT_1, nullptr},
            {"compo_key_color", KIND_RGB, COUNT_1, nullptr},
            {"compo_override_alpha", KIND_BOOL, COUNT_1, nullptr},
            {"compo_override_alpha_value", KIND_FLOAT, COUNT_1, nullptr},
            {"compo_use_key", KIND_BOOL, COUNT_1, nullptr},
            {"compo_visible_emission", KIND_BOOL, COUNT_1, nullptr},
            {"compo_visible_indirect_emission", KIND_BOOL, COUNT_1, nullptr},
            {"compo_visible_indirect_material", KIND_BOOL, COUNT_1, nullptr},
            {"compo_visible_material", KIND_BOOL, COUNT_1, nullptr},
            {"coneangle", KIND_FLOAT, COUNT_1, nullptr},
            {"conedeltaangle", KIND_FLOAT, COUNT_1, nullptr},
            {"configfile", KIND_STRING, COUNT_1, nullptr},
            {"contrast", KIND_FLOAT, COUNT_1, nullptr},
            {"contrast_ywa", KIND_FLOAT, COUNT_1, nullptr},
            {"coordinates", KIND_STRING, COUNT_1, nullptr},
            {"cropwindow", KIND_FLOAT, COUNT_4, nullptr},
            {"d", KIND_TEXTURE, COUNT_1, nullptr},
            {"dbg_enabledirect", KIND_BOOL, COUNT_1, nullptr},
            {"dbg_enableindircaustic", KIND_BOOL, COUNT_1, nullptr},
            {"dbg_enableindirdiffuse", KIND_BOOL, COUNT_1, nullptr},
            {"dbg_enableindirspecular", KIND_BOOL, COUNT_1, nullptr},
            {"dbg_enableradiancemap", KIND_BOOL, COUNT_1, nullptr},
            {"dconst", KIND_FLOAT, COUNT_1, nullptr},
            {"debug", KIND_BOOL, COUNT_1, nullptr},
            {"density", KIND_FLOAT, COUNT_DENSITY, nullptr},
            {"diffusereflectdepth", KIND_INT, COUNT_1, nullptr},
            {"diffusereflectreject", KIND_BOOL, COUNT_1, nullptr},
            {"diffusereflectreject_threshold", KIND_FLOAT, COUNT_1, nullptr},
            {"diffusereflectsamples", KIND_INT, COUNT_1, nullptr},
            {"diffuserefractdepth", KIND_INT, COUNT_1, nullptr},
            {"diffuserefractreject", KIND_BOOL, COUNT_1, nullptr},
            {"diffuserefractreject_threshold", KIND_FLOAT, COUNT_1, nullptr},
            {"diffuserefractsamples", KIND_INT, COUNT_1, nullptr},
            {"dimension", KIND_INT, COUNT_1, nullptr},
            {"directdiffuse", KIND_BOOL, COUNT_1, nullptr},
            {"directglossy", KIND_BOOL, COUNT_1, nullptr},
            {"directphotons", KIND_INT, COUNT_1, nullptr},
            {"directsampleall", KIND_BOOL, COUNT_1, nullptr},
            {"directsamples", KIND_INT, COUNT_1, nullptr},
            {"discardmipmaps", KIND_INT, COUNT_1, nullptr},
            {"displacementmap", KIND_STRING, COUNT_1, nullptr},
            {"displayinterval", KIND_INT, COUNT_1, nullptr},
            {"distamount", KIND_FLOAT, COUNT_1, nullptr},
            {"distancethreshold", KIND_FLOAT, COUNT_1, nullptr},
            {"distmetric", KIND_STRING, COUNT_1, nullptr},
            {"distribution", KIND_STRING, COUNT_1, nullptr},
            {"dmnormalsmooth", KIND_BOOL, COUNT_1, nullptr},
            {"dmoffset", KIND_FLOAT, COUNT_1, nullptr},
            {"dmscale", KIND_FLOAT, COUNT_1, nullptr},
            {"dmsharpboundary", KIND_BOOL, COUNT_1, nullptr},
            {"econst", KIND_FLOAT, COUNT_1, nullptr},
            {"efficacy", KIND_FLOAT, COUNT_1, nullptr},
            {"emptybonus", KIND_FLOAT, COUNT_1, nullptr},
            {"end", KIND_FLOAT, COUNT_1, nullptr},
            {"endtransform", KIND_STRING, COUNT_1, nullptr},
            {"energy", KIND_FLOAT, COUNT_1, nullptr},
            {"exposure", KIND_FLOAT, COUNT_1, nullptr},
            {"eyedepth", KIND_INT, COUNT_1, nullptr},
            {"eyerrthreshold", KIND_FLOAT, COUNT_1, nullptr},
            {"filename", KIND_STRING, COUNT_1, nullptr},
            {"film", KIND_TEXTURE, COUNT_1, nullptr},
            {"filmdiag", KIND_FLOAT, COUNT_1, nullptr},
            {"filmdistance", KIND_FLOAT, COUNT_1, nullptr},
            {"filmindex", KIND_TEXTURE, COUNT_1, nullptr},
            {"filterquality", KIND_FLOAT, COUNT_1, nullptr},
            {"filtertype", KIND_STRING, COUNT_1, nullptr},
            {"finalgather", KIND_BOOL, COUNT_1, nullptr},
            {"finalgathersamples", KIND_INT, COUNT_1, nullptr},
            {"flipxy", KIND_BOOL, COUNT_1, nullptr},
            {"flipz", KIND_BOOL, COUNT_1, nullptr},
            {"flmwriteinterval", KIND_INT, COUNT_1, nullptr},
            {"focaldistance", KIND_FLOAT, COUNT_1, nullptr},
            {"fov", KIND_FLOAT, COUNT_1, nullptr},
            {"frameaspectratio", KIND_FLOAT, COUNT_1, nullptr},
            {"freq", KIND_FLOAT, COUNT_1, nullptr},
            {"from", KIND_POINT, COUNT_1, nullptr},
            {"fstop", KIND_FLOAT, COUNT_1, nullptr},
            {"fullsweepthreshold", KIND_FLOAT, COUNT_1, nullptr},
            {"g", KIND_FLOAT, COUNT_1, nullptr},
            {"gain", KIND_FLOAT, COUNT_1, nullptr},
            {"gamma", KIND_FLOAT, COUNT_1, nullptr},
            {"gatherangle", KIND_FLOAT, COUNT_1, nullptr},
            {"glare_amount", KIND_FLOAT, COUNT_1, nullptr},
            {"glare_blades", KIND_INT, COUNT_1, nullptr},
            {"glare_enabled", KIND_BOOL, COUNT_1, nullptr},
            {"glare_radius", KIND_FLOAT, COUNT_1, nullptr},
            {"glare_threshold", KIND_FLOAT, COUNT_1, nullptr},
            {"glarelashesfilename", KIND_STRING, COUNT_1, nullptr},
            {"glarepupilfilename", KIND_STRING, COUNT_1, nullptr},
            {"glossyreflectdepth", KIND_INT, COUNT_1, nullptr},
            {"glossyreflectreject", KIND_BOOL, COUNT_1, nullptr},
            {"glossyreflectreject_threshold", KIND_FLOAT, COUNT_1, nullptr},
            {"glossyreflectsamples", KIND_INT, COUNT_1, nullptr},
            {"glossyrefractdepth", KIND_INT, COUNT_1, nullptr},
            {"glossyrefractreject", KIND_BOOL, COUNT_1, nullptr},
            {"glossyrefractreject_threshold", KIND_FLOAT, COUNT_1, nullptr},
            {"glossyrefractsamples", KIND_INT, COUNT_1, nullptr},
            {"h", KIND_FLOAT, COUNT_1, nullptr},
            {"haltspp", KIND_INT, COUNT_1, nullptr},
            {"height", KIND_FLOAT, COUNT_1, nullptr},
            {"hither", KIND_FLOAT, COUNT_1, nullptr},
            {"iesname", KIND_STRING, COUNT_1, nullptr},
            {"includeenvironment", KIND_BOOL, COUNT_1, nullptr},
            {"index", KIND_TEXTURE, COUNT_1, nullptr},
            {"indices", KIND_INT, COUNT_N, nullptr},
            {"indirectdiffuse", KIND_BOOL, COUNT_1, nullptr},
            {"indirectglossy", KIND_BOOL, COUNT_1, nullptr},
            {"indirectphotons", KIND_INT, COUNT_1, nullptr},
            {"indirectsampleall", KIND_BOOL, COUNT_1, nullptr},
            {"indirectsamples", KIND_INT, COUNT_1, nullptr},
            {"innerradius", KIND_FLOAT, COUNT_1, nullptr},
            {"inside", KIND_TEXTURE, COUNT_1, nullptr},
            {"intersectcost", KIND_INT, COUNT_1, nullptr},
            {"lacu", KIND_FLOAT, COUNT_1, nullptr},
            {"largemutationprob", KIND_FLOAT, COUNT_1, nullptr},
            {"ldr_clamp_method", KIND_STRING, COUNT_1, nullptr},
            {"lensradius", KIND_FLOAT, COUNT_1, nullptr},
            {"lightdepth", KIND_INT, COUNT_1, nullptr},
            {"lightrrthreshold", KIND_FLOAT, COUNT_1, nullptr},
            {"linear_exposure", KIND_FLOAT, COUNT_1, nullptr},
            {"linear_fstop", KIND_FLOAT, COUNT_1, nullptr},
            {"linear_gamma", KIND_FLOAT, COUNT_1, nullptr},
            {"linear_sensitivity", KIND_FLOAT, COUNT_1, nullptr},
            {"majorradius", KIND_FLOAT, COUNT_1, nullptr},
            {"mapname", KIND_STRING, COUNT_1, nullptr},
            {"mapping", KIND_STRING, COUNT_1, nullptr},
            {"maxY", KIND_FLOAT, COUNT_1, nullptr},
            {"maxanisotropy", KIND_FLOAT, COUNT_1, nullptr},
            {"maxconsecrejects", KIND_INT, COUNT_1, nullptr},
            {"maxdepth", KIND_INT, COUNT_1, nullptr},
            {"maxphotondepth", KIND_INT, COUNT_1, nullptr},
            {"maxphotondist", KIND_FLOAT, COUNT_1, nullptr},
            {"maxprims", KIND_INT, COUNT_1, nullptr},
            {"maxprimsperleaf", KIND_INT, COUNT_1, nullptr},
            {"micromutationprob", KIND_FLOAT, COUNT_1, nullptr},
            {"mindist", KIND_FLOAT, COUNT_1, nullptr},
            {"minkovsky_exp", KIND_FLOAT, COUNT_1, nullptr},
            {"minorradius", KIND_FLOAT, COUNT_1, nullptr},
            {"mortarsize", KIND_FLOAT, COUNT_1, nullptr},
            {"mortartex", KIND_TEXTURE, COUNT_1, nullptr},
            {"mutationrange", KIND_FLOAT, COUNT_1, nullptr},
            {"nabla", KIND_FLOAT, COUNT_1, nullptr},
            {"name", KIND_STRING, COUNT_1, nullptr},
            {"namedmaterial1", KIND_STRING, COUNT_1, nullptr},
            {"namedmaterial2", KIND_STRING, COUNT_1, nullptr},
            {"nlevels", KIND_INT, COUNT_1, nullptr},
            {"nlights", KIND_INT, COUNT_1, nullptr},
            {"noisebasis", KIND_STRING, COUNT_1, nullptr},
            {"noisebasis2", KIND_STRING, COUNT_1, nullptr},
            {"noisedepth", KIND_INT, COUNT_1, nullptr},
            {"noiseoffset", KIND_FLOAT, COUNT_1, nullptr},
            {"noisescale", KIND_FLOAT, COUNT_1, nullptr},
            {"noisesize", KIND_FLOAT, COUNT_1, nullptr},
            {"noisetype", KIND_STRING, COUNT_1, nullptr},
            {"nphotonused", KIND_INT, COUNT_1, nullptr},
            {"nsamples", KIND_INT, COUNT_1, nullptr},
            {"nsets", KIND_INT, COUNT_1, nullptr},
            {"nsubdivlevels", KIND_INT, COUNT_1, nullptr},
            {"nu", KIND_INT, COUNT_1, nullptr},
            {"nv", KIND_INT, COUNT_1, nullptr},
            {"nx", KIND_INT, COUNT_1, nullptr},
            {"ny", KIND_INT, COUNT_1, nullptr},
            {"nz", KIND_INT, COUNT_1, nullptr},
            {"octaves", KIND_INT, COUNT_1, nullptr},
            {"octs", KIND_FLOAT, COUNT_1, nullptr},
            {"offset", KIND_FLOAT, COUNT_1, nullptr},
            {"omega", KIND_FLOAT, COUNT_1, nullptr},
            {"outlierrejection_k", KIND_INT, COUNT_1, nullptr},
            {"outscale", KIND_FLOAT, COUNT_1, nullptr},
            {"outside", KIND_TEXTURE, COUNT_1, nullptr},
            {"p0", KIND_POINT, COUNT_1, nullptr},
            {"p1", KIND_POINT, COUNT_1, nullptr},
            {"p2", KIND_POINT, COUNT_1, nullptr},
            {"phimax", KIND_FLOAT, COUNT_1, nullptr},
            {"photonemissionclamp", KIND_FLOAT, COUNT_1, nullptr},
            {"photonmapsfile", KIND_STRING, COUNT_1, nullptr},
            {"photonpowerclamp", KIND_FLOAT, COUNT_1, nullptr},
            {"pixelsampler", KIND_STRING, COUNT_1, nullptr},
            {"pixelsamples", KIND_INT, COUNT_1, nullptr},
            {"postscale", KIND_FLOAT, COUNT_1, nullptr},
            {"power", KIND_FLOAT, COUNT_1, "area"},
            {"power", KIND_INT, COUNT_1, "perspective"},
            {"premultiplyalpha", KIND_BOOL, COUNT_1, nullptr},
            {"prescale", KIND_FLOAT, COUNT_1, nullptr},
            {"quadtype", KIND_STRING, COUNT_1, nullptr},
            {"radiancephotons", KIND_INT, COUNT_1, nullptr},
            {"radius", KIND_FLOAT, COUNT_1, nullptr},
            {"recenter_mesh", KIND_BOOL, COUNT_1, nullptr},
            {"refineimmediately", KIND_BOOL, COUNT_1, nullptr},
            {"reinhard_burn", KIND_FLOAT, COUNT_1, nullptr},
            {"reinhard_postscale", KIND_FLOAT, COUNT_1, nullptr},
            {"reinhard_prescale", KIND_FLOAT, COUNT_1, nullptr},
            {"reject_warmup", KIND_INT, COUNT_1, nullptr},
            {"relsize", KIND_FLOAT, COUNT_1, nullptr},
            {"renderingmode", KIND_STRING, COUNT_1, nullptr},
            {"restart_resume_flm", KIND_BOOL, COUNT_1, nullptr},
            {"rotate", KIND_VECTOR, COUNT_1, nullptr},
            {"roughness", KIND_FLOAT, COUNT_1, nullptr},
            {"rrcontinueprob", KIND_FLOAT, COUNT_1, nullptr},
            {"rrstrategy", KIND_STRING, COUNT_1, nullptr},
            {"scale", KIND_FLOAT, COUNT_1, nullptr},
            {"scale", KIND_VECTOR, COUNT_1, nullptr},
            {"scheme", KIND_STRING, COUNT_1, nullptr},
            {"screenwindow", KIND_FLOAT, COUNT_4, nullptr},
            {"sensitivity", KIND_FLOAT, COUNT_1, nullptr},
            {"sharpness", KIND_FLOAT, COUNT_1, nullptr},
            {"shutterclose", KIND_FLOAT, COUNT_1, nullptr},
            {"shutterdistribution", KIND_STRING, COUNT_1, nullptr},
            {"shutteropen", KIND_FLOAT, COUNT_1, nullptr},
            {"sigma", KIND_TEXTURE, COUNT_1, nullptr},
            {"sigma_a", KIND_RGB, COUNT_1, nullptr},
            {"sigma_s", KIND_RGB, COUNT_1, nullptr},
            {"skipfactor", KIND_INT, COUNT_1, nullptr},
            {"smooth", KIND_BOOL, COUNT_1, nullptr},
            {"specfile", KIND_STRING, COUNT_1, nullptr},
            {"specularreflectdepth", KIND_INT, COUNT_1, nullptr},
            {"specularrefractdepth", KIND_INT, COUNT_1, nullptr},
            {"spheres", KIND_INT, COUNT_1, nullptr},
            {"spheresize", KIND_FLOAT, COUNT_1, nullptr},
            {"st", KIND_FLOAT, COUNT_STUV, nullptr},
            {"start", KIND_FLOAT, COUNT_1, nullptr},
            {"stepsize", KIND_FLOAT, COUNT_1, nullptr},
            {"strategy", KIND_STRING, COUNT_1, nullptr},
            {"subdivscheme", KIND_STRING, COUNT_1, nullptr},
            {"sundir", KIND_VECTOR, COUNT_1, nullptr},
            {"tau", KIND_FLOAT, COUNT_1, nullptr},
            {"temperature", KIND_FLOAT, COUNT_1, nullptr},
            {"tex1", KIND_TEXTURE, COUNT_1, nullptr},
            {"tex2", KIND_TEXTURE, COUNT_1, nullptr},
            {"thetamax", KIND_FLOAT, COUNT_1, nullptr},
            {"thetamin", KIND_FLOAT, COUNT_1, nullptr},
            {"to", KIND_POINT, COUNT_1, nullptr},
            {"tonemapkernel", KIND_STRING, COUNT_1, nullptr},
            {"translate", KIND_VECTOR, COUNT_1, nullptr},
            {"traversalcost", KIND_INT, COUNT_1, nullptr},
            {"treetype", KIND_INT, COUNT_1, nullptr},
            {"tritype", KIND_STRING, COUNT_1, nullptr},
            {"turbidity", KIND_FLOAT, COUNT_1, nullptr},
            {"turbulance", KIND_FLOAT, COUNT_1, nullptr},
            {"turbulence", KIND_FLOAT, COUNT_1, nullptr},
            {"type", KIND_STRING, COUNT_1, nullptr},
            {"u0", KIND_FLOAT, COUNT_1, nullptr},
            {"u1", KIND_FLOAT, COUNT_1, nullptr},
            {"udelta", KIND_FLOAT, COUNT_1, nullptr},
            {"uknots", KIND_FLOAT, COUNT_UKNOTS, nullptr},
            {"uorder", KIND_INT, COUNT_1, nullptr},
            {"updir", KIND_VECTOR, COUNT_1, nullptr},
            {"uroughness", KIND_TEXTURE, COUNT_1, nullptr},
            {"uscale", KIND_FLOAT, COUNT_1, nullptr},
            {"usevariance", KIND_BOOL, COUNT_1, nullptr},
            {"uv", KIND_FLOAT, COUNT_STUV, nullptr},
            {"v0", KIND_FLOAT, COUNT_1, nullptr},
            {"v00", KIND_FLOAT, COUNT_1, nullptr},
            {"v00", KIND_RGB, COUNT_1, nullptr},
            {"v01", KIND_FLOAT, COUNT_1, nullptr},
            {"v01", KIND_RGB, COUNT_1, nullptr},
            {"v1", KIND_FLOAT, COUNT_1, nullptr},
            {"v1", KIND_VECTOR, COUNT_1, nullptr},
            {"v10", KIND_FLOAT, COUNT_1, nullptr},
            {"v10", KIND_RGB, COUNT_1, nullptr},
            {"v11", KIND_FLOAT, COUNT_1, nullptr},
            {"v11", KIND_RGB, COUNT_1, nullptr},
            {"v2", KIND_VECTOR, COUNT_1, nullptr},
            {"value", KIND_FLOAT, COUNT_1, nullptr},
            {"value", KIND_RGB, COUNT_1, nullptr},
            {"variability", KIND_FLOAT, COUNT_1, nullptr},
            {"variancerejection_k", KIND_INT, COUNT_1, nullptr},
            {"variancerejectionwarmup", KIND_INT, COUNT_1, nullptr},
            {"variation", KIND_FLOAT, COUNT_1, nullptr},
            {"vdelta", KIND_FLOAT, COUNT_1, nullptr},
            {"vignetting_enabled", KIND_BOOL, COUNT_1, nullptr},
            {"vignetting_scale", KIND_FLOAT, COUNT_1, nullptr},
            {"vknots", KIND_FLOAT, COUNT_VKNOTS, nullptr},
            {"vorder", KIND_INT, COUNT_1, nullptr},
            {"vroughness", KIND_TEXTURE, COUNT_1, nullptr},
            {"vscale", KIND_FLOAT, COUNT_1, nullptr},
            {"w1", KIND_FLOAT, COUNT_1, nullptr},
            {"w2", KIND_FLOAT, COUNT_1, nullptr},
            {"w3", KIND_FLOAT, COUNT_1, nullptr},
            {"w4", KIND_FLOAT, COUNT_1, nullptr},
            {"wavelength", KIND_FLOAT, COUNT_1, nullptr},
            {"width", KIND_FLOAT, COUNT_1, nullptr},
            {"wrap", KIND_STRING, COUNT_1, nullptr},
            {"write_exr", KIND_BOOL, COUNT_1, nullptr},
            {"write_exr_ZBuf", KIND_BOOL, COUNT_1, nullptr},
            {"write_exr_applyimaging", KIND_BOOL, COUNT_1, nullptr},
            {"write_exr_channels", KIND_STRING, COUNT_1, nullptr},
            {"write_exr_compressiontype", KIND_STRING, COUNT_1, nullptr},
            {"write_exr_gamutclamp", KIND_BOOL, COUNT_1, nullptr},
            {"write_exr_halftype", KIND_BOOL, COUNT_1, nullptr},
            {"write_exr_straightcolors", KIND_BOOL, COUNT_1, nullptr},
            {"write_exr_zbuf_normalizationtype", KIND_STRING, COUNT_1,
             nullptr},
            {"write_png", KIND_BOOL, COUNT_1, nullptr},
            {"write_png_16bit", KIND_BOOL, COUNT_1, nullptr},
            {"write_png_ZBuf", KIND_BOOL, COUNT_1, nullptr},
            {"write_png_channels", KIND_STRING, COUNT_1, nullptr},
            {"write_png_gamutclamp", KIND_BOOL, COUNT_1, nullptr},
            {"write_png_zbuf_normalizationtype", KIND_STRING, COUNT_1,
             nullptr},
            {"write_resume_flm", KIND_BOOL, COUNT_1, nullptr},
            {"write_tga", KIND_BOOL, COUNT_1, nullptr},
            {"write_tga_ZBuf", KIND_BOOL, COUNT_1, nullptr},
            {"write_tga_channels", KIND_STRING, COUNT_1, nullptr},
            {"write_tga_gamutclamp", KIND_BOOL, COUNT_1, nullptr},
            {"write_tga_zbuf_normalizationtype", KIND_STRING, COUNT_1,
             nullptr},
            {"writeinterval", KIND_INT, COUNT_1, nullptr},
            {"xresolution", KIND_INT, COUNT_1, nullptr},
            {"xsamples", KIND_INT, COUNT_1, nullptr},
            {"xwidth", KIND_FLOAT, COUNT_1, nullptr},
            {"yon", KIND_FLOAT, COUNT_1, nullptr},
            {"yresolution", KIND_INT, COUNT_1, nullptr},
            {"ysamples", KIND_INT, COUNT_1, nullptr},
            {"ywa", KIND_FLOAT, COUNT_1, nullptr},
            {"ywidth", KIND_FLOAT, COUNT_1, nullptr},
            {"zmax", KIND_FLOAT, COUNT_1, nullptr},
            {"zmin", KIND_FLOAT, COUNT_1, nullptr},
        };

        std::uint32_t ResolveCount(CountSpec spec, const ParamSet &p,
                                   const std::string &name, const std::string &pn)
        {
            switch (spec)
            {
            case COUNT_4:
                return 4;
            case COUNT_DENSITY:
                if (name == "density")
                return (std::uint32_t)p.FindOneInt("nx", 1) *
                       (std::uint32_t)p.FindOneInt("ny", 1) *
                       (std::uint32_t)p.FindOneInt("nz", 1);
            case COUNT_N:
                if (name == "indices" || name == "P" || name == "N")
                return (std::uint32_t)p.FindOneInt("nvertices", 1);
            case COUNT_P:
                if (name == "Pz")
                return (std::uint32_t)p.FindOneInt("nu", 1) *
                       (std::uint32_t)p.FindOneInt("nv", 1);
            if (name == "P")
                return pn == "nurbs"
                           ? (std::uint32_t)p.FindOneInt("nu", 1) *
                                 (std::uint32_t)p.FindOneInt("nv", 1)
                           : (std::uint32_t)p.FindOneInt("nvertices", 1);
            case COUNT_PW:
                return 4 * (std::uint32_t)p.FindOneInt("nu", 1) *
                       (std::uint32_t)p.FindOneInt("nv", 1);
            case COUNT_STUV:
                if (name == "st" || name == "uv")
                return 2 * (std::uint32_t)p.FindOneInt("nvertices", 1);
            case COUNT_UKNOTS:
                if (name == "uknots")
                return (std::uint32_t)(p.FindOneInt("nu", 1) + p.FindOneInt("uorder", 1));
            case COUNT_VKNOTS:
                if (name == "vknots")
                return (std::uint32_t)(p.FindOneInt("nv", 1) + p.FindOneInt("vorder", 1));
            case COUNT_1:
            default:
                return 1;
            }
        }

        void ApplyRule(ParamSet &ps, const Rule &r, const char *param,
                       const std::string &pn)
        {
            const std::string name(r.name);
            const std::uint32_t n = ResolveCount(r.spec, ps, name, pn);
            switch (r.kind)
            {
            case KIND_FLOAT:
                ps.AddFloat(name, (float *)(param), n);
                break;
            case KIND_INT:
                ps.AddInt(name, (int *)(param), n);
                break;
            case KIND_BOOL:
                ps.AddBool(name, (bool *)(param), n);
                break;
            case KIND_POINT:
                ps.AddPoint(name, (Point3f *)(param), n);
                break;
            case KIND_VECTOR:
                ps.AddVector(name, (Vector3f *)(param), n);
                break;
            case KIND_NORMAL:
                ps.AddNormal(name, (Normal3f *)(param), n);
                break;
            case KIND_RGB:
                ps.AddRGBColor(name, (const RGBColor *)param, n);
                break;
            case KIND_STRING:
            {
                const std::string v(param);
                ps.AddString(name, &v, 1);
                break;
            }
            case KIND_TEXTURE:
                ps.AddTexture(name, std::string(param));
                break;
            }
        }
    } // namespace

    ParamSet::ParamSet(std::uint32_t n, const char *pluginName, const char *const tokens[], const char *const params[])
    {
        const std::string pn(pluginName);

        for (std::uint32_t i = 0; i < n; ++i)
        {
            ParamType type;
            std::string s;
            bool typed = LookupType(tokens[i], &type, s);
            if (typed)
            {
                switch (type)
                {
                case PARAM_TYPE_INT:
                {
                    std::uint32_t np = 1;
                    if (s == "indices")
                        np = FindOneInt("ntris", 1); // [add this special 'ntris' parameter when using the API]
                    else if (s == "quadindices")
                        np = FindOneInt("nquads", 1); // [add this special 'nquads' parameter when using the API]
                    else if (s == "triindices")
                        np = FindOneInt("ntris", 1); // [add this special 'ntris' parameter when using the API]
                    AddInt(s, (int *)(params[i]), np);
                    break;
                }
                case PARAM_TYPE_BOOL:
                {
                    std::uint32_t np = 1;
                    AddBool(s, (bool *)(params[i]), np);
                    break;
                }
                case PARAM_TYPE_FLOAT:
                {
                    std::uint32_t np = 1;
                    if (s == "Pw")
                        np = 4 * FindOneInt("nu", 1) *
                             FindOneInt("nv", 1);
                    else if (s == "Pz")
                        np = FindOneInt("nu", 1) *
                             FindOneInt("nv", 1);
                    else if (s == "data" || s == "wavelengths")
                        np = FindOneInt("nvalues", 1); // [add this special 'nvalues' parameter when using the API]
                    else if (s == "density")
                        np = FindOneInt("nx", 1) *
                             FindOneInt("ny", 1) *
                             FindOneInt("nz", 1);
                    else if (s == "screenwindow")
                        np = 4;
                    else if (s == "st" || s == "uv")
                        np = 2 * FindOneInt("nvertices", 1); // [add this special 'nvertices' parameter when using the API]
                    else if (s == "uknots")
                        np = FindOneInt("nu", 1) +
                             FindOneInt("uorder", 1);
                    else if (s == "vknots")
                        np = FindOneInt("nv", 1) +
                             FindOneInt("vorder", 1);
                    else if (s == "offsets")
                        np = FindOneInt("noffsets", 1);
                    else if (s == "weights")
                        np = FindOneInt("nweights", 1);

                    AddFloat(s, (float *)(params[i]), np);
                    break;
                }
                case PARAM_TYPE_POINT:
                {
                    std::uint32_t np = 1;
                    if (s == "P")
                    {
                        if (pn == "nurbs")
                            np = FindOneInt("nu", 1) *
                                 FindOneInt("nv", 1);
                        else
                            np = FindOneInt("nvertices", 1); // [add this special 'nvertices' parameter when using the API]
                    }
                    AddPoint(s, (Point3f *)(params[i]), np);
                    break;
                }
                case PARAM_TYPE_VECTOR:
                {
                    std::uint32_t np = 1;
                    AddVector(s, (Vector3f *)(params[i]), np);
                    break;
                }
                case PARAM_TYPE_NORMAL:
                {
                    std::uint32_t np = 1;
                    if (s == "N")
                        np = FindOneInt("nvertices", 1); // [add this special 'nvertices' parameter when using the API]
                    AddNormal(s, (Normal3f *)(params[i]), np);
                    break;
                }
                case PARAM_TYPE_COLOR:
                {
                    AddRGBColor(s, (const RGBColor *)params[i], 1);
                    break;
                }
                case PARAM_TYPE_STRING:
                {
                    // Special code for handling SLGRenderer config parameter.
                    if (s == "config" && pn == "slg")
                    {
                        const char *first = params[i];
                        std::vector<std::string> opts;
                        for (;;)
                        {
                            // Look for the first quote.
                            while (*first != '\"' && *first != '\0')
                                ++first;
                            if (*first == '\0')
                                break;

                            // Look for the second quote.
                            const char *second = first + 1;
                            while (*second != '\"' && *second != '\0')
                                ++second;
                            if (*second == '\0')
                                break;

                            const std::string opt(first + 1, second - first - 1);
                            opts.push_back(opt);

                            first = second + 1;
                        }

                        AddString(s, &opts[0], opts.size());
                    }
                    else
                    {
                        const std::string v((char *)(params[i]));
                        AddString(s, &v, 1);
                    }
                    break;
                }
                case PARAM_TYPE_TEXTURE:
                {
                    AddTexture(s, std::string((char *)(params[i])));
                    break;
                }
                default:
                    break;
                }
                continue;
            }
            // Look up untyped names in the table and apply every matching
            // row whose plugin condition passes. Legacy did the same.
            auto range = std::equal_range(std::begin(legacyRules), std::end(legacyRules),
                                          s.c_str(), RuleNameLess());
            for (auto it = range.first; it != range.second; ++it)
                if (!it->plugin || pn == it->plugin)
                    ApplyRule(*this, *it, params[i], pn);
        }
    }

    // Erase methods.
    bool ParamSet::EraseInt(const std::string &name) { return EraseItem(ints, name); }
    bool ParamSet::EraseBool(const std::string &name) { return EraseItem(bools, name); }
    bool ParamSet::EraseFloat(const std::string &name) { return EraseItem(floats, name); }
    bool ParamSet::ErasePoint(const std::string &name) { return EraseItem(points, name); }
    bool ParamSet::EraseVector(const std::string &name) { return EraseItem(vectors, name); }
    bool ParamSet::EraseNormal(const std::string &name) { return EraseItem(normals, name); }
    bool ParamSet::EraseRGBColor(const std::string &name) { return EraseItem(spectra, name); }
    bool ParamSet::EraseString(const std::string &name) { return EraseItem(strings, name); }
    bool ParamSet::EraseTexture(const std::string &name) { return EraseItem(textures, name); }

    // FindOne methods (scalar return).
    float ParamSet::FindOneFloat(const std::string &name, float d) const
    {
        const auto *item = FindItemConst(floats, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<float> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }
    int ParamSet::FindOneInt(const std::string &name, int d) const
    {
        const auto *item = FindItemConst(ints, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<int> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }
    bool ParamSet::FindOneBool(const std::string &name, bool d) const
    {
        const auto *item = FindItemConst(bools, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<bool> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }

    // FindOne methods (reference return).
    const Point3f &ParamSet::FindOnePoint(const std::string &name, const Point3f &d) const
    {
        const auto *item = FindItemConst(points, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<Point3f> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }
    const Vector3f &ParamSet::FindOneVector(const std::string &name, const Vector3f &d) const
    {
        const auto *item = FindItemConst(vectors, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<Vector3f> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }
    const Normal3f &ParamSet::FindOneNormal(const std::string &name, const Normal3f &d) const
    {
        const auto *item = FindItemConst(normals, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<Normal3f> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }
    const RGBColor &ParamSet::FindOneRGBColor(const std::string &name, const RGBColor &d) const
    {
        const auto *item = FindItemConst(spectra, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<RGBColor> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }
    const std::string &ParamSet::FindOneString(const std::string &name, const std::string &d) const
    {
        const auto *item = FindItemConst(strings, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<std::string> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return d;
    }

    // Find (array) methods.
    const float *ParamSet::FindFloat(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(floats, name);
        if (item)
        {
            const_cast<ParamSetItem<float> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const int *ParamSet::FindInt(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(ints, name);
        if (item)
        {
            const_cast<ParamSetItem<int> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const bool *ParamSet::FindBool(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(bools, name);
        if (item)
        {
            const_cast<ParamSetItem<bool> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const Point3f *ParamSet::FindPoint(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(points, name);
        if (item)
        {
            const_cast<ParamSetItem<Point3f> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const Vector3f *ParamSet::FindVector(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(vectors, name);
        if (item)
        {
            const_cast<ParamSetItem<Vector3f> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const Normal3f *ParamSet::FindNormal(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(normals, name);
        if (item)
        {
            const_cast<ParamSetItem<Normal3f> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const RGBColor *ParamSet::FindRGBColor(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(spectra, name);
        if (item)
        {
            const_cast<ParamSetItem<RGBColor> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }
    const std::string *ParamSet::FindString(const std::string &name, std::uint32_t *nItems) const
    {
        const auto *item = FindItemConst(strings, name);
        if (item)
        {
            const_cast<ParamSetItem<std::string> *>(item)->lookedUp = true;
            *nItems = item->nItems;
            return item->data;
        }
        *nItems = 0;
        return nullptr;
    }

    // FindTexture.
    std::string ParamSet::FindTexture(const std::string &name) const
    {
        const auto *item = FindItemConst(textures, name);
        if (item && item->nItems >= 1)
        {
            const_cast<ParamSetItem<std::string> *>(item)->lookedUp = true;
            return item->data[0];
        }
        return "";
    }

    // Every referenced texture name, in declaration order.
    std::vector<std::string> ParamSet::TextureRefs() const
    {
        std::vector<std::string> refs;
        refs.reserve(textures.size());
        for (const auto *item : textures)
            for (std::uint32_t i = 0; i < item->nItems; ++i)
                refs.push_back(item->data[i]);
        return refs;
    }

    // Housekeeping.
    void ParamSet::MarkAllUsed() const
    {
        auto mark = [](auto &v)
        {
            for (auto *item : v)
                item->lookedUp = true;
        };
        mark(ints);
        mark(bools);
        mark(floats);
        mark(points);
        mark(vectors);
        mark(normals);
        mark(spectra);
        mark(strings);
        mark(textures);
    }

    void ParamSet::ReportUnused() const
    {
        auto report = [this](const auto &v)
        {
            for (const auto *item : v)
                if (!item->lookedUp)
                    LOG(LUX_WARNING, LUX_NOERROR) << "Unused parameter \"" << item->name << "\".";
        };
        report(ints);
        report(bools);
        report(floats);
        report(points);
        report(vectors);
        report(normals);
        report(spectra);
        report(strings);
        report(textures);
    }

    void ParamSet::Clear()
    {
        auto clear = [](auto &v)
        {
            for (auto *item : v)
                delete item;
            v.clear();
        };
        clear(ints);
        clear(bools);
        clear(floats);
        clear(points);
        clear(vectors);
        clear(normals);
        clear(spectra);
        clear(strings);
        clear(textures);
    }

    std::string ParamSet::ToString() const
    {
        std::ostringstream oss;
        auto dump = [&oss](const char *type, const auto &v)
        {
            for (const auto *item : v)
                oss << type << " " << item->name << " [" << item->nItems << " values]\n";
        };
        dump("int", ints);
        dump("bool", bools);
        dump("float", floats);
        dump("point", points);
        dump("vector", vectors);
        dump("normal", normals);
        dump("color", spectra);
        dump("string", strings);
        dump("texture", textures);
        return oss.str();
    }

    std::string ParamSet::DedupKey() const
    {
        // Serialize every parameter's name and values.
        std::ostringstream oss;

        auto dumpScalar = [&oss](const char *type, const auto &v)
        {
            std::vector<std::pair<std::string, std::string>> rows;
            for (const auto *item : v)
            {
                std::ostringstream rs;
                for (std::uint32_t i = 0; i < item->nItems; ++i)
                    rs << item->data[i] << ',';
                rows.emplace_back(item->name, rs.str());
            }
            std::sort(rows.begin(), rows.end());
            for (const auto &r : rows)
                oss << type << ' ' << r.first << '=' << r.second << ';';
        };

        auto dumpVec3 = [&oss](const char *type, const auto &v)
        {
            std::vector<std::pair<std::string, std::string>> rows;
            for (const auto *item : v)
            {
                std::ostringstream rs;
                for (std::uint32_t i = 0; i < item->nItems; ++i)
                    rs << item->data[i][0] << ',' << item->data[i][1] << ','
                       << item->data[i][2] << ',';
                rows.emplace_back(item->name, rs.str());
            }
            std::sort(rows.begin(), rows.end());
            for (const auto &r : rows)
                oss << type << ' ' << r.first << '=' << r.second << ';';
        };

        dumpScalar("int", ints);
        dumpScalar("bool", bools);
        dumpScalar("float", floats);
        dumpVec3("point", points);
        dumpVec3("vector", vectors);
        dumpVec3("normal", normals);
        dumpVec3("color", spectra);
        dumpScalar("string", strings);
        dumpScalar("tex", textures);
        return oss.str();
    }

    ParamSet::~ParamSet()
    {
        Clear();
    }

    // Clone every owned item so the copy owns independent data.
    namespace
    {
        template <class T>
        std::vector<ParamSetItem<T> *> CloneItems(const std::vector<ParamSetItem<T> *> &v)
        {
            std::vector<ParamSetItem<T> *> out;
            out.reserve(v.size());
            for (const auto *item : v)
                out.push_back(item->Clone());
            return out;
        }
    } // namespace

    ParamSet::ParamSet(const ParamSet &p)
        : ints(CloneItems(p.ints)),
          bools(CloneItems(p.bools)),
          floats(CloneItems(p.floats)),
          points(CloneItems(p.points)),
          vectors(CloneItems(p.vectors)),
          normals(CloneItems(p.normals)),
          spectra(CloneItems(p.spectra)),
          strings(CloneItems(p.strings)),
          textures(CloneItems(p.textures))
    {
    }

    ParamSet &ParamSet::operator=(const ParamSet &p)
    {
        if (this != &p)
        {
            Clear();
            ints = CloneItems(p.ints);
            bools = CloneItems(p.bools);
            floats = CloneItems(p.floats);
            points = CloneItems(p.points);
            vectors = CloneItems(p.vectors);
            normals = CloneItems(p.normals);
            spectra = CloneItems(p.spectra);
            strings = CloneItems(p.strings);
            textures = CloneItems(p.textures);
        }
        return *this;
    }

} // namespace lux2
