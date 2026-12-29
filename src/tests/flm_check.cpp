/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 ***************************************************************************/

// Phase A verification for the FLM I/O module (film/flmio). Exercises the
// scalar helpers, the gzip framing round-trip, and header +
// parameter record serialization. No film or scene required.

#include "film/flmio.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace lux2;
using namespace lux2::flmio;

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

// The scalar helpers write raw little-endian bytes on the LE host.
void
TestScalarIO()
{
    std::cout << "[scalar IO]" << std::endl;
    std::ostringstream os(std::ios::binary | std::ios::out);
    WriteU32(os, 0x01020304u);
    const std::string b = os.str();
    Check(b.size() == 4, "u32 writes 4 bytes");
    Check(b[0] == '\x04' && b[1] == '\x03' && b[2] == '\x02' && b[3] == '\x01',
          "u32 is little-endian");

    std::istringstream is(b, std::ios::binary | std::ios::in);
    std::uint32_t v = 0;
    Check(ReadU32(is, v) && v == 0x01020304u, "u32 round-trips");
}

// A large, compressible payload must survive the gzip framing intact.
void
TestGzipRoundTrip()
{
    std::cout << "[gzip round-trip]" << std::endl;
    std::ostringstream os(std::ios::binary | std::ios::out);
    {
        GzipWriter gw(os, 4);
        Check(gw.ok(), "writer initialized");
        // A run of repeated floats compresses well; also mix in a pattern.
        for (int i = 0; i < 100000; ++i)
            {
                const float f = static_cast<float>(i % 7);
                gw.write(&f, sizeof f);
            }
    } // dtor finalizes the gzip stream

    const std::string compressed = os.str();
    Check(compressed.size() < 400000, "gzip actually compresses");
    // gzip magic: 0x1f 0x8b.
    Check(compressed.size() >= 2
              && static_cast<unsigned char>(compressed[0]) == 0x1f
              && static_cast<unsigned char>(compressed[1]) == 0x8b,
          "output is a gzip container");

    std::istringstream is(compressed, std::ios::binary | std::ios::in);
    GzipReader gr(is);
    Check(gr.ok(), "reader initialized");
    bool allMatch = true;
    for (int i = 0; i < 100000; ++i)
        {
            float f = -1.f;
            if (!gr.read(&f, sizeof f) || f != static_cast<float>(i % 7))
                {
                    allMatch = false;
                    break;
                }
        }
    Check(allMatch, "decompressed payload matches");
    Check(gr.ok(), "reader stays ok after full read");
}

// Header + parameters (float, double, string) must round-trip exactly.
void
TestHeaderRoundTrip()
{
    std::cout << "[header round-trip]" << std::endl;
    Header h;
    h.xRes = 640;
    h.yRes = 480;
    h.numGroups = 2;
    h.numConfigs = 1;
    h.bufferTypes = { kBufPerPixel };
    h.params.push_back({ kParamFloat, 12, 0, 3.5f, "" });
    h.params.push_back({ kParamDouble, 13, 0, 3.14159265358979, "" });
    h.params.push_back({ kParamString, 14, 1, 0.0, "camera_response.dat" });
    h.params.push_back({ kParamString, 15, 0, 0.0, "" }); // empty string

    std::ostringstream os(std::ios::binary | std::ios::out);
    {
        GzipWriter gw(os, 4);
        WriteHeader(gw, h);
    }

    std::istringstream is(os.str(), std::ios::binary | std::ios::in);
    GzipReader gr(is);
    Header r;
    Check(ReadHeader(gr, r), "header reads back");
    Check(r.xRes == 640 && r.yRes == 480, "resolution preserved");
    Check(r.numGroups == 2 && r.numConfigs == 1, "group/config counts kept");
    Check(r.bufferTypes.size() == 1 && r.bufferTypes[0] == kBufPerPixel,
          "buffer type preserved");
    Check(r.params.size() == 4, "param count preserved");
    if (r.params.size() == 4)
        {
            Check(std::fabs(r.params[0].fval - 3.5f) < 1e-6f
                      && r.params[0].id == 12,
                  "float param round-trips");
            Check(std::fabs(r.params[1].fval - 3.14159265358979) < 1e-12
                      && r.params[1].type == kParamDouble,
                  "double param round-trips");
            Check(r.params[2].sval == "camera_response.dat"
                      && r.params[2].index == 1,
                  "string param round-trips");
            Check(r.params[3].sval.empty(), "empty string round-trips");
        }
}

// A stream that does not start with the FLM magic must be rejected.
void
TestBadMagic()
{
    std::cout << "[bad magic rejection]" << std::endl;
    // Build a valid gzip stream whose first int is wrong.
    std::ostringstream os2(std::ios::binary | std::ios::out);
    {
        GzipWriter gw(os2, 4);
        const std::int32_t bogus = 0x12345678;
        gw.write(&bogus, sizeof bogus);
    }
    std::istringstream is(os2.str(), std::ios::binary | std::ios::in);
    GzipReader gr(is);
    Header r;
    Check(!ReadHeader(gr, r), "bad magic is rejected");
}

} // namespace

int
main()
{
    TestScalarIO();
    TestGzipRoundTrip();
    TestHeaderRoundTrip();
    TestBadMagic();

    if (g_failures == 0)
        {
            std::cout << "ALL FLM IO CHECKS PASSED" << std::endl;
            return 0;
        }
    std::cerr << g_failures << " FLM IO CHECK(S) FAILED" << std::endl;
    return 1;
}
