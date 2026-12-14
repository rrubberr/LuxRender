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

// TODO: Fleximage doesn't output to HDR yet!

// Reader/writer for the Radiance HDR (.hdr/.rgbe) format.

// The RGBE encoding and run-length scheme follow Greg Ward's "Real Pixels"
// format as implemented in the public domain reference by Bruce Walter
// (http://www.graphics.cornell.edu/~bjw/rgbe.html).

#include "core/imageio/hdrio.h"

#include "core/error.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace lux2
{

    namespace
    {

        // ------------------------------------------------------------------
        // RGBE <-> float conversion
        // ------------------------------------------------------------------

        // Convert one linear RGB triple to a 4 byte rgbe pixel.
        void FloatToRGBE(unsigned char rgbe[4], float red, float green,
                         float blue)
        {
            float v = red;
            if (green > v)
                v = green;
            if (blue > v)
                v = blue;

            if (!(v >= 1e-32f))
            {
                // Zero, NaN, subnormal, store an all zero pixel.
                rgbe[0] = rgbe[1] = rgbe[2] = rgbe[3] = 0;
                return;
            }

            int e = 0;
            v = std::frexpf(v, &e) * 256.f / v;

            // Clamp before narrowing.
            auto clampByte = [](float x) -> unsigned char
            {
                if (x <= 0.f)
                    return 0;
                if (x >= 255.f)
                    return 255;
                return static_cast<unsigned char>(x);
            };
            rgbe[0] = clampByte(red * v);
            rgbe[1] = clampByte(green * v);
            rgbe[2] = clampByte(blue * v);
            int exp = e + 128;
            if (exp < 0)
                exp = 0;
            else if (exp > 255)
                exp = 255;
            rgbe[3] = static_cast<unsigned char>(exp);
        }

        // Convert one rgbe pixel to linear RGB floats.
        void RGBEToFloat(float &red, float &green, float &blue,
                         const unsigned char rgbe[4])
        {
            if (rgbe[3] != 0)
            {
                const float f = std::ldexp(1.f, int(rgbe[3]) - (128 + 8));
                red = rgbe[0] * f;
                green = rgbe[1] * f;
                blue = rgbe[2] * f;
            }
            else
            {
                red = green = blue = 0.f;
            }
        }

        // ------------------------------------------------------------------
        // RLE
        // ------------------------------------------------------------------

        bool WriteBytesRLE(FILE *fp, const unsigned char *data, int numbytes)
        {
            const int MINRUNLENGTH = 4;
            int cur = 0;
            while (cur < numbytes)
            {
                int beg_run = cur;
                int run_count = 0, old_run_count = 0;
                // Find the next run of at least MINRUNLENGTH bytes.
                while (run_count < MINRUNLENGTH && beg_run < numbytes)
                {
                    beg_run += run_count;
                    old_run_count = run_count;
                    run_count = 1;
                    while (beg_run + run_count < numbytes &&
                           run_count < 127 &&
                           data[beg_run] == data[beg_run + run_count])
                        ++run_count;
                }
                // Emit a short run that precedes the next long run.
                if (old_run_count > 1 && old_run_count == beg_run - cur)
                {
                    const unsigned char buf[2] = {
                        static_cast<unsigned char>(128 + old_run_count),
                        data[cur]};
                    if (fwrite(buf, 1, 2, fp) != 2)
                        return false;
                    cur = beg_run;
                }
                // Emit literal bytes up to the start of the next run.
                while (cur < beg_run)
                {
                    int nonrun_count = beg_run - cur;
                    if (nonrun_count > 128)
                        nonrun_count = 128;
                    const unsigned char count =
                        static_cast<unsigned char>(nonrun_count);
                    if (fwrite(&count, 1, 1, fp) != 1)
                        return false;
                    if (fwrite(&data[cur], 1, nonrun_count, fp) !=
                        size_t(nonrun_count))
                        return false;
                    cur += nonrun_count;
                }
                // Emit the long run itself.
                if (run_count >= MINRUNLENGTH)
                {
                    const unsigned char buf[2] = {
                        static_cast<unsigned char>(128 + run_count),
                        data[beg_run]};
                    if (fwrite(buf, 1, 2, fp) != 2)
                        return false;
                    cur += run_count;
                }
            }
            return true;
        }

        // Write a single scanline of `scanline_width` RGB floats using RLE.
        bool WriteScanlineRLE(FILE *fp, const float *data, int scanline_width)
        {
            std::vector<unsigned char> buffer(size_t(scanline_width) * 4);
            const unsigned char header[4] = {
                2, 2,
                static_cast<unsigned char>(scanline_width >> 8),
                static_cast<unsigned char>(scanline_width & 0xFF)};
            if (fwrite(header, 1, 4, fp) != 4)
                return false;

            for (int i = 0; i < scanline_width; ++i)
            {
                unsigned char rgbe[4];
                FloatToRGBE(rgbe, data[3 * i], data[3 * i + 1],
                            data[3 * i + 2]);
                buffer[i] = rgbe[0];
                buffer[i + scanline_width] = rgbe[1];
                buffer[i + 2 * scanline_width] = rgbe[2];
                buffer[i + 3 * scanline_width] = rgbe[3];
            }
            // Each channel is RLE'd separately.
            for (int c = 0; c < 4; ++c)
                if (!WriteBytesRLE(fp, &buffer[size_t(c) * scanline_width],
                                   scanline_width))
                    return false;
            return true;
        }

        // Read `numpixels` (non-RLE) rgbe pixels into interleaved floats.
        bool ReadPixelsFlat(FILE *fp, float *data, int numpixels)
        {
            unsigned char rgbe[4];
            for (int i = 0; i < numpixels; ++i)
            {
                if (fread(rgbe, 1, 4, fp) != 4)
                    return false;
                RGBEToFloat(data[3 * i], data[3 * i + 1], data[3 * i + 2],
                            rgbe);
            }
            return true;
        }

        // Read one RLE'd scanline of `scanline_width` pixels.
        bool ReadScanlineRLE(FILE *fp, float *data, int scanline_width)
        {
            unsigned char rgbe[4];
            if (fread(rgbe, 1, 4, fp) != 4)
                return false;

            // Not RLE'd so decode this pixel flat, then the rest of the
            // scanline is also flat.
            if (rgbe[0] != 2 || rgbe[1] != 2 || (rgbe[2] & 0x80))
            {
                RGBEToFloat(data[0], data[1], data[2], rgbe);
                return ReadPixelsFlat(fp, data + 3, scanline_width - 1);
            }
            if ((int(rgbe[2]) << 8 | rgbe[3]) != scanline_width)
                return false;

            std::vector<unsigned char> buffer(size_t(scanline_width) * 4);
            unsigned char *ptr = buffer.data();
            for (int c = 0; c < 4; ++c)
            {
                unsigned char *const ptr_end =
                    buffer.data() + size_t(c + 1) * scanline_width;
                while (ptr < ptr_end)
                {
                    unsigned char buf[2];
                    if (fread(buf, 1, 2, fp) != 2)
                        return false;
                    int count;
                    if (buf[0] > 128)
                    {
                        // A run of identical values.
                        count = buf[0] - 128;
                        if (count == 0 || count > ptr_end - ptr)
                            return false;
                        while (count-- > 0)
                            *ptr++ = buf[1];
                    }
                    else
                    {
                        // Literal bytes.
                        count = buf[0];
                        if (count == 0 || count > ptr_end - ptr)
                            return false;
                        *ptr++ = buf[1];
                        if (--count > 0)
                        {
                            if (fread(ptr, 1, count, fp) != size_t(count))
                                return false;
                            ptr += count;
                        }
                    }
                }
            }
            // Deinterleave the four channel planes into RGB floats.
            for (int i = 0; i < scanline_width; ++i)
            {
                const unsigned char px[4] = {
                    buffer[i],
                    buffer[i + scanline_width],
                    buffer[i + 2 * scanline_width],
                    buffer[i + 3 * scanline_width]};
                RGBEToFloat(data[3 * i], data[3 * i + 1], data[3 * i + 2], px);
            }
            return true;
        }

    } // namespace

    bool ReadHdrImage(const std::string &name, ImageData *out)
    {
        FILE *fp = fopen(name.c_str(), "rb");
        if (!fp)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Cannot open HDR file '" << name << "'";
            return false;
        }

        // Header.
        char buf[256];
        int width = 0, height = 0;
        bool flipVertical = false;      // set when a "+Y" axis token is present
        bool flipHorizontal = false;    // set when a "-X" axis token is present
        bool foundFormat = false;
        bool ok = true;

        if (!fgets(buf, sizeof(buf), fp) || buf[0] != '#' || buf[1] != '?')
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "HDR file '" << name << "' is missing the '#?' magic token";
            ok = false;
        }

        // Scan header lines until the blank line that follows FORMAT.
        while (ok && fgets(buf, sizeof(buf), fp))
        {
            if (buf[0] == '\n' || buf[0] == '\0')
                break;
            if (strcmp(buf, "FORMAT=32-bit_rle_rgbe\n") == 0)
                foundFormat = true;
        }
        if (ok && !foundFormat)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "HDR file '" << name << "' has no FORMAT specifier";
            ok = false;
        }
        // The line that ended the header block must be blank.
        if (ok && strcmp(buf, "\n") != 0)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "HDR file '" << name
                << "' is missing a blank line after the FORMAT specifier";
            ok = false;
        }

        // Resolution line is two signed axis tokens around the dimensions,
        // e.g. "-Y 512 +X 512".
        int hw[2] = {0, 0};
        char tok1[8] = "", tok2[8] = "";
        if (ok && !fgets(buf, sizeof(buf), fp))
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "HDR file '" << name << "' is missing a resolution line";
            ok = false;
        }
        if (ok && sscanf(buf, "%7s %d %7s %d", tok1, &hw[0], tok2,
                         &hw[1]) != 4)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "HDR file '" << name
                << "' has an unparseable resolution line";
            ok = false;
        }

        if (ok)
        {
            // The signed axis tokens identify the orientation.
            const char *t1 = tok1, *t2 = tok2;
            const bool known =
                (!strcmp(t1, "-Y") && !strcmp(t2, "+X")) ||
                (!strcmp(t1, "-Y") && !strcmp(t2, "-X")) ||
                (!strcmp(t1, "+Y") && !strcmp(t2, "-X")) ||
                (!strcmp(t1, "+Y") && !strcmp(t2, "+X")) ||
                (!strcmp(t1, "+X") && !strcmp(t2, "-Y")) ||
                (!strcmp(t1, "+X") && !strcmp(t2, "+Y")) ||
                (!strcmp(t1, "-X") && !strcmp(t2, "+Y")) ||
                (!strcmp(t1, "-X") && !strcmp(t2, "-Y"));
            if (!known)
            {
                LOG(LUX_ERROR, LUX_BADFILE)
                    << "HDR file '" << name
                    << "' has an unrecognized resolution line";
                ok = false;
            }
            else
            {
                flipVertical = !strcmp(t1, "+Y") || !strcmp(t2, "+Y");
                flipHorizontal = !strcmp(t1, "-X") || !strcmp(t2, "-X");
                height = hw[0];
                width = hw[1];
            }
        }

        if (ok && (width <= 0 || height <= 0))
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "HDR file '" << name << "' has invalid dimensions "
                << width << "x" << height;
            ok = false;
        }
        // If the header was malformed, bail out now!
        if (!ok)
        {
            fclose(fp);
            return false;
        }

        // Pixels.

        // The stream is already positioned at the first pixel byte.
        std::vector<float> pixels(size_t(width) * height * 3);
        const bool useRLE = width >= 8 && width <= 0x7fff;
        for (int y = 0; ok && y < height; ++y)
        {
            float *row = &pixels[size_t(y) * width * 3];
            if (useRLE)
                ok = ReadScanlineRLE(fp, row, width);
            else
                ok = ReadPixelsFlat(fp, row, width);
        }
        fclose(fp);

        if (!ok)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Error reading pixel data from HDR file '" << name << "'";
            return false;
        }

        // Apply the flips implied by the axis tokens.
        if (flipHorizontal)
        {
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width / 2; ++x)
                    for (int c = 0; c < 3; ++c)
                    {
                        const size_t a = (size_t(y) * width + x) * 3 + c;
                        const size_t b =
                            (size_t(y) * width + (width - 1 - x)) * 3 + c;
                        std::swap(pixels[a], pixels[b]);
                    }
        }
        if (flipVertical)
        {
            for (int y = 0; y < height / 2; ++y)
                for (int x = 0; x < width; ++x)
                    for (int c = 0; c < 3; ++c)
                    {
                        const size_t a = (size_t(y) * width + x) * 3 + c;
                        const size_t b =
                            (size_t(height - 1 - y) * width + x) * 3 + c;
                        std::swap(pixels[a], pixels[b]);
                    }
        }

        std::vector<std::uint8_t> bytes(pixels.size() * sizeof(float));
        std::memcpy(bytes.data(), pixels.data(), bytes.size());
        *out = ImageData(width, height, ImageData::FLOAT_TYPE, 3,
                         std::move(bytes));
        return true;
    }

    bool WriteHdrImage(const std::string &name,
                       const std::vector<RGBColor> &pixels,
                       int xPixelCount, int yPixelCount,
                       int xResolution, int yResolution,
                       int xPixelStart, int yPixelStart)
    {
        if (xPixelCount <= 0 || yPixelCount <= 0 || xResolution <= 0 ||
            yResolution <= 0)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Invalid HDR output dimensions for '" << name << "'";
            return false;
        }

        FILE *fp = fopen(name.c_str(), "wb");
        if (!fp)
        {
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Cannot open HDR file '" << name << "' for output";
            return false;
        }

        // Minimal Radiance header.
        static const char *const header =
            "#?RADIANCE\n"
            "FORMAT=32-bit_rle_rgbe\n"
            "\n";
        if (fwrite(header, 1, strlen(header), fp) != strlen(header))
        {
            fclose(fp);
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Error writing HDR header for '" << name << "'";
            return false;
        }
        char resline[64];
        const int n = snprintf(resline, sizeof(resline), "-Y %d +X %d\n",
                               yResolution, xResolution);
        if (n <= 0 || fwrite(resline, 1, size_t(n), fp) != size_t(n))
        {
            fclose(fp);
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Error writing HDR resolution for '" << name << "'";
            return false;
        }

        // Build each full canvas scanline as floats.
        std::vector<float> row(size_t(xResolution) * 3);
        const bool useRLE = xResolution >= 8 && xResolution <= 0x7fff;
        bool ok = true;
        for (int y = 0; y < yResolution && ok; ++y)
        {
            std::fill(row.begin(), row.end(), 0.f);
            const int cy = y - yPixelStart;
            if (cy >= 0 && cy < yPixelCount)
            {
                for (int x = 0; x < xPixelCount; ++x)
                {
                    // Crop local column x lands on canvas column
                    // xPixelStart + x.
                    const int cx = xPixelStart + x;
                    if (cx < 0 || cx >= xResolution)
                        continue;
                    const RGBColor &c = pixels[size_t(cy) * xPixelCount + x];
                    float *dst = &row[size_t(cx) * 3];
                    dst[0] = c[0];
                    dst[1] = c[1];
                    dst[2] = c[2];
                }
            }
            if (useRLE)
                ok = WriteScanlineRLE(fp, row.data(), xResolution);
            else
            {
                // Encode the whole row then write it raw.
                std::vector<unsigned char> rgbe(size_t(xResolution) * 4);
                for (int i = 0; i < xResolution; ++i)
                    FloatToRGBE(&rgbe[size_t(i) * 4], row[3 * i], row[3 * i + 1],
                                row[3 * i + 2]);
                ok = fwrite(rgbe.data(), 1, rgbe.size(), fp) == rgbe.size();
            }
        }
        fclose(fp);

        if (!ok)
        {
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Error writing pixel data to HDR file '" << name << "'";
            return false;
        }
        return true;
    }

} // namespace lux2