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

#include "textures/lampspectrum.h"

#include "textures/blackbody.h"
#include "textures/irregulardata.h"

#include "core/dynload.h"
#include "core/lamp_spect.h"
#include "core/paramset.h"
#include "core/register.h"

namespace lux2
{

    namespace
    {
        // Every lamp SPD table is sampled at 250 wavelengths.
        constexpr int LAMP_WL_COUNT = 250;

        struct LampEntry
        {
            const char *name;
            const float *wl;
            const float *ap;
        };

        // The vendored lamp tables.
        const LampEntry LAMP_TABLES[] = {
            {"Alcohol", lampspectrum_Alcohol_WL, lampspectrum_Alcohol_AP},
            {"AntiInsect", lampspectrum_AntiInsect_WL, lampspectrum_AntiInsect_AP},
            {"Ar", lampspectrum_Ar_WL, lampspectrum_Ar_AP},
            {"BLAU", lampspectrum_BLAU_WL, lampspectrum_BLAU_AP},
            {"BLNG", lampspectrum_BLNG_WL, lampspectrum_BLNG_AP},
            {"BLP", lampspectrum_BLP_WL, lampspectrum_BLP_AP},
            {"Butane", lampspectrum_Butane_WL, lampspectrum_Butane_AP},
            {"CarbonArc", lampspectrum_CarbonArc_WL, lampspectrum_CarbonArc_AP},
            {"Cd", lampspectrum_Cd_WL, lampspectrum_Cd_AP},
            {"CFL27K", lampspectrum_CFL27K_WL, lampspectrum_CFL27K_AP},
            {"CFL4K", lampspectrum_CFL4K_WL, lampspectrum_CFL4K_AP},
            {"CFL6K", lampspectrum_CFL6K_WL, lampspectrum_CFL6K_AP},
            {"CL42053", lampspectrum_CL42053_WL, lampspectrum_CL42053_AP},
            {"CobaltGlass", lampspectrum_CobaltGlass_WL, lampspectrum_CobaltGlass_AP},
            {"Daylight", lampspectrum_Daylight_WL, lampspectrum_Daylight_AP},
            {"FeCo", lampspectrum_FeCo_WL, lampspectrum_FeCo_AP},
            {"FL37K", lampspectrum_FL37K_WL, lampspectrum_FL37K_AP},
            {"FLAV17K", lampspectrum_FLAV17K_WL, lampspectrum_FLAV17K_AP},
            {"FLAV8K", lampspectrum_FLAV8K_WL, lampspectrum_FLAV8K_AP},
            {"FLBL", lampspectrum_FLBL_WL, lampspectrum_FLBL_AP},
            {"FLBLB", lampspectrum_FLBLB_WL, lampspectrum_FLBLB_AP},
            {"FLD2", lampspectrum_FLD2_WL, lampspectrum_FLD2_AP},
            {"GaPb", lampspectrum_GaPb_WL, lampspectrum_GaPb_AP},
            {"GreenLaser", lampspectrum_GreenLaser_WL, lampspectrum_GreenLaser_AP},
            {"GroLux", lampspectrum_GroLux_WL, lampspectrum_GroLux_AP},
            {"GRUN", lampspectrum_GRUN_WL, lampspectrum_GRUN_AP},
            {"HPM2", lampspectrum_HPM2_WL, lampspectrum_HPM2_AP},
            {"HPMFL1", lampspectrum_HPMFL1_WL, lampspectrum_HPMFL1_AP},
            {"HPMFL2", lampspectrum_HPMFL2_WL, lampspectrum_HPMFL2_AP},
            {"HPMFL2Glow", lampspectrum_HPMFL2Glow_WL, lampspectrum_HPMFL2Glow_AP},
            {"HPMFLCL42053", lampspectrum_HPMFLCL42053_WL, lampspectrum_HPMFLCL42053_AP},
            {"HPMFLCobaltGlass", lampspectrum_HPMFLCobaltGlass_WL, lampspectrum_HPMFLCobaltGlass_AP},
            {"HPMFLRedGlass", lampspectrum_HPMFLRedGlass_WL, lampspectrum_HPMFLRedGlass_AP},
            {"HPMSB", lampspectrum_HPMSB_WL, lampspectrum_HPMSB_AP},
            {"HPMSBFL", lampspectrum_HPMSBFL_WL, lampspectrum_HPMSBFL_AP},
            {"HPS", lampspectrum_HPS_WL, lampspectrum_HPS_AP},
            {"HPX", lampspectrum_HPX_WL, lampspectrum_HPX_AP},
            {"LCDS", lampspectrum_LCDS_WL, lampspectrum_LCDS_AP},
            {"LEDB", lampspectrum_LEDB_WL, lampspectrum_LEDB_AP},
            {"LPM2", lampspectrum_LPM2_WL, lampspectrum_LPM2_AP},
            {"LPS", lampspectrum_LPS_WL, lampspectrum_LPS_AP},
            {"MHD", lampspectrum_MHD_WL, lampspectrum_MHD_AP},
            {"MHN", lampspectrum_MHN_WL, lampspectrum_MHN_AP},
            {"MHSc", lampspectrum_MHSc_WL, lampspectrum_MHSc_AP},
            {"MHWWD", lampspectrum_MHWWD_WL, lampspectrum_MHWWD_AP},
            {"MPS", lampspectrum_MPS_WL, lampspectrum_MPS_AP},
            {"Ne", lampspectrum_Ne_WL, lampspectrum_Ne_AP},
            {"NeKrFL", lampspectrum_NeKrFL_WL, lampspectrum_NeKrFL_AP},
            {"NeXeFL1", lampspectrum_NeXeFL1_WL, lampspectrum_NeXeFL1_AP},
            {"NeXeFL2", lampspectrum_NeXeFL2_WL, lampspectrum_NeXeFL2_AP},
            {"OliveOil", lampspectrum_OliveOil_WL, lampspectrum_OliveOil_AP},
            {"PLANTA", lampspectrum_PLANTA_WL, lampspectrum_PLANTA_AP},
            {"Rb", lampspectrum_Rb_WL, lampspectrum_Rb_AP},
            {"RedGlass", lampspectrum_RedGlass_WL, lampspectrum_RedGlass_AP},
            {"RedLaser", lampspectrum_RedLaser_WL, lampspectrum_RedLaser_AP},
            {"SHPS", lampspectrum_SHPS_WL, lampspectrum_SHPS_AP},
            {"SS1", lampspectrum_SS1_WL, lampspectrum_SS1_AP},
            {"SS2", lampspectrum_SS2_WL, lampspectrum_SS2_AP},
            {"TV", lampspectrum_TV_WL, lampspectrum_TV_AP},
            {"UVA", lampspectrum_UVA_WL, lampspectrum_UVA_AP},
            {"Welsbach", lampspectrum_Welsbach_WL, lampspectrum_Welsbach_AP},
            {"Xe", lampspectrum_Xe_WL, lampspectrum_Xe_AP},
            {"XeI", lampspectrum_XeI_WL, lampspectrum_XeI_AP},
            {"Zn", lampspectrum_Zn_WL, lampspectrum_Zn_AP},
        };
    } // namespace

    std::shared_ptr<ColorTexture> LampSpectrumTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        const std::string name = ctx.Params().FindOneString("name", "Incandescent2");

        // Legacy overrides the incandescent sources with a blackbody due to
        // poor calibration of the measured tables.
        if (name == "Candle")
            return std::make_shared<BlackBodyTexture>(1020.f);
        if (name == "Incandescent1")
            return std::make_shared<BlackBodyTexture>(2750.f);

        for (const LampEntry &e : LAMP_TABLES)
        {
            if (name == e.name)
                return std::make_shared<IrregularDataTexture>(e.wl, e.ap,
                                                              LAMP_WL_COUNT, 0.1f);
        }

        // Default (Incandescent2 and any unknown name) blackbody at 2900K.
        return std::make_shared<BlackBodyTexture>(2900.f);
    }

    LUX2_REGISTER_COLOR_TEXTURE(LampSpectrumTexture, "lampspectrum");

} // namespace lux2
