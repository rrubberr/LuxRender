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

#ifndef LUX2_CORE_REGEX_H
#define LUX2_CORE_REGEX_H

// Direct scanning is exact and faster than <regex>.

#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

namespace lux2
{
    namespace parse
    {
        // \s+ prefix skip; returns the new index.
        inline std::size_t SkipWs(const std::string &s, std::size_t pos)
        {
            while (pos < s.size() &&
                   std::isspace(static_cast<unsigned char>(s[pos])))
                ++pos;
            return pos;
        }

        // Requires at least one whitespace character. Pattern: \s+
        inline bool MatchWs(const std::string &s, std::size_t pos,
                            std::size_t *end)
        {
            const std::size_t start = pos;
            while (pos < s.size() &&
                   std::isspace(static_cast<unsigned char>(s[pos])))
                ++pos;
            if (pos == start)
                return false;
            if (end)
                *end = pos;
            return true;
        }

        // Pattern: -?\d*\.?\d+(?:[eE][-+]?\d+)?
        // At least one digit is required before or after the dot.
        // A malformed exponent is left unconsumed.
        inline bool MatchFloat(const std::string &s, std::size_t pos,
                               bool allowSign, float *value,
                               std::size_t *end = nullptr)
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

            if (!intDigits && !fracDigits)
                return false;

            // Optional exponent [eE][-+]?\d+.
            if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E'))
            {
                std::size_t e = pos + 1;
                if (e < s.size() && (s[e] == '-' || s[e] == '+'))
                    ++e;
                const std::size_t expStart = e;
                while (e < s.size() &&
                       std::isdigit(static_cast<unsigned char>(s[e])))
                    ++e;
                if (e > expStart)
                    pos = e; // Well formed exponents only.
            }

            if (value)
                *value = static_cast<float>(
                    std::strtod(s.substr(start, pos - start).c_str(), nullptr));
            if (end)
                *end = pos;
            return true;
        }

        // Pattern \d+.
        inline bool MatchInt(const std::string &s, std::size_t pos, int *value,
                             std::size_t *end = nullptr)
        {
            const std::size_t start = pos;
            while (pos < s.size() &&
                   std::isdigit(static_cast<unsigned char>(s[pos])))
                ++pos;
            if (pos == start)
                return false;
            if (value)
                *value = std::atoi(s.substr(start, pos - start).c_str());
            if (end)
                *end = pos;
            return true;
        }

        // Separator \s*[,;]\s* or at least one whitespace character.
        inline bool MatchSep(const std::string &s, std::size_t pos,
                             std::size_t *end)
        {
            std::size_t p = SkipWs(s, pos);
            if (p < s.size() && (s[p] == ',' || s[p] == ';'))
            {
                if (end)
                    *end = SkipWs(s, p + 1);
                return true;
            }
            if (p > pos)
            {
                if (end)
                    *end = p;
                return true;
            }
            return false;
        }

        // Separator made of anything but digits or a dot [^.\d]+.
        inline bool MatchNonNumSep(const std::string &s, std::size_t pos,
                                   std::size_t *end)
        {
            const std::size_t start = pos;
            while (pos < s.size() &&
                   !std::isdigit(static_cast<unsigned char>(s[pos])) &&
                   s[pos] != '.')
                ++pos;
            if (pos == start)
                return false;
            if (end)
                *end = pos;
            return true;
        }

        // Case sensitive literal match at pos. \Qlit\E.
        inline bool MatchLiteral(const std::string &s, std::size_t pos,
                                 const std::string &lit, std::size_t *end)
        {
            if (s.compare(pos, lit.size(), lit) != 0)
                return false;
            if (end)
                *end = pos + lit.size();
            return true;
        }

        // Pattern .*<suffix>$ where the line carries one of the given suffixes
        // at end of string.
        inline std::size_t MatchSuffix(const std::string &s,
                                       const std::vector<std::string> &suffixes,
                                       std::size_t *prefixLen)
        {
            for (std::size_t i = 0; i < suffixes.size(); ++i)
            {
                const std::string &suf = suffixes[i];
                if (s.size() >= suf.size() &&
                    s.compare(s.size() - suf.size(), suf.size(), suf) == 0)
                {
                    if (prefixLen)
                        *prefixLen = s.size() - suf.size();
                    return i;
                }
            }
            return std::string::npos;
        }

