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

#include "textures/tabulateddata.h"
#include "textures/irregulardata.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/error.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace lux2
{

    namespace
    {

        // Wavelength unit conversions.
        float EvToLambda(float eV)
        {
            return (4.135667e-15f * 299792458.f * 1e9f) / eV;
        }
        float UmToLambda(float um) { return um * 1000.f; }
        float InvCmToLambda(float invcm) { return 1e7f / invcm; }
        float NmToLambda(float nm) { return nm; }

        // Skip whitespace starting at pos; returns the new index.
        std::size_t SkipWs(const std::string &s, std::size_t pos)
        {
            while (pos < s.size() &&
                   std::isspace(static_cast<unsigned char>(s[pos])))
                ++pos;
            return pos;
        }

        // Match `\d*\.?\d+(?:[eE]-?\d+)?` at pos. On success store and advance end.
        bool MatchFloat(const std::string &s, std::size_t pos, bool allowSign,
                        float *value, std::size_t *end)
        {
            const std::size_t start = pos;
            if (allowSign && pos < s.size() && s[pos] == '-')
                ++pos;

            const std::size_t digitsStart = pos;
            while (pos < s.size() &&
                   std::isdigit(static_cast<unsigned char>(s[pos])))
                ++pos;
            const bool intDigits = pos > digitsStart;

            bool fracDigits = false;
            if (pos < s.size() && s[pos] == '.')
            {
                ++pos;
                const std::size_t fStart = pos;
                while (pos < s.size() &&
                       std::isdigit(static_cast<unsigned char>(s[pos])))
                    ++pos;
                fracDigits = pos > fStart;
            }

            // The pattern requires at least one digit (before or after the dot).
            if (!intDigits && !fracDigits)
                return false;

            // Optional exponent: [eE]-?\d+
            if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E'))
            {
                std::size_t e = pos + 1;
                if (e < s.size() && s[e] == '-')
                    ++e;
                const std::size_t expStart = e;
                while (e < s.size() &&
                       std::isdigit(static_cast<unsigned char>(s[e])))
                    ++e;
                if (e > expStart)
                    pos = e; // consume a well formed exponent only
            }

            const std::string token = s.substr(start, pos - start);
            *value = static_cast<float>(std::strtod(token.c_str(), nullptr));
            *end = pos;
            return true;
        }

        // Match the separator `(\s*[,;]\s*|\s+)` at pos. Returns false if no
        // separator is present (two numbers jammed together are rejected).
        bool MatchSep(const std::string &s, std::size_t pos, std::size_t *end)
        {
            std::size_t p = SkipWs(s, pos);
            if (p < s.size() && (s[p] == ',' || s[p] == ';'))
            {
                *end = SkipWs(s, p + 1);
                return true;
            }
            // Otherwise require at least one whitespace character.
            if (p > pos)
            {
                *end = p;
                return true;
            }
            return false;
        }

        // Try to parse a header line of `wavelength:\s*(eV|um|cm-1|nm) ... data:`.
        // On success set *unit and return true.
        bool MatchHeader(const std::string &s, std::string *unit)
        {
            const std::string key = "wavelength:";
            const std::size_t k = s.find(key);
            if (k == std::string::npos)
                return false;
            std::size_t pos = SkipWs(s, k + key.size());

            static const char *units[] = {"eV", "um", "cm-1", "nm"};
            std::string found;
            for (const char *u : units)
            {
                const std::size_t len = std::strlen(u);
                if (s.compare(pos, len, u) == 0)
                {
                    found = u;
                    pos += len;
                    break;
                }
            }
            if (found.empty())
                return false;

            // Separator then "data:".
            std::size_t sep;
            if (!MatchSep(s, pos, &sep))
                return false;
            pos = SkipWs(s, sep);
            const std::string dataKey = "data:";
            if (s.compare(pos, dataKey.size(), dataKey) != 0)
                return false;
            pos += dataKey.size();
            pos = SkipWs(s, pos);
            // A non empty tag must follow.
            if (pos >= s.size())
                return false;

            *unit = found;
            return true;
        }

    } // namespace

    std::shared_ptr<ColorTexture> TabulatedDataTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        const std::string filename =
            ctx.Params().FindOneString("filename", "");
        std::ifstream fs(filename.c_str());
        if (!fs.is_open())
        {
            LOG(LUX_ERROR, LUX_NOFILE)
                << "Unable to read spectral data file '" << filename << "'";
            const float defaultWl[] = {380.f, 720.f};
            const float defaultData[] = {1.f, 1.f};
            return std::make_shared<IrregularDataTexture>(defaultWl, defaultData, 2);
        }

        float (*toLambda)(float) = nullptr;
        std::vector<float> wl;
        std::vector<float> data;

        std::string line;
        bool parsingData = false;
        while (std::getline(fs, line).good())
        {
            if (!parsingData)
            {
                std::string unit;
                if (MatchHeader(line, &unit))
                {
                    if (unit == "eV")
                        toLambda = &EvToLambda;
                    else if (unit == "um")
                        toLambda = &UmToLambda;
                    else if (unit == "cm-1")
                        toLambda = &InvCmToLambda;
                    else
                        toLambda = &NmToLambda;
                    parsingData = true;
                    continue;
                }
            }

            // Try a two float sample line.
            std::size_t pos = SkipWs(line, 0);
            float a = 0.f, b = 0.f;
            std::size_t endA = 0, endSep = 0;
            const bool ok = MatchFloat(line, pos, /*allowSign=*/false, &a, &endA) &&
                            MatchSep(line, endA, &endSep) &&
                            MatchFloat(line, endSep, /*allowSign=*/true, &b, nullptr);
            if (!ok)
            {
                if (parsingData)
                    break; // data section ended
                continue;  // ignore unparseable preamble
            }

            parsingData = true;
            if (!toLambda)
            {
                LOG(LUX_INFO, LUX_NOERROR)
                    << "Unknown wavelength unit in '" << filename
                    << "', assuming nm.";
                toLambda = &NmToLambda;
            }
            wl.push_back(toLambda(a));
            data.push_back(b);
        }

        const std::size_t n = wl.size();
        if (n < 2)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Unable to read data file '" << filename
                << "' or insufficient data";
            const float defaultWl[] = {380.f, 720.f};
            const float defaultData[] = {1.f, 1.f};
            return std::make_shared<IrregularDataTexture>(defaultWl, defaultData, 2);
        }

        // Possibly reorder so wavelength is increasing.
        if (wl.front() > wl.back())
        {
            std::reverse(wl.begin(), wl.end());
            std::reverse(data.begin(), data.end());
        }

        if (wl.front() > WAVELENGTH_END || wl.back() < WAVELENGTH_START)
        {
            LOG(LUX_ERROR, LUX_RANGE)
                << "Spectral data file '" << filename
                << "' does not contain data in the visible spectrum ("
                << WAVELENGTH_START << '-' << WAVELENGTH_END << "nm)";
            const float defaultWl[] = {380.f, 720.f};
            const float defaultData[] = {1.f, 1.f};
            return std::make_shared<IrregularDataTexture>(defaultWl, defaultData, 2);
        }

        if (wl.front() > WAVELENGTH_START || wl.back() < WAVELENGTH_END)
        {
            LOG(LUX_INFO, LUX_CONSISTENCY)
                << "Spectral data file '" << filename
                << "' does not cover the entire visible spectrum ("
                << WAVELENGTH_START << '-' << WAVELENGTH_END << "nm): "
                << wl.front() << '-' << wl.back()
                << "nm, this may yield unintended results.";
        }

        const float resolution = (wl.back() - wl.front()) / float(n - 1);
        return std::make_shared<IrregularDataTexture>(wl.data(), data.data(), n,
                                                      resolution);
    }

    LUX2_REGISTER_COLOR_TEXTURE(TabulatedDataTexture, "tabulateddata");

} // namespace lux2
