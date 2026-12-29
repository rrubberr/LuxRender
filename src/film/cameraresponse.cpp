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

// Original code by Daniel90

#include "film/cameraresponse.h"

#include "core/error.h"
#include "core/regex.h"

#include "film/data/cameraresponsefunctions.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace lux2
{
namespace
{
// Estimates gamma in y = x^gamma using Gauss Newton iterations.
float
EstimateGamma(const std::vector<float> &x, const std::vector<float> &y,
              float *rmse)
{
    const size_t n = x.size();

    double gamma = 1.0; // initial guess
    int iter = 0;

    double last_ssr = 1e30;

    while (iter < 100)
        {
            double ssr = 0;
            double JTr = 0.0;
            double JTJ = 0.0;

            size_t i;

            for (i = 0; i < n; i++)
                {
                    // log() doesn't behave near zero.
                    if (x[i] < 1e-12)
                        continue;

                    // pow() has issues with small but negative values of gamma;
                    // this is more stable.
                    const double lx = std::log(x[i]);
                    const double xg = std::exp(gamma * lx);

                    // Residual.
                    const double r = y[i] - xg;
                    ssr += r * r;

                    // Jacobian.
                    const double J = lx * xg;

                    JTr += J * r;
                    JTJ += J * J;
                }

            if (rmse)
                *rmse = static_cast<float>(std::sqrt(ssr / i));

            if (std::fabs(ssr - last_ssr) < 1e-6)
                break;

            const double delta = JTr / JTJ;

            if (std::fabs(delta) < 1e-9)
                break;

            gamma = gamma + delta;

            last_ssr = ssr;

            iter++;
        }

    return static_cast<float>(gamma);
}

void
AdjustGamma(const std::vector<float> &from, std::vector<float> &to, float gamma)
{
    for (size_t i = 0; i < from.size(); i++)
        to[i] = std::pow(to[i], gamma);
}
} // namespace

CameraResponse::CameraResponse(const std::string &film)
{
    validFile = false;
    filmName = film;

    if (!loadPreset())
        {
            if (!loadFile())
                return;
        }

    // Compensate for built-in gamma; use Y for gamma estimation.
    std::vector<float> YI, YB;

    // Use all unique input values.
    YI.insert(YI.end(), RedI.begin(), RedI.end());
    YI.insert(YI.end(), GreenI.begin(), GreenI.end());
    YI.insert(YI.end(), BlueI.begin(), BlueI.end());

    std::sort(YI.begin(), YI.end());
    const size_t n = std::unique(YI.begin(), YI.end()) - YI.begin();

    YI.resize(n);
    YB.resize(n);

    for (size_t i = 0; i < n; i++)
        {
            RGBColor c(YI[i]);

            // Map handles color / monochrome and interpolation.
            Map(c);

            YB[i] = c.Y();
        }

    float source_gamma, rmse;

    source_gamma = EstimateGamma(YI, YB, &rmse);

    LOG(LUX_INFO, LUX_NOERROR) << "Camera Response Function gamma estimated to "
                               << source_gamma << " with RMSE of " << rmse;

    // Compensate for builtin gamma.
    AdjustGamma(RedI, RedB, 1.f / source_gamma);
    AdjustGamma(GreenI, GreenB, 1.f / source_gamma);
    AdjustGamma(BlueI, BlueB, 1.f / source_gamma);

    validFile = true;
}

void
CameraResponse::Map(RGBColor &rgb) const
{
    if (color)
        {
            rgb[0] = ApplyCrf(rgb[0], RedI, RedB);
            rgb[1] = ApplyCrf(rgb[1], GreenI, GreenB);
            rgb[2] = ApplyCrf(rgb[2], BlueI, BlueB);
        }
    else
        {
            const float y = rgb.Y();
            rgb[0] = rgb[1] = rgb[2] = ApplyCrf(y, RedI, RedB);
        }
}

float
CameraResponse::ApplyCrf(float point, const std::vector<float> &from,
                         const std::vector<float> &to) const
{
    if (from.empty())
        return point;
    if (point <= from.front())
        return to.front();
    if (point >= from.back())
        return to.back();

    const int index
        = int(std::upper_bound(from.begin(), from.end(), point) - from.begin());
    const float x1 = from[index - 1];
    const float x2 = from[index];
    const float y1 = to[index - 1];
    const float y2 = to[index];
    return enoki::lerp(y1, y2, (point - x1) / (x2 - x1));
}

bool
CameraResponse::loadFile()
{
    std::ifstream file(filmName.c_str());
    if (!file)
        {
            LOG(LUX_WARNING, LUX_NOFILE)
                << "Film file \"" << filmName
                << "\" not found! Camera Response Function will not be applied.";
            return false;
        }

    std::string crfdata;
    {
        // Read the whole file into memory.
        std::stringstream ss;
        ss << file.rdbuf();
        crfdata = ss.str();
    }

    bool red = false, green = false, blue = false;
    std::string crfname("");

    std::size_t pos = 0;
    while (pos < crfdata.size())
        {
            // funcname \s+ graph
            std::string funcname;
            std::size_t afterHeader = 0;
            if (!parse::MatchGraphHeader(crfdata, pos, &funcname, &afterHeader))
                {
                    // Not a function header here; skip to the next line and
                    // retry.
                    const std::size_t nl = crfdata.find('\n', pos);
                    if (nl == std::string::npos)
                        break;
                    pos = nl + 1;
                    continue;
                }

            // Skip the rest of the graph line, then read I = ... and B = ...
            std::size_t lineEnd = crfdata.find('\n', afterHeader);
            if (lineEnd == std::string::npos)
                lineEnd = crfdata.size();

            std::string Istr, Bstr;
            std::size_t endI = 0, endB = 0;
            if (!parse::MatchAssignment(crfdata, lineEnd, "I", &Istr, &endI))
                break;
            if (!parse::MatchAssignment(crfdata, endI, "B", &Bstr, &endB))
                break;
            pos = endB;

            // Split funcname into <name><channel>.
            std::string name = funcname;
            std::string channel = "Red";
            std::size_t prefixLen = 0;
            static const std::vector<std::string> kChannels
                = { "Red", "Green", "Blue" };
            if (parse::MatchSuffix(funcname, kChannels, &prefixLen)
                != std::string::npos)
                {
                    name = funcname.substr(0, prefixLen);
                    channel = funcname.substr(prefixLen);
                }

            LOG(LUX_INFO, LUX_NOERROR)
                << name << " | " << channel << " | " << Istr.length() << " | "
                << Bstr.length();

            if (crfname.empty())
                crfname = name;
            else if (crfname != name)
                {
                    LOG(LUX_WARNING, LUX_BADFILE)
                        << "Expected Camera Response Function name '" << crfname
                        << "' but found '" << name << "', disabling";
                    return false;
                }

            std::vector<float> *I = nullptr;
            std::vector<float> *B = nullptr;
            bool *channel_flag = nullptr;

            if (channel == "Red")
                {
                    I = &RedI;
                    B = &RedB;
                    channel_flag = &red;
                }
            else if (channel == "Green")
                {
                    I = &GreenI;
                    B = &GreenB;
                    channel_flag = &green;
                }
            else if (channel == "Blue")
                {
                    I = &BlueI;
                    B = &BlueB;
                    channel_flag = &blue;
                }
            else
                {
                    LOG(LUX_WARNING, LUX_BUG)
                        << "Error parsing Camera Response file, CRF disabled";
                    return false;
                }

            if (*channel_flag)
                {
                    LOG(LUX_WARNING, LUX_BADFILE)
                        << channel << " channel already specified in '"
                        << filmName << "', ignoring";
                    continue;
                }

            // Parse the float tables.
            *I = parse::CollectFloats(Istr);
            *B = parse::CollectFloats(Bstr);

            *channel_flag = I->size() == B->size();

            if (!(*channel_flag) || I->empty())
                {
                    LOG(LUX_WARNING, LUX_LIMIT)
                        << "Inconsistent " << channel << " data for '"
                        << filmName << "', ignoring";
                    I->clear();
                    B->clear();
                    *channel_flag = false;
                }

            color = red && green && blue;
            if (color)
                break;
        }

    // Need at least red for either monochrome or color.
    if (!red)
        {
            LOG(LUX_WARNING, LUX_BADFILE)
                << "No valid Camera Response Functions in '" << filmName
                << "', disabling CRF";
            return false;
        }

    return true;
}
bool
CameraResponse::loadPreset()
{
    /*
            Valid preset names (case sensitive):

            Advantix_100CD
            Advantix_200CD
            Advantix_400CD
            Agfachrome_ctpecisa_200CD
            Agfachrome_ctprecisa_100CD
            Agfachrome_rsx2_050CD
            Agfachrome_rsx2_100CD
            Agfachrome_rsx2_200CD
            Agfacolor_futura_100CD
            Agfacolor_futura_200CD
            Agfacolor_futura_400CD
            Agfacolor_futuraII_100CD
            Agfacolor_futuraII_200CD
            Agfacolor_futuraII_400CD
            Agfacolor_hdc_100_plusCD
            Agfacolor_hdc_200_plusCD
            Agfacolor_hdc_400_plusCD
            Agfacolor_optimaII_100CD
            Agfacolor_optimaII_200CD
            Agfacolor_ultra_050_CD
            Agfacolor_vista_100CD
            Agfacolor_vista_200CD
            Agfacolor_vista_400CD
            Agfacolor_vista_800CD
            Agfapan_apx_025CD
            Agfapan_apx_100CD
            Agfapan_apx_400CD
            Ektachrome_100_plusCD
            Ektachrome_100CD
            Ektachrome_320TCD
            Ektachrome_400XCD
            Ektachrome_64CD
            Ektachrome_64TCD
            Ektachrome_E100SCD
            F125CD
            F250CD
            F400CD
            FCICD
            Gold_100CD
            Gold_200CD
            Kodachrome_200CD
            Kodachrome_25CD
            Kodachrome_64CD
            Max_Zoom_800CD
            Portra_100TCD
            Portra_160NCCD
            Portra_160VCCD
            Portra_400NCCD
            Portra_400VCCD
            Portra_800CD
    */

    // generated by make_embedded_crfs.py
    if (filmName == "Advantix_100CD")
        {
            const size_t nRed
                = sizeof(Advantix_100CDRed_I) / sizeof(Advantix_100CDRed_I[0]);
            RedI.assign(Advantix_100CDRed_I, Advantix_100CDRed_I + nRed);
            RedB.assign(Advantix_100CDRed_B, Advantix_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Advantix_100CDGreen_I)
                                  / sizeof(Advantix_100CDGreen_I[0]);
            GreenI.assign(Advantix_100CDGreen_I,
                          Advantix_100CDGreen_I + nGreen);
            GreenB.assign(Advantix_100CDGreen_B,
                          Advantix_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Advantix_100CDBlue_I)
                                 / sizeof(Advantix_100CDBlue_I[0]);
            BlueI.assign(Advantix_100CDBlue_I, Advantix_100CDBlue_I + nBlue);
            BlueB.assign(Advantix_100CDBlue_B, Advantix_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Advantix_200CD")
        {
            const size_t nRed
                = sizeof(Advantix_200CDRed_I) / sizeof(Advantix_200CDRed_I[0]);
            RedI.assign(Advantix_200CDRed_I, Advantix_200CDRed_I + nRed);
            RedB.assign(Advantix_200CDRed_B, Advantix_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Advantix_200CDGreen_I)
                                  / sizeof(Advantix_200CDGreen_I[0]);
            GreenI.assign(Advantix_200CDGreen_I,
                          Advantix_200CDGreen_I + nGreen);
            GreenB.assign(Advantix_200CDGreen_B,
                          Advantix_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Advantix_200CDBlue_I)
                                 / sizeof(Advantix_200CDBlue_I[0]);
            BlueI.assign(Advantix_200CDBlue_I, Advantix_200CDBlue_I + nBlue);
            BlueB.assign(Advantix_200CDBlue_B, Advantix_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Advantix_400CD")
        {
            const size_t nRed
                = sizeof(Advantix_400CDRed_I) / sizeof(Advantix_400CDRed_I[0]);
            RedI.assign(Advantix_400CDRed_I, Advantix_400CDRed_I + nRed);
            RedB.assign(Advantix_400CDRed_B, Advantix_400CDRed_B + nRed);
            const size_t nGreen = sizeof(Advantix_400CDGreen_I)
                                  / sizeof(Advantix_400CDGreen_I[0]);
            GreenI.assign(Advantix_400CDGreen_I,
                          Advantix_400CDGreen_I + nGreen);
            GreenB.assign(Advantix_400CDGreen_B,
                          Advantix_400CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Advantix_400CDBlue_I)
                                 / sizeof(Advantix_400CDBlue_I[0]);
            BlueI.assign(Advantix_400CDBlue_I, Advantix_400CDBlue_I + nBlue);
            BlueB.assign(Advantix_400CDBlue_B, Advantix_400CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfachrome_ctpecisa_200CD")
        {
            const size_t nRed = sizeof(Agfachrome_ctpecisa_200CDRed_I)
                                / sizeof(Agfachrome_ctpecisa_200CDRed_I[0]);
            RedI.assign(Agfachrome_ctpecisa_200CDRed_I,
                        Agfachrome_ctpecisa_200CDRed_I + nRed);
            RedB.assign(Agfachrome_ctpecisa_200CDRed_B,
                        Agfachrome_ctpecisa_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfachrome_ctpecisa_200CDGreen_I)
                                  / sizeof(Agfachrome_ctpecisa_200CDGreen_I[0]);
            GreenI.assign(Agfachrome_ctpecisa_200CDGreen_I,
                          Agfachrome_ctpecisa_200CDGreen_I + nGreen);
            GreenB.assign(Agfachrome_ctpecisa_200CDGreen_B,
                          Agfachrome_ctpecisa_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfachrome_ctpecisa_200CDBlue_I)
                                 / sizeof(Agfachrome_ctpecisa_200CDBlue_I[0]);
            BlueI.assign(Agfachrome_ctpecisa_200CDBlue_I,
                         Agfachrome_ctpecisa_200CDBlue_I + nBlue);
            BlueB.assign(Agfachrome_ctpecisa_200CDBlue_B,
                         Agfachrome_ctpecisa_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfachrome_ctprecisa_100CD")
        {
            const size_t nRed = sizeof(Agfachrome_ctprecisa_100CDRed_I)
                                / sizeof(Agfachrome_ctprecisa_100CDRed_I[0]);
            RedI.assign(Agfachrome_ctprecisa_100CDRed_I,
                        Agfachrome_ctprecisa_100CDRed_I + nRed);
            RedB.assign(Agfachrome_ctprecisa_100CDRed_B,
                        Agfachrome_ctprecisa_100CDRed_B + nRed);
            const size_t nGreen
                = sizeof(Agfachrome_ctprecisa_100CDGreen_I)
                  / sizeof(Agfachrome_ctprecisa_100CDGreen_I[0]);
            GreenI.assign(Agfachrome_ctprecisa_100CDGreen_I,
                          Agfachrome_ctprecisa_100CDGreen_I + nGreen);
            GreenB.assign(Agfachrome_ctprecisa_100CDGreen_B,
                          Agfachrome_ctprecisa_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfachrome_ctprecisa_100CDBlue_I)
                                 / sizeof(Agfachrome_ctprecisa_100CDBlue_I[0]);
            BlueI.assign(Agfachrome_ctprecisa_100CDBlue_I,
                         Agfachrome_ctprecisa_100CDBlue_I + nBlue);
            BlueB.assign(Agfachrome_ctprecisa_100CDBlue_B,
                         Agfachrome_ctprecisa_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfachrome_rsx2_050CD")
        {
            const size_t nRed = sizeof(Agfachrome_rsx2_050CDRed_I)
                                / sizeof(Agfachrome_rsx2_050CDRed_I[0]);
            RedI.assign(Agfachrome_rsx2_050CDRed_I,
                        Agfachrome_rsx2_050CDRed_I + nRed);
            RedB.assign(Agfachrome_rsx2_050CDRed_B,
                        Agfachrome_rsx2_050CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfachrome_rsx2_050CDGreen_I)
                                  / sizeof(Agfachrome_rsx2_050CDGreen_I[0]);
            GreenI.assign(Agfachrome_rsx2_050CDGreen_I,
                          Agfachrome_rsx2_050CDGreen_I + nGreen);
            GreenB.assign(Agfachrome_rsx2_050CDGreen_B,
                          Agfachrome_rsx2_050CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfachrome_rsx2_050CDBlue_I)
                                 / sizeof(Agfachrome_rsx2_050CDBlue_I[0]);
            BlueI.assign(Agfachrome_rsx2_050CDBlue_I,
                         Agfachrome_rsx2_050CDBlue_I + nBlue);
            BlueB.assign(Agfachrome_rsx2_050CDBlue_B,
                         Agfachrome_rsx2_050CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfachrome_rsx2_100CD")
        {
            const size_t nRed = sizeof(Agfachrome_rsx2_100CDRed_I)
                                / sizeof(Agfachrome_rsx2_100CDRed_I[0]);
            RedI.assign(Agfachrome_rsx2_100CDRed_I,
                        Agfachrome_rsx2_100CDRed_I + nRed);
            RedB.assign(Agfachrome_rsx2_100CDRed_B,
                        Agfachrome_rsx2_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfachrome_rsx2_100CDGreen_I)
                                  / sizeof(Agfachrome_rsx2_100CDGreen_I[0]);
            GreenI.assign(Agfachrome_rsx2_100CDGreen_I,
                          Agfachrome_rsx2_100CDGreen_I + nGreen);
            GreenB.assign(Agfachrome_rsx2_100CDGreen_B,
                          Agfachrome_rsx2_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfachrome_rsx2_100CDBlue_I)
                                 / sizeof(Agfachrome_rsx2_100CDBlue_I[0]);
            BlueI.assign(Agfachrome_rsx2_100CDBlue_I,
                         Agfachrome_rsx2_100CDBlue_I + nBlue);
            BlueB.assign(Agfachrome_rsx2_100CDBlue_B,
                         Agfachrome_rsx2_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfachrome_rsx2_200CD")
        {
            const size_t nRed = sizeof(Agfachrome_rsx2_200CDRed_I)
                                / sizeof(Agfachrome_rsx2_200CDRed_I[0]);
            RedI.assign(Agfachrome_rsx2_200CDRed_I,
                        Agfachrome_rsx2_200CDRed_I + nRed);
            RedB.assign(Agfachrome_rsx2_200CDRed_B,
                        Agfachrome_rsx2_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfachrome_rsx2_200CDGreen_I)
                                  / sizeof(Agfachrome_rsx2_200CDGreen_I[0]);
            GreenI.assign(Agfachrome_rsx2_200CDGreen_I,
                          Agfachrome_rsx2_200CDGreen_I + nGreen);
            GreenB.assign(Agfachrome_rsx2_200CDGreen_B,
                          Agfachrome_rsx2_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfachrome_rsx2_200CDBlue_I)
                                 / sizeof(Agfachrome_rsx2_200CDBlue_I[0]);
            BlueI.assign(Agfachrome_rsx2_200CDBlue_I,
                         Agfachrome_rsx2_200CDBlue_I + nBlue);
            BlueB.assign(Agfachrome_rsx2_200CDBlue_B,
                         Agfachrome_rsx2_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_futura_100CD")
        {
            const size_t nRed = sizeof(Agfacolor_futura_100CDRed_I)
                                / sizeof(Agfacolor_futura_100CDRed_I[0]);
            RedI.assign(Agfacolor_futura_100CDRed_I,
                        Agfacolor_futura_100CDRed_I + nRed);
            RedB.assign(Agfacolor_futura_100CDRed_B,
                        Agfacolor_futura_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_futura_100CDGreen_I)
                                  / sizeof(Agfacolor_futura_100CDGreen_I[0]);
            GreenI.assign(Agfacolor_futura_100CDGreen_I,
                          Agfacolor_futura_100CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_futura_100CDGreen_B,
                          Agfacolor_futura_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_futura_100CDBlue_I)
                                 / sizeof(Agfacolor_futura_100CDBlue_I[0]);
            BlueI.assign(Agfacolor_futura_100CDBlue_I,
                         Agfacolor_futura_100CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_futura_100CDBlue_B,
                         Agfacolor_futura_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_futura_200CD")
        {
            const size_t nRed = sizeof(Agfacolor_futura_200CDRed_I)
                                / sizeof(Agfacolor_futura_200CDRed_I[0]);
            RedI.assign(Agfacolor_futura_200CDRed_I,
                        Agfacolor_futura_200CDRed_I + nRed);
            RedB.assign(Agfacolor_futura_200CDRed_B,
                        Agfacolor_futura_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_futura_200CDGreen_I)
                                  / sizeof(Agfacolor_futura_200CDGreen_I[0]);
            GreenI.assign(Agfacolor_futura_200CDGreen_I,
                          Agfacolor_futura_200CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_futura_200CDGreen_B,
                          Agfacolor_futura_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_futura_200CDBlue_I)
                                 / sizeof(Agfacolor_futura_200CDBlue_I[0]);
            BlueI.assign(Agfacolor_futura_200CDBlue_I,
                         Agfacolor_futura_200CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_futura_200CDBlue_B,
                         Agfacolor_futura_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_futura_400CD")
        {
            const size_t nRed = sizeof(Agfacolor_futura_400CDRed_I)
                                / sizeof(Agfacolor_futura_400CDRed_I[0]);
            RedI.assign(Agfacolor_futura_400CDRed_I,
                        Agfacolor_futura_400CDRed_I + nRed);
            RedB.assign(Agfacolor_futura_400CDRed_B,
                        Agfacolor_futura_400CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_futura_400CDGreen_I)
                                  / sizeof(Agfacolor_futura_400CDGreen_I[0]);
            GreenI.assign(Agfacolor_futura_400CDGreen_I,
                          Agfacolor_futura_400CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_futura_400CDGreen_B,
                          Agfacolor_futura_400CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_futura_400CDBlue_I)
                                 / sizeof(Agfacolor_futura_400CDBlue_I[0]);
            BlueI.assign(Agfacolor_futura_400CDBlue_I,
                         Agfacolor_futura_400CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_futura_400CDBlue_B,
                         Agfacolor_futura_400CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_futuraII_100CD")
        {
            const size_t nRed = sizeof(Agfacolor_futuraII_100CDRed_I)
                                / sizeof(Agfacolor_futuraII_100CDRed_I[0]);
            RedI.assign(Agfacolor_futuraII_100CDRed_I,
                        Agfacolor_futuraII_100CDRed_I + nRed);
            RedB.assign(Agfacolor_futuraII_100CDRed_B,
                        Agfacolor_futuraII_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_futuraII_100CDGreen_I)
                                  / sizeof(Agfacolor_futuraII_100CDGreen_I[0]);
            GreenI.assign(Agfacolor_futuraII_100CDGreen_I,
                          Agfacolor_futuraII_100CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_futuraII_100CDGreen_B,
                          Agfacolor_futuraII_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_futuraII_100CDBlue_I)
                                 / sizeof(Agfacolor_futuraII_100CDBlue_I[0]);
            BlueI.assign(Agfacolor_futuraII_100CDBlue_I,
                         Agfacolor_futuraII_100CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_futuraII_100CDBlue_B,
                         Agfacolor_futuraII_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_futuraII_200CD")
        {
            const size_t nRed = sizeof(Agfacolor_futuraII_200CDRed_I)
                                / sizeof(Agfacolor_futuraII_200CDRed_I[0]);
            RedI.assign(Agfacolor_futuraII_200CDRed_I,
                        Agfacolor_futuraII_200CDRed_I + nRed);
            RedB.assign(Agfacolor_futuraII_200CDRed_B,
                        Agfacolor_futuraII_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_futuraII_200CDGreen_I)
                                  / sizeof(Agfacolor_futuraII_200CDGreen_I[0]);
            GreenI.assign(Agfacolor_futuraII_200CDGreen_I,
                          Agfacolor_futuraII_200CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_futuraII_200CDGreen_B,
                          Agfacolor_futuraII_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_futuraII_200CDBlue_I)
                                 / sizeof(Agfacolor_futuraII_200CDBlue_I[0]);
            BlueI.assign(Agfacolor_futuraII_200CDBlue_I,
                         Agfacolor_futuraII_200CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_futuraII_200CDBlue_B,
                         Agfacolor_futuraII_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_futuraII_400CD")
        {
            const size_t nRed = sizeof(Agfacolor_futuraII_400CDRed_I)
                                / sizeof(Agfacolor_futuraII_400CDRed_I[0]);
            RedI.assign(Agfacolor_futuraII_400CDRed_I,
                        Agfacolor_futuraII_400CDRed_I + nRed);
            RedB.assign(Agfacolor_futuraII_400CDRed_B,
                        Agfacolor_futuraII_400CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_futuraII_400CDGreen_I)
                                  / sizeof(Agfacolor_futuraII_400CDGreen_I[0]);
            GreenI.assign(Agfacolor_futuraII_400CDGreen_I,
                          Agfacolor_futuraII_400CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_futuraII_400CDGreen_B,
                          Agfacolor_futuraII_400CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_futuraII_400CDBlue_I)
                                 / sizeof(Agfacolor_futuraII_400CDBlue_I[0]);
            BlueI.assign(Agfacolor_futuraII_400CDBlue_I,
                         Agfacolor_futuraII_400CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_futuraII_400CDBlue_B,
                         Agfacolor_futuraII_400CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_hdc_100_plusCD")
        {
            const size_t nRed = sizeof(Agfacolor_hdc_100_plusCDRed_I)
                                / sizeof(Agfacolor_hdc_100_plusCDRed_I[0]);
            RedI.assign(Agfacolor_hdc_100_plusCDRed_I,
                        Agfacolor_hdc_100_plusCDRed_I + nRed);
            RedB.assign(Agfacolor_hdc_100_plusCDRed_B,
                        Agfacolor_hdc_100_plusCDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_hdc_100_plusCDGreen_I)
                                  / sizeof(Agfacolor_hdc_100_plusCDGreen_I[0]);
            GreenI.assign(Agfacolor_hdc_100_plusCDGreen_I,
                          Agfacolor_hdc_100_plusCDGreen_I + nGreen);
            GreenB.assign(Agfacolor_hdc_100_plusCDGreen_B,
                          Agfacolor_hdc_100_plusCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_hdc_100_plusCDBlue_I)
                                 / sizeof(Agfacolor_hdc_100_plusCDBlue_I[0]);
            BlueI.assign(Agfacolor_hdc_100_plusCDBlue_I,
                         Agfacolor_hdc_100_plusCDBlue_I + nBlue);
            BlueB.assign(Agfacolor_hdc_100_plusCDBlue_B,
                         Agfacolor_hdc_100_plusCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_hdc_200_plusCD")
        {
            const size_t nRed = sizeof(Agfacolor_hdc_200_plusCDRed_I)
                                / sizeof(Agfacolor_hdc_200_plusCDRed_I[0]);
            RedI.assign(Agfacolor_hdc_200_plusCDRed_I,
                        Agfacolor_hdc_200_plusCDRed_I + nRed);
            RedB.assign(Agfacolor_hdc_200_plusCDRed_B,
                        Agfacolor_hdc_200_plusCDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_hdc_200_plusCDGreen_I)
                                  / sizeof(Agfacolor_hdc_200_plusCDGreen_I[0]);
            GreenI.assign(Agfacolor_hdc_200_plusCDGreen_I,
                          Agfacolor_hdc_200_plusCDGreen_I + nGreen);
            GreenB.assign(Agfacolor_hdc_200_plusCDGreen_B,
                          Agfacolor_hdc_200_plusCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_hdc_200_plusCDBlue_I)
                                 / sizeof(Agfacolor_hdc_200_plusCDBlue_I[0]);
            BlueI.assign(Agfacolor_hdc_200_plusCDBlue_I,
                         Agfacolor_hdc_200_plusCDBlue_I + nBlue);
            BlueB.assign(Agfacolor_hdc_200_plusCDBlue_B,
                         Agfacolor_hdc_200_plusCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_hdc_400_plusCD")
        {
            const size_t nRed = sizeof(Agfacolor_hdc_400_plusCDRed_I)
                                / sizeof(Agfacolor_hdc_400_plusCDRed_I[0]);
            RedI.assign(Agfacolor_hdc_400_plusCDRed_I,
                        Agfacolor_hdc_400_plusCDRed_I + nRed);
            RedB.assign(Agfacolor_hdc_400_plusCDRed_B,
                        Agfacolor_hdc_400_plusCDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_hdc_400_plusCDGreen_I)
                                  / sizeof(Agfacolor_hdc_400_plusCDGreen_I[0]);
            GreenI.assign(Agfacolor_hdc_400_plusCDGreen_I,
                          Agfacolor_hdc_400_plusCDGreen_I + nGreen);
            GreenB.assign(Agfacolor_hdc_400_plusCDGreen_B,
                          Agfacolor_hdc_400_plusCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_hdc_400_plusCDBlue_I)
                                 / sizeof(Agfacolor_hdc_400_plusCDBlue_I[0]);
            BlueI.assign(Agfacolor_hdc_400_plusCDBlue_I,
                         Agfacolor_hdc_400_plusCDBlue_I + nBlue);
            BlueB.assign(Agfacolor_hdc_400_plusCDBlue_B,
                         Agfacolor_hdc_400_plusCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_optimaII_100CD")
        {
            const size_t nRed = sizeof(Agfacolor_optimaII_100CDRed_I)
                                / sizeof(Agfacolor_optimaII_100CDRed_I[0]);
            RedI.assign(Agfacolor_optimaII_100CDRed_I,
                        Agfacolor_optimaII_100CDRed_I + nRed);
            RedB.assign(Agfacolor_optimaII_100CDRed_B,
                        Agfacolor_optimaII_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_optimaII_100CDGreen_I)
                                  / sizeof(Agfacolor_optimaII_100CDGreen_I[0]);
            GreenI.assign(Agfacolor_optimaII_100CDGreen_I,
                          Agfacolor_optimaII_100CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_optimaII_100CDGreen_B,
                          Agfacolor_optimaII_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_optimaII_100CDBlue_I)
                                 / sizeof(Agfacolor_optimaII_100CDBlue_I[0]);
            BlueI.assign(Agfacolor_optimaII_100CDBlue_I,
                         Agfacolor_optimaII_100CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_optimaII_100CDBlue_B,
                         Agfacolor_optimaII_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_optimaII_200CD")
        {
            const size_t nRed = sizeof(Agfacolor_optimaII_200CDRed_I)
                                / sizeof(Agfacolor_optimaII_200CDRed_I[0]);
            RedI.assign(Agfacolor_optimaII_200CDRed_I,
                        Agfacolor_optimaII_200CDRed_I + nRed);
            RedB.assign(Agfacolor_optimaII_200CDRed_B,
                        Agfacolor_optimaII_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_optimaII_200CDGreen_I)
                                  / sizeof(Agfacolor_optimaII_200CDGreen_I[0]);
            GreenI.assign(Agfacolor_optimaII_200CDGreen_I,
                          Agfacolor_optimaII_200CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_optimaII_200CDGreen_B,
                          Agfacolor_optimaII_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_optimaII_200CDBlue_I)
                                 / sizeof(Agfacolor_optimaII_200CDBlue_I[0]);
            BlueI.assign(Agfacolor_optimaII_200CDBlue_I,
                         Agfacolor_optimaII_200CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_optimaII_200CDBlue_B,
                         Agfacolor_optimaII_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_ultra_050_CD")
        {
            const size_t nRed = sizeof(Agfacolor_ultra_050_CDRed_I)
                                / sizeof(Agfacolor_ultra_050_CDRed_I[0]);
            RedI.assign(Agfacolor_ultra_050_CDRed_I,
                        Agfacolor_ultra_050_CDRed_I + nRed);
            RedB.assign(Agfacolor_ultra_050_CDRed_B,
                        Agfacolor_ultra_050_CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_ultra_050_CDGreen_I)
                                  / sizeof(Agfacolor_ultra_050_CDGreen_I[0]);
            GreenI.assign(Agfacolor_ultra_050_CDGreen_I,
                          Agfacolor_ultra_050_CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_ultra_050_CDGreen_B,
                          Agfacolor_ultra_050_CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_ultra_050_CDBlue_I)
                                 / sizeof(Agfacolor_ultra_050_CDBlue_I[0]);
            BlueI.assign(Agfacolor_ultra_050_CDBlue_I,
                         Agfacolor_ultra_050_CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_ultra_050_CDBlue_B,
                         Agfacolor_ultra_050_CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_vista_100CD")
        {
            const size_t nRed = sizeof(Agfacolor_vista_100CDRed_I)
                                / sizeof(Agfacolor_vista_100CDRed_I[0]);
            RedI.assign(Agfacolor_vista_100CDRed_I,
                        Agfacolor_vista_100CDRed_I + nRed);
            RedB.assign(Agfacolor_vista_100CDRed_B,
                        Agfacolor_vista_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_vista_100CDGreen_I)
                                  / sizeof(Agfacolor_vista_100CDGreen_I[0]);
            GreenI.assign(Agfacolor_vista_100CDGreen_I,
                          Agfacolor_vista_100CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_vista_100CDGreen_B,
                          Agfacolor_vista_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_vista_100CDBlue_I)
                                 / sizeof(Agfacolor_vista_100CDBlue_I[0]);
            BlueI.assign(Agfacolor_vista_100CDBlue_I,
                         Agfacolor_vista_100CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_vista_100CDBlue_B,
                         Agfacolor_vista_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_vista_200CD")
        {
            const size_t nRed = sizeof(Agfacolor_vista_200CDRed_I)
                                / sizeof(Agfacolor_vista_200CDRed_I[0]);
            RedI.assign(Agfacolor_vista_200CDRed_I,
                        Agfacolor_vista_200CDRed_I + nRed);
            RedB.assign(Agfacolor_vista_200CDRed_B,
                        Agfacolor_vista_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_vista_200CDGreen_I)
                                  / sizeof(Agfacolor_vista_200CDGreen_I[0]);
            GreenI.assign(Agfacolor_vista_200CDGreen_I,
                          Agfacolor_vista_200CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_vista_200CDGreen_B,
                          Agfacolor_vista_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_vista_200CDBlue_I)
                                 / sizeof(Agfacolor_vista_200CDBlue_I[0]);
            BlueI.assign(Agfacolor_vista_200CDBlue_I,
                         Agfacolor_vista_200CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_vista_200CDBlue_B,
                         Agfacolor_vista_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_vista_400CD")
        {
            const size_t nRed = sizeof(Agfacolor_vista_400CDRed_I)
                                / sizeof(Agfacolor_vista_400CDRed_I[0]);
            RedI.assign(Agfacolor_vista_400CDRed_I,
                        Agfacolor_vista_400CDRed_I + nRed);
            RedB.assign(Agfacolor_vista_400CDRed_B,
                        Agfacolor_vista_400CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_vista_400CDGreen_I)
                                  / sizeof(Agfacolor_vista_400CDGreen_I[0]);
            GreenI.assign(Agfacolor_vista_400CDGreen_I,
                          Agfacolor_vista_400CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_vista_400CDGreen_B,
                          Agfacolor_vista_400CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_vista_400CDBlue_I)
                                 / sizeof(Agfacolor_vista_400CDBlue_I[0]);
            BlueI.assign(Agfacolor_vista_400CDBlue_I,
                         Agfacolor_vista_400CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_vista_400CDBlue_B,
                         Agfacolor_vista_400CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfacolor_vista_800CD")
        {
            const size_t nRed = sizeof(Agfacolor_vista_800CDRed_I)
                                / sizeof(Agfacolor_vista_800CDRed_I[0]);
            RedI.assign(Agfacolor_vista_800CDRed_I,
                        Agfacolor_vista_800CDRed_I + nRed);
            RedB.assign(Agfacolor_vista_800CDRed_B,
                        Agfacolor_vista_800CDRed_B + nRed);
            const size_t nGreen = sizeof(Agfacolor_vista_800CDGreen_I)
                                  / sizeof(Agfacolor_vista_800CDGreen_I[0]);
            GreenI.assign(Agfacolor_vista_800CDGreen_I,
                          Agfacolor_vista_800CDGreen_I + nGreen);
            GreenB.assign(Agfacolor_vista_800CDGreen_B,
                          Agfacolor_vista_800CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Agfacolor_vista_800CDBlue_I)
                                 / sizeof(Agfacolor_vista_800CDBlue_I[0]);
            BlueI.assign(Agfacolor_vista_800CDBlue_I,
                         Agfacolor_vista_800CDBlue_I + nBlue);
            BlueB.assign(Agfacolor_vista_800CDBlue_B,
                         Agfacolor_vista_800CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Agfapan_apx_025CD")
        {
            const size_t nRed = sizeof(Agfapan_apx_025CDRed_I)
                                / sizeof(Agfapan_apx_025CDRed_I[0]);
            RedI.assign(Agfapan_apx_025CDRed_I, Agfapan_apx_025CDRed_I + nRed);
            RedB.assign(Agfapan_apx_025CDRed_B, Agfapan_apx_025CDRed_B + nRed);
            color = false;
        }
    else if (filmName == "Agfapan_apx_100CD")
        {
            const size_t nRed = sizeof(Agfapan_apx_100CDRed_I)
                                / sizeof(Agfapan_apx_100CDRed_I[0]);
            RedI.assign(Agfapan_apx_100CDRed_I, Agfapan_apx_100CDRed_I + nRed);
            RedB.assign(Agfapan_apx_100CDRed_B, Agfapan_apx_100CDRed_B + nRed);
            color = false;
        }
    else if (filmName == "Agfapan_apx_400CD")
        {
            const size_t nRed = sizeof(Agfapan_apx_400CDRed_I)
                                / sizeof(Agfapan_apx_400CDRed_I[0]);
            RedI.assign(Agfapan_apx_400CDRed_I, Agfapan_apx_400CDRed_I + nRed);
            RedB.assign(Agfapan_apx_400CDRed_B, Agfapan_apx_400CDRed_B + nRed);
            color = false;
        }
    else if (filmName == "Ektachrome_100_plusCD")
        {
            const size_t nRed = sizeof(Ektachrome_100_plusCDRed_I)
                                / sizeof(Ektachrome_100_plusCDRed_I[0]);
            RedI.assign(Ektachrome_100_plusCDRed_I,
                        Ektachrome_100_plusCDRed_I + nRed);
            RedB.assign(Ektachrome_100_plusCDRed_B,
                        Ektachrome_100_plusCDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_100_plusCDGreen_I)
                                  / sizeof(Ektachrome_100_plusCDGreen_I[0]);
            GreenI.assign(Ektachrome_100_plusCDGreen_I,
                          Ektachrome_100_plusCDGreen_I + nGreen);
            GreenB.assign(Ektachrome_100_plusCDGreen_B,
                          Ektachrome_100_plusCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_100_plusCDBlue_I)
                                 / sizeof(Ektachrome_100_plusCDBlue_I[0]);
            BlueI.assign(Ektachrome_100_plusCDBlue_I,
                         Ektachrome_100_plusCDBlue_I + nBlue);
            BlueB.assign(Ektachrome_100_plusCDBlue_B,
                         Ektachrome_100_plusCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Ektachrome_100CD")
        {
            const size_t nRed = sizeof(Ektachrome_100CDRed_I)
                                / sizeof(Ektachrome_100CDRed_I[0]);
            RedI.assign(Ektachrome_100CDRed_I, Ektachrome_100CDRed_I + nRed);
            RedB.assign(Ektachrome_100CDRed_B, Ektachrome_100CDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_100CDGreen_I)
                                  / sizeof(Ektachrome_100CDGreen_I[0]);
            GreenI.assign(Ektachrome_100CDGreen_I,
                          Ektachrome_100CDGreen_I + nGreen);
            GreenB.assign(Ektachrome_100CDGreen_B,
                          Ektachrome_100CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_100CDBlue_I)
                                 / sizeof(Ektachrome_100CDBlue_I[0]);
            BlueI.assign(Ektachrome_100CDBlue_I,
                         Ektachrome_100CDBlue_I + nBlue);
            BlueB.assign(Ektachrome_100CDBlue_B,
                         Ektachrome_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Ektachrome_320TCD")
        {
            const size_t nRed = sizeof(Ektachrome_320TCDRed_I)
                                / sizeof(Ektachrome_320TCDRed_I[0]);
            RedI.assign(Ektachrome_320TCDRed_I, Ektachrome_320TCDRed_I + nRed);
            RedB.assign(Ektachrome_320TCDRed_B, Ektachrome_320TCDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_320TCDGreen_I)
                                  / sizeof(Ektachrome_320TCDGreen_I[0]);
            GreenI.assign(Ektachrome_320TCDGreen_I,
                          Ektachrome_320TCDGreen_I + nGreen);
            GreenB.assign(Ektachrome_320TCDGreen_B,
                          Ektachrome_320TCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_320TCDBlue_I)
                                 / sizeof(Ektachrome_320TCDBlue_I[0]);
            BlueI.assign(Ektachrome_320TCDBlue_I,
                         Ektachrome_320TCDBlue_I + nBlue);
            BlueB.assign(Ektachrome_320TCDBlue_B,
                         Ektachrome_320TCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Ektachrome_400XCD")
        {
            const size_t nRed = sizeof(Ektachrome_400XCDRed_I)
                                / sizeof(Ektachrome_400XCDRed_I[0]);
            RedI.assign(Ektachrome_400XCDRed_I, Ektachrome_400XCDRed_I + nRed);
            RedB.assign(Ektachrome_400XCDRed_B, Ektachrome_400XCDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_400XCDGreen_I)
                                  / sizeof(Ektachrome_400XCDGreen_I[0]);
            GreenI.assign(Ektachrome_400XCDGreen_I,
                          Ektachrome_400XCDGreen_I + nGreen);
            GreenB.assign(Ektachrome_400XCDGreen_B,
                          Ektachrome_400XCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_400XCDBlue_I)
                                 / sizeof(Ektachrome_400XCDBlue_I[0]);
            BlueI.assign(Ektachrome_400XCDBlue_I,
                         Ektachrome_400XCDBlue_I + nBlue);
            BlueB.assign(Ektachrome_400XCDBlue_B,
                         Ektachrome_400XCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Ektachrome_64CD")
        {
            const size_t nRed = sizeof(Ektachrome_64CDRed_I)
                                / sizeof(Ektachrome_64CDRed_I[0]);
            RedI.assign(Ektachrome_64CDRed_I, Ektachrome_64CDRed_I + nRed);
            RedB.assign(Ektachrome_64CDRed_B, Ektachrome_64CDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_64CDGreen_I)
                                  / sizeof(Ektachrome_64CDGreen_I[0]);
            GreenI.assign(Ektachrome_64CDGreen_I,
                          Ektachrome_64CDGreen_I + nGreen);
            GreenB.assign(Ektachrome_64CDGreen_B,
                          Ektachrome_64CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_64CDBlue_I)
                                 / sizeof(Ektachrome_64CDBlue_I[0]);
            BlueI.assign(Ektachrome_64CDBlue_I, Ektachrome_64CDBlue_I + nBlue);
            BlueB.assign(Ektachrome_64CDBlue_B, Ektachrome_64CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Ektachrome_64TCD")
        {
            const size_t nRed = sizeof(Ektachrome_64TCDRed_I)
                                / sizeof(Ektachrome_64TCDRed_I[0]);
            RedI.assign(Ektachrome_64TCDRed_I, Ektachrome_64TCDRed_I + nRed);
            RedB.assign(Ektachrome_64TCDRed_B, Ektachrome_64TCDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_64TCDGreen_I)
                                  / sizeof(Ektachrome_64TCDGreen_I[0]);
            GreenI.assign(Ektachrome_64TCDGreen_I,
                          Ektachrome_64TCDGreen_I + nGreen);
            GreenB.assign(Ektachrome_64TCDGreen_B,
                          Ektachrome_64TCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_64TCDBlue_I)
                                 / sizeof(Ektachrome_64TCDBlue_I[0]);
            BlueI.assign(Ektachrome_64TCDBlue_I,
                         Ektachrome_64TCDBlue_I + nBlue);
            BlueB.assign(Ektachrome_64TCDBlue_B,
                         Ektachrome_64TCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Ektachrome_E100SCD")
        {
            const size_t nRed = sizeof(Ektachrome_E100SCDRed_I)
                                / sizeof(Ektachrome_E100SCDRed_I[0]);
            RedI.assign(Ektachrome_E100SCDRed_I,
                        Ektachrome_E100SCDRed_I + nRed);
            RedB.assign(Ektachrome_E100SCDRed_B,
                        Ektachrome_E100SCDRed_B + nRed);
            const size_t nGreen = sizeof(Ektachrome_E100SCDGreen_I)
                                  / sizeof(Ektachrome_E100SCDGreen_I[0]);
            GreenI.assign(Ektachrome_E100SCDGreen_I,
                          Ektachrome_E100SCDGreen_I + nGreen);
            GreenB.assign(Ektachrome_E100SCDGreen_B,
                          Ektachrome_E100SCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Ektachrome_E100SCDBlue_I)
                                 / sizeof(Ektachrome_E100SCDBlue_I[0]);
            BlueI.assign(Ektachrome_E100SCDBlue_I,
                         Ektachrome_E100SCDBlue_I + nBlue);
            BlueB.assign(Ektachrome_E100SCDBlue_B,
                         Ektachrome_E100SCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "F125CD")
        {
            const size_t nRed = sizeof(F125CDRed_I) / sizeof(F125CDRed_I[0]);
            RedI.assign(F125CDRed_I, F125CDRed_I + nRed);
            RedB.assign(F125CDRed_B, F125CDRed_B + nRed);
            const size_t nGreen
                = sizeof(F125CDGreen_I) / sizeof(F125CDGreen_I[0]);
            GreenI.assign(F125CDGreen_I, F125CDGreen_I + nGreen);
            GreenB.assign(F125CDGreen_B, F125CDGreen_B + nGreen);
            const size_t nBlue = sizeof(F125CDBlue_I) / sizeof(F125CDBlue_I[0]);
            BlueI.assign(F125CDBlue_I, F125CDBlue_I + nBlue);
            BlueB.assign(F125CDBlue_B, F125CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "F250CD")
        {
            const size_t nRed = sizeof(F250CDRed_I) / sizeof(F250CDRed_I[0]);
            RedI.assign(F250CDRed_I, F250CDRed_I + nRed);
            RedB.assign(F250CDRed_B, F250CDRed_B + nRed);
            const size_t nGreen
                = sizeof(F250CDGreen_I) / sizeof(F250CDGreen_I[0]);
            GreenI.assign(F250CDGreen_I, F250CDGreen_I + nGreen);
            GreenB.assign(F250CDGreen_B, F250CDGreen_B + nGreen);
            const size_t nBlue = sizeof(F250CDBlue_I) / sizeof(F250CDBlue_I[0]);
            BlueI.assign(F250CDBlue_I, F250CDBlue_I + nBlue);
            BlueB.assign(F250CDBlue_B, F250CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "F400CD")
        {
            const size_t nRed = sizeof(F400CDRed_I) / sizeof(F400CDRed_I[0]);
            RedI.assign(F400CDRed_I, F400CDRed_I + nRed);
            RedB.assign(F400CDRed_B, F400CDRed_B + nRed);
            const size_t nGreen
                = sizeof(F400CDGreen_I) / sizeof(F400CDGreen_I[0]);
            GreenI.assign(F400CDGreen_I, F400CDGreen_I + nGreen);
            GreenB.assign(F400CDGreen_B, F400CDGreen_B + nGreen);
            const size_t nBlue = sizeof(F400CDBlue_I) / sizeof(F400CDBlue_I[0]);
            BlueI.assign(F400CDBlue_I, F400CDBlue_I + nBlue);
            BlueB.assign(F400CDBlue_B, F400CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "FCICD")
        {
            const size_t nRed = sizeof(FCICDRed_I) / sizeof(FCICDRed_I[0]);
            RedI.assign(FCICDRed_I, FCICDRed_I + nRed);
            RedB.assign(FCICDRed_B, FCICDRed_B + nRed);
            const size_t nGreen
                = sizeof(FCICDGreen_I) / sizeof(FCICDGreen_I[0]);
            GreenI.assign(FCICDGreen_I, FCICDGreen_I + nGreen);
            GreenB.assign(FCICDGreen_B, FCICDGreen_B + nGreen);
            const size_t nBlue = sizeof(FCICDBlue_I) / sizeof(FCICDBlue_I[0]);
            BlueI.assign(FCICDBlue_I, FCICDBlue_I + nBlue);
            BlueB.assign(FCICDBlue_B, FCICDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Gold_100CD")
        {
            const size_t nRed
                = sizeof(Gold_100CDRed_I) / sizeof(Gold_100CDRed_I[0]);
            RedI.assign(Gold_100CDRed_I, Gold_100CDRed_I + nRed);
            RedB.assign(Gold_100CDRed_B, Gold_100CDRed_B + nRed);
            const size_t nGreen
                = sizeof(Gold_100CDGreen_I) / sizeof(Gold_100CDGreen_I[0]);
            GreenI.assign(Gold_100CDGreen_I, Gold_100CDGreen_I + nGreen);
            GreenB.assign(Gold_100CDGreen_B, Gold_100CDGreen_B + nGreen);
            const size_t nBlue
                = sizeof(Gold_100CDBlue_I) / sizeof(Gold_100CDBlue_I[0]);
            BlueI.assign(Gold_100CDBlue_I, Gold_100CDBlue_I + nBlue);
            BlueB.assign(Gold_100CDBlue_B, Gold_100CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Gold_200CD")
        {
            const size_t nRed
                = sizeof(Gold_200CDRed_I) / sizeof(Gold_200CDRed_I[0]);
            RedI.assign(Gold_200CDRed_I, Gold_200CDRed_I + nRed);
            RedB.assign(Gold_200CDRed_B, Gold_200CDRed_B + nRed);
            const size_t nGreen
                = sizeof(Gold_200CDGreen_I) / sizeof(Gold_200CDGreen_I[0]);
            GreenI.assign(Gold_200CDGreen_I, Gold_200CDGreen_I + nGreen);
            GreenB.assign(Gold_200CDGreen_B, Gold_200CDGreen_B + nGreen);
            const size_t nBlue
                = sizeof(Gold_200CDBlue_I) / sizeof(Gold_200CDBlue_I[0]);
            BlueI.assign(Gold_200CDBlue_I, Gold_200CDBlue_I + nBlue);
            BlueB.assign(Gold_200CDBlue_B, Gold_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Kodachrome_200CD")
        {
            const size_t nRed = sizeof(Kodachrome_200CDRed_I)
                                / sizeof(Kodachrome_200CDRed_I[0]);
            RedI.assign(Kodachrome_200CDRed_I, Kodachrome_200CDRed_I + nRed);
            RedB.assign(Kodachrome_200CDRed_B, Kodachrome_200CDRed_B + nRed);
            const size_t nGreen = sizeof(Kodachrome_200CDGreen_I)
                                  / sizeof(Kodachrome_200CDGreen_I[0]);
            GreenI.assign(Kodachrome_200CDGreen_I,
                          Kodachrome_200CDGreen_I + nGreen);
            GreenB.assign(Kodachrome_200CDGreen_B,
                          Kodachrome_200CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Kodachrome_200CDBlue_I)
                                 / sizeof(Kodachrome_200CDBlue_I[0]);
            BlueI.assign(Kodachrome_200CDBlue_I,
                         Kodachrome_200CDBlue_I + nBlue);
            BlueB.assign(Kodachrome_200CDBlue_B,
                         Kodachrome_200CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Kodachrome_25CD")
        {
            const size_t nRed = sizeof(Kodachrome_25CDRed_I)
                                / sizeof(Kodachrome_25CDRed_I[0]);
            RedI.assign(Kodachrome_25CDRed_I, Kodachrome_25CDRed_I + nRed);
            RedB.assign(Kodachrome_25CDRed_B, Kodachrome_25CDRed_B + nRed);
            const size_t nGreen = sizeof(Kodachrome_25CDGreen_I)
                                  / sizeof(Kodachrome_25CDGreen_I[0]);
            GreenI.assign(Kodachrome_25CDGreen_I,
                          Kodachrome_25CDGreen_I + nGreen);
            GreenB.assign(Kodachrome_25CDGreen_B,
                          Kodachrome_25CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Kodachrome_25CDBlue_I)
                                 / sizeof(Kodachrome_25CDBlue_I[0]);
            BlueI.assign(Kodachrome_25CDBlue_I, Kodachrome_25CDBlue_I + nBlue);
            BlueB.assign(Kodachrome_25CDBlue_B, Kodachrome_25CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Kodachrome_64CD")
        {
            const size_t nRed = sizeof(Kodachrome_64CDRed_I)
                                / sizeof(Kodachrome_64CDRed_I[0]);
            RedI.assign(Kodachrome_64CDRed_I, Kodachrome_64CDRed_I + nRed);
            RedB.assign(Kodachrome_64CDRed_B, Kodachrome_64CDRed_B + nRed);
            const size_t nGreen = sizeof(Kodachrome_64CDGreen_I)
                                  / sizeof(Kodachrome_64CDGreen_I[0]);
            GreenI.assign(Kodachrome_64CDGreen_I,
                          Kodachrome_64CDGreen_I + nGreen);
            GreenB.assign(Kodachrome_64CDGreen_B,
                          Kodachrome_64CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Kodachrome_64CDBlue_I)
                                 / sizeof(Kodachrome_64CDBlue_I[0]);
            BlueI.assign(Kodachrome_64CDBlue_I, Kodachrome_64CDBlue_I + nBlue);
            BlueB.assign(Kodachrome_64CDBlue_B, Kodachrome_64CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Max_Zoom_800CD")
        {
            const size_t nRed
                = sizeof(Max_Zoom_800CDRed_I) / sizeof(Max_Zoom_800CDRed_I[0]);
            RedI.assign(Max_Zoom_800CDRed_I, Max_Zoom_800CDRed_I + nRed);
            RedB.assign(Max_Zoom_800CDRed_B, Max_Zoom_800CDRed_B + nRed);
            const size_t nGreen = sizeof(Max_Zoom_800CDGreen_I)
                                  / sizeof(Max_Zoom_800CDGreen_I[0]);
            GreenI.assign(Max_Zoom_800CDGreen_I,
                          Max_Zoom_800CDGreen_I + nGreen);
            GreenB.assign(Max_Zoom_800CDGreen_B,
                          Max_Zoom_800CDGreen_B + nGreen);
            const size_t nBlue = sizeof(Max_Zoom_800CDBlue_I)
                                 / sizeof(Max_Zoom_800CDBlue_I[0]);
            BlueI.assign(Max_Zoom_800CDBlue_I, Max_Zoom_800CDBlue_I + nBlue);
            BlueB.assign(Max_Zoom_800CDBlue_B, Max_Zoom_800CDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Portra_100TCD")
        {
            const size_t nRed
                = sizeof(Portra_100TCDRed_I) / sizeof(Portra_100TCDRed_I[0]);
            RedI.assign(Portra_100TCDRed_I, Portra_100TCDRed_I + nRed);
            RedB.assign(Portra_100TCDRed_B, Portra_100TCDRed_B + nRed);
            const size_t nGreen = sizeof(Portra_100TCDGreen_I)
                                  / sizeof(Portra_100TCDGreen_I[0]);
            GreenI.assign(Portra_100TCDGreen_I, Portra_100TCDGreen_I + nGreen);
            GreenB.assign(Portra_100TCDGreen_B, Portra_100TCDGreen_B + nGreen);
            const size_t nBlue
                = sizeof(Portra_100TCDBlue_I) / sizeof(Portra_100TCDBlue_I[0]);
            BlueI.assign(Portra_100TCDBlue_I, Portra_100TCDBlue_I + nBlue);
            BlueB.assign(Portra_100TCDBlue_B, Portra_100TCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Portra_160NCCD")
        {
            const size_t nRed
                = sizeof(Portra_160NCCDRed_I) / sizeof(Portra_160NCCDRed_I[0]);
            RedI.assign(Portra_160NCCDRed_I, Portra_160NCCDRed_I + nRed);
            RedB.assign(Portra_160NCCDRed_B, Portra_160NCCDRed_B + nRed);
            const size_t nGreen = sizeof(Portra_160NCCDGreen_I)
                                  / sizeof(Portra_160NCCDGreen_I[0]);
            GreenI.assign(Portra_160NCCDGreen_I,
                          Portra_160NCCDGreen_I + nGreen);
            GreenB.assign(Portra_160NCCDGreen_B,
                          Portra_160NCCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Portra_160NCCDBlue_I)
                                 / sizeof(Portra_160NCCDBlue_I[0]);
            BlueI.assign(Portra_160NCCDBlue_I, Portra_160NCCDBlue_I + nBlue);
            BlueB.assign(Portra_160NCCDBlue_B, Portra_160NCCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Portra_160VCCD")
        {
            const size_t nRed
                = sizeof(Portra_160VCCDRed_I) / sizeof(Portra_160VCCDRed_I[0]);
            RedI.assign(Portra_160VCCDRed_I, Portra_160VCCDRed_I + nRed);
            RedB.assign(Portra_160VCCDRed_B, Portra_160VCCDRed_B + nRed);
            const size_t nGreen = sizeof(Portra_160VCCDGreen_I)
                                  / sizeof(Portra_160VCCDGreen_I[0]);
            GreenI.assign(Portra_160VCCDGreen_I,
                          Portra_160VCCDGreen_I + nGreen);
            GreenB.assign(Portra_160VCCDGreen_B,
                          Portra_160VCCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Portra_160VCCDBlue_I)
                                 / sizeof(Portra_160VCCDBlue_I[0]);
            BlueI.assign(Portra_160VCCDBlue_I, Portra_160VCCDBlue_I + nBlue);
            BlueB.assign(Portra_160VCCDBlue_B, Portra_160VCCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Portra_400NCCD")
        {
            const size_t nRed
                = sizeof(Portra_400NCCDRed_I) / sizeof(Portra_400NCCDRed_I[0]);
            RedI.assign(Portra_400NCCDRed_I, Portra_400NCCDRed_I + nRed);
            RedB.assign(Portra_400NCCDRed_B, Portra_400NCCDRed_B + nRed);
            const size_t nGreen = sizeof(Portra_400NCCDGreen_I)
                                  / sizeof(Portra_400NCCDGreen_I[0]);
            GreenI.assign(Portra_400NCCDGreen_I,
                          Portra_400NCCDGreen_I + nGreen);
            GreenB.assign(Portra_400NCCDGreen_B,
                          Portra_400NCCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Portra_400NCCDBlue_I)
                                 / sizeof(Portra_400NCCDBlue_I[0]);
            BlueI.assign(Portra_400NCCDBlue_I, Portra_400NCCDBlue_I + nBlue);
            BlueB.assign(Portra_400NCCDBlue_B, Portra_400NCCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Portra_400VCCD")
        {
            const size_t nRed
                = sizeof(Portra_400VCCDRed_I) / sizeof(Portra_400VCCDRed_I[0]);
            RedI.assign(Portra_400VCCDRed_I, Portra_400VCCDRed_I + nRed);
            RedB.assign(Portra_400VCCDRed_B, Portra_400VCCDRed_B + nRed);
            const size_t nGreen = sizeof(Portra_400VCCDGreen_I)
                                  / sizeof(Portra_400VCCDGreen_I[0]);
            GreenI.assign(Portra_400VCCDGreen_I,
                          Portra_400VCCDGreen_I + nGreen);
            GreenB.assign(Portra_400VCCDGreen_B,
                          Portra_400VCCDGreen_B + nGreen);
            const size_t nBlue = sizeof(Portra_400VCCDBlue_I)
                                 / sizeof(Portra_400VCCDBlue_I[0]);
            BlueI.assign(Portra_400VCCDBlue_I, Portra_400VCCDBlue_I + nBlue);
            BlueB.assign(Portra_400VCCDBlue_B, Portra_400VCCDBlue_B + nBlue);
            color = true;
        }
    else if (filmName == "Portra_800CD")
        {
            const size_t nRed
                = sizeof(Portra_800CDRed_I) / sizeof(Portra_800CDRed_I[0]);
            RedI.assign(Portra_800CDRed_I, Portra_800CDRed_I + nRed);
            RedB.assign(Portra_800CDRed_B, Portra_800CDRed_B + nRed);
            const size_t nGreen
                = sizeof(Portra_800CDGreen_I) / sizeof(Portra_800CDGreen_I[0]);
            GreenI.assign(Portra_800CDGreen_I, Portra_800CDGreen_I + nGreen);
            GreenB.assign(Portra_800CDGreen_B, Portra_800CDGreen_B + nGreen);
            const size_t nBlue
                = sizeof(Portra_800CDBlue_I) / sizeof(Portra_800CDBlue_I[0]);
            BlueI.assign(Portra_800CDBlue_I, Portra_800CDBlue_I + nBlue);
            BlueB.assign(Portra_800CDBlue_B, Portra_800CDBlue_B + nBlue);
            color = true;
        }
    else
        return false;

    return true;
}

} // namespace lux2