        // Pattern \S+\s+graph where a whitespace free token is followed by the
        // literal "graph". Used for CRF function header lines.
        inline bool MatchGraphHeader(const std::string &s, std::size_t pos,
                                     std::string *name, std::size_t *end)
        {
            const std::size_t start = SkipWs(s, pos);
            std::size_t p = start;
            while (p < s.size() &&
                   !std::isspace(static_cast<unsigned char>(s[p])))
                ++p;
            if (p == start)
                return false;
            const std::size_t afterToken = p;
            if (!MatchWs(s, p, &p))
                return false;
            static const std::string graph = "graph";
            if (!MatchLiteral(s, p, graph, &p))
                return false;
            if (name)
                *name = s.substr(start, afterToken - start);
            if (end)
                *end = p;
            return true;
        }

        // Pattern \bKEY\s*=\s*(.*)$ is unanchored search for an assignment.
        inline bool MatchAssignment(const std::string &s, std::size_t pos,
                                    const std::string &key,
                                    std::string *value, std::size_t *end)
        {
            for (std::size_t p = pos; p < s.size(); ++p)
            {
                if (s[p] != key.front())
                    continue;
                // The key must not continue a longer token.
                if (p > 0 && !std::isspace(static_cast<unsigned char>(s[p - 1])))
                    continue;
                std::size_t q = 0;
                if (!MatchLiteral(s, p, key, &q))
                    continue;
                if (q < s.size() &&
                    !std::isspace(static_cast<unsigned char>(s[q])) &&
                    s[q] != '=')
                    continue;
                q = SkipWs(s, q);
                if (q >= s.size() || s[q] != '=')
                    continue;
                q = SkipWs(s, q + 1);
                std::size_t v = q;
                while (v < s.size() && s[v] != '\n')
                    ++v;
                if (value)
                    *value = s.substr(q, v - q);
                if (end)
                    *end = v;
                return true;
            }
            return false;
        }

        // KEY\s*=\s*(.*)$ must match exactly at pos.
        inline bool MatchAssignmentAt(const std::string &s, std::size_t pos,
                                      const std::string &key,
                                      std::string *value, std::size_t *end)
        {
            std::size_t q = 0;
            if (!MatchLiteral(s, pos, key, &q))
                return false;
            if (q < s.size() &&
                !std::isspace(static_cast<unsigned char>(s[q])) &&
                s[q] != '=')
                return false;
            q = SkipWs(s, q);
            if (q >= s.size() || s[q] != '=')
                return false;
            q = SkipWs(s, q + 1);
            std::size_t v = q;
            while (v < s.size() && s[v] != '\n')
                ++v;
            if (value)
                *value = s.substr(q, v - q);
            if (end)
                *end = v;
            return true;
        }

        // Search for three floats separated by whitespace runs.
        inline bool SearchFloatTriple(const std::string &s, float *a, float *b,
                                      float *c)
        {
            for (std::size_t pos = 0; pos < s.size(); ++pos)
            {
                std::size_t p;
                if (!MatchFloat(s, pos, false, a, &p))
                    continue;
                if (!MatchWs(s, p, &p))
                    continue;
                if (!MatchFloat(s, p, true, b, &p))
                    continue;
                if (!MatchWs(s, p, &p))
                    continue;
                if (MatchFloat(s, p, true, c, nullptr))
                    return true;
            }
            return false;
        }

        // All float tokens in s starting at pos in order.
        inline std::vector<float> CollectFloats(const std::string &s,
                                                std::size_t pos = 0)
        {
            std::vector<float> out;
            while (pos < s.size())
            {
                float v = 0.f;
                std::size_t end = pos;
                if (MatchFloat(s, pos, /*allowSign=*/true, &v, &end))
                {
                    out.push_back(v);
                    pos = end;
                }
                else
                {
                    ++pos;
                }
            }
            return out;
        }
    } // namespace parse
} // namespace lux2

#endif // LUX2_CORE_REGEX_H
