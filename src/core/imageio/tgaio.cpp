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

#include "core/imageio/tgaio.h"

#include "core/error.h"

#include <enoki/array.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace lux2
{
    namespace
    {

        // TGA image types (header byte 2).
        enum TgaImageType
        {
            TGA_TYPE_COLORMAPPED = 1,
            TGA_TYPE_TRUECOLOR = 2,
            TGA_TYPE_GRAYSCALE = 3,
            TGA_TYPE_COLORMAPPED_RLE = 9,
            TGA_TYPE_TRUECOLOR_RLE = 10,
            TGA_TYPE_GRAYSCALE_RLE = 11
        };

        // Image descriptor bits.
        enum
        {
            TGA_DESC_ALPHA_BITS = 0x0F,     // alpha depth in the frame buffer
            TGA_DESC_RIGHT_TO_LEFT = 0x10,  // pixels start at the right edge
            TGA_DESC_TOP_DOWN = 0x20,
            TGA_DESC_EXTENT = 0x80
        };

        std::uint16_t ReadLE16(const std::uint8_t *p)
        {
            return std::uint16_t(p[0]) | (std::uint16_t(p[1]) << 8);
        }

        // Expand a packed 5 bit component to 8 bits.
        std::uint8_t Extend5(std::uint8_t v)
        {
            return std::uint8_t((v * 255u + 15u) / 31u);
        }

        // Unpack a 15/16-bit little-endian pixel into RGB(A). The high bit of
        // the second byte is the alpha flag when out has 4 channels.
        void UnpackPacked16(const std::uint8_t *src, std::uint8_t *out,
                            int outChannels)
        {
            const std::uint16_t v = ReadLE16(src);
            const std::uint8_t r = Extend5(std::uint8_t((v >> 10) & 0x1f));
            const std::uint8_t g = Extend5(std::uint8_t((v >> 5) & 0x1f));
            const std::uint8_t b = Extend5(std::uint8_t(v & 0x1f));
            out[0] = r;
            out[1] = g;
            out[2] = b;
            if (outChannels == 4)
                out[3] = (v & 0x8000) ? 255 : 0;
        }

        // Copy one pixel from file layout to ImageData layout. Truecolor and
        // palette data is stored BGR(A); grayscale is a straight copy.
        void StorePixel(const std::uint8_t *src, int inBpp,
                        std::uint8_t *dst, int outChannels)
        {
            if (inBpp == 1)
            {
                dst[0] = src[0];
                return;
            }
            if (inBpp == 2)
            {
                UnpackPacked16(src, dst, outChannels);
                return;
            }
            dst[0] = src[2]; // R from B
            dst[1] = src[1];
            dst[2] = src[0]; // B from R
            if (inBpp == 4 && outChannels == 4)
                dst[3] = src[3];
        }

        std::uint8_t ClampByte(float v)
        {
            return static_cast<std::uint8_t>(enoki::clamp(255.f * v, 0.f, 255.f));
        }

    } // namespace

    bool WriteTgaImage(int channeltype, const std::string &name,
                       const std::vector<RGBColor> &pixels,
                       const std::vector<float> &alpha,
                       int xPixelCount, int yPixelCount,
                       int xResolution, int yResolution,
                       int xPixelStart, int yPixelStart)
    {
        if (xResolution <= 0 || yResolution <= 0)
        {
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Cannot write TGA file '" << name << "': empty image";
            return false;
        }
        if (channeltype != 0 && channeltype != 2 && channeltype != 3)
        {
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Cannot write TGA file '" << name
                << "': unsupported channel type " << channeltype;
            return false;
        }

        FILE *fp = fopen(name.c_str(), "wb");
        if (!fp)
        {
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Cannot open file '" << name << "' for output";
            return false;
        }

        const int channels = channeltype + 1; // 1 (gray), 3 (RGB), 4 (RGBA)
        const int bpp = channels * 8;

        std::uint8_t header[18] = {0};
        header[2] = (channeltype == 0) ? TGA_TYPE_GRAYSCALE : TGA_TYPE_TRUECOLOR;
        header[12] = static_cast<std::uint8_t>(xResolution & 0xff);
        header[13] = static_cast<std::uint8_t>((xResolution >> 8) & 0xff);
        header[14] = static_cast<std::uint8_t>(yResolution & 0xff);
        header[15] = static_cast<std::uint8_t>((yResolution >> 8) & 0xff);
        header[16] = static_cast<std::uint8_t>(bpp);
        // Top-to-bottom-left-to-right; record the alpha depth for RGBA.
        // Pixel data is BGR(A) per the format.
        header[17] = TGA_DESC_TOP_DOWN | (channeltype == 3 ? 8 : 0);

        if (fwrite(header, sizeof(header), 1, fp) != 1)
        {
            fclose(fp);
            LOG(LUX_SEVERE, LUX_SYSTEM)
                << "Error writing TGA header to '" << name << "'";
            return false;
        }

        // One full width row, zero padded outside the crop window.
        std::vector<std::uint8_t> row(std::size_t(xResolution) * channels, 0);

        auto writeZeroRow = [&]()
        {
            std::fill(row.begin(), row.end(), 0);
            return fwrite(row.data(), 1, row.size(), fp) == row.size();
        };

        for (int y = 0; y < yPixelStart; ++y)
        {
            if (!writeZeroRow())
            {
                fclose(fp);
                LOG(LUX_SEVERE, LUX_SYSTEM)
                    << "Error writing TGA file '" << name << "'";
                return false;
            }
        }

        for (int y = 0; y < yPixelCount; ++y)
        {
            std::fill(row.begin(), row.end(), 0);
            std::uint8_t *p = row.data() + std::size_t(xPixelStart) * channels;
            for (int x = 0; x < xPixelCount; ++x)
            {
                const std::size_t src = std::size_t(x) + std::size_t(y) * xPixelCount;
                if (channeltype == 0)
                {
                    p[0] = ClampByte(pixels[src].Y());
                }
                else
                {
                    const RGBColor &c = pixels[src];
                    // TGA stores BGR.
                    p[0] = ClampByte(c[2]);
                    p[1] = ClampByte(c[1]);
                    p[2] = ClampByte(c[0]);
                    if (channeltype == 3)
                        p[3] = ClampByte(alpha[src]);
                }
                p += channels;
            }
            if (fwrite(row.data(), 1, row.size(), fp) != row.size())
            {
                fclose(fp);
                LOG(LUX_SEVERE, LUX_SYSTEM)
                    << "Error writing TGA file '" << name << "'";
                return false;
            }
        }

        for (int y = yPixelStart + yPixelCount; y < yResolution; ++y)
        {
            if (!writeZeroRow())
            {
                fclose(fp);
                LOG(LUX_SEVERE, LUX_SYSTEM)
                    << "Error writing TGA file '" << name << "'";
                return false;
            }
        }

        fclose(fp);
        return true;
    }

    bool ReadTgaImage(const std::string &name, ImageData *out)
    {
        FILE *fp = fopen(name.c_str(), "rb");
        if (!fp)
        {
            LOG(LUX_ERROR, LUX_NOFILE)
                << "Unable to open image file '" << name << "'";
            return false;
        }

        std::uint8_t header[18];
        if (fread(header, sizeof(header), 1, fp) != 1)
        {
            fclose(fp);
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Cannot read image '" << name << "': truncated TGA header";
            return false;
        }

        const int idLength = header[0];
        const bool hasColorMap = header[1] != 0;
        const int imageType = header[2];
        // Color map specification: origin at 3-4, length at 5-6, entry size at 7.
        const int mapOrigin = ReadLE16(header + 3);
        const int mapLength = ReadLE16(header + 5);
        const int mapEntryBits = header[7];
        const int width = ReadLE16(header + 8 + 4);
        const int height = ReadLE16(header + 10 + 4);
        const int bpp = header[16];
        const int descriptor = header[17];

        const bool topDown = (descriptor & TGA_DESC_TOP_DOWN) != 0;
        // Descriptor bit 4 selects the horizontal start side; set means the
        // image is stored right-to-left and must be mirrored. Channel order
        // for truecolor/palette data is always BGR(A).
        const bool rightToLeft = (descriptor & TGA_DESC_RIGHT_TO_LEFT) != 0;

        auto badFile = [&](const char *reason, int value)
        {
            fclose(fp);
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Cannot read image '" << name << "': " << reason << " ("
                << value << ")";
            return false;
        };

        if (width <= 0 || height <= 0)
            return badFile("invalid TGA dimensions", width);
        if (idLength < 0)
            return badFile("invalid TGA ID length", idLength);

        const bool colormapped =
            imageType == TGA_TYPE_COLORMAPPED ||
            imageType == TGA_TYPE_COLORMAPPED_RLE;
        const bool truecolor = imageType == TGA_TYPE_TRUECOLOR ||
                               imageType == TGA_TYPE_TRUECOLOR_RLE;
        const bool grayscale = imageType == TGA_TYPE_GRAYSCALE ||
                               imageType == TGA_TYPE_GRAYSCALE_RLE;
        if (!colormapped && !truecolor && !grayscale)
            return badFile("unsupported TGA image type", imageType);

        const bool rle = imageType >= TGA_TYPE_COLORMAPPED_RLE;

        // Input bytes per pixel in the file body.
        int inBpp = 0;
        // Output channels in the ImageData buffer.
        int outChannels = 0;
        if (grayscale)
        {
            if (bpp != 8 && bpp != 16)
                return badFile("unsupported TGA gray bit depth", bpp);
            inBpp = (bpp + 7) / 8;
            outChannels = 1;
        }
        else if (truecolor)
        {
            if (bpp != 15 && bpp != 16 && bpp != 24 && bpp != 32)
                return badFile("unsupported TGA color bit depth", bpp);
            inBpp = (bpp + 7) / 8;
            const int alphaBits = descriptor & TGA_DESC_ALPHA_BITS;
            if (bpp == 15)
                outChannels = 3;
            else if (bpp == 16)
                outChannels = 4; // the single alpha bit becomes 0/255
            else
                outChannels = (alphaBits > 0) ? 4 : 3;
        }
        else
        {
            if (bpp != 8 && bpp != 16)
                return badFile("unsupported TGA indexed bit depth", bpp);
            inBpp = (bpp + 7) / 8;
            if (!hasColorMap || mapLength <= 0)
                return badFile("indexed TGA without a color map", imageType);
            if (mapEntryBits != 15 && mapEntryBits != 16 && mapEntryBits != 24 &&
                mapEntryBits != 32)
                return badFile("unsupported TGA color map entry size",
                               mapEntryBits);
            outChannels = (mapEntryBits == 15)
                              ? 3
                              : ((mapEntryBits == 16 || mapEntryBits == 32) ? 4 : 3);
        }

        // Skip the optional variable length image ID field.
        if (idLength > 0 && fseek(fp, idLength, SEEK_CUR) != 0)
        {
            fclose(fp);
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Cannot read image '" << name << "': truncated TGA ID field";
            return false;
        }

        // Read the palette as an outChannels LUT covering all 256 indices.
        std::vector<std::uint8_t> lut;
        if (colormapped)
        {
            const int mapEntryBytes = (mapEntryBits + 7) / 8;
            std::vector<std::uint8_t> mapData(std::size_t(mapLength) *
                                              mapEntryBytes);
            if (fread(mapData.data(), 1, mapData.size(), fp) != mapData.size())
            {
                fclose(fp);
                LOG(LUX_ERROR, LUX_BADFILE)
                    << "Cannot read image '" << name
                    << "': truncated TGA color map";
                return false;
            }

            lut.assign(std::size_t(256) * outChannels, 0);
            // Entries are addressed by an 8 bit index, so anything outside
            // [0, 256) is unreachable; skip it rather than write OOB.
            for (int i = 0; i < mapLength; ++i)
            {
                const int entry = mapOrigin + i;
                if (entry >= 256)
                    break;
                const std::uint8_t *src = mapData.data() + std::size_t(i) *
                                                                       mapEntryBytes;
                std::uint8_t *dst = lut.data() + std::size_t(entry) *
                                                     outChannels;
                if (mapEntryBits == 24 || mapEntryBits == 32)
                    StorePixel(src, mapEntryBytes, dst, outChannels);
                else
                    UnpackPacked16(src, dst, outChannels);
            }
        }

        const std::size_t pixelCount = std::size_t(width) * height;
        std::vector<std::uint8_t> buffer(pixelCount * outChannels, 0);

        auto placePixel = [&](std::size_t i, const std::uint8_t *src)
        {
            // File row index for the i'th stored pixel.
            const std::size_t fy = i / width;
            const std::size_t dy = topDown ? fy : (std::size_t(height) - 1 - fy);
            std::size_t x = i % width;
            if (rightToLeft)
                x = std::size_t(width) - 1 - x;
            std::uint8_t *dst = buffer.data() + (dy * width + x) * outChannels;
            if (colormapped)
            {
                // Index is 8 bit, or 16 bit little endian for 16 bpp files.
                const int idx = (inBpp == 1) ? src[0] : ReadLE16(src);
                if (idx < 256)
                    std::memcpy(dst, lut.data() + std::size_t(idx) * outChannels,
                                outChannels);
                // OOB indices leave the pixel black.
            }
            else if (outChannels == 1)
            {
                // Grayscale 8 bpp, or 16 bpp where the first byte carries
                // the gray value and the second the alpha bit.
                dst[0] = src[0];
            }
            else
            {
                StorePixel(src, inBpp, dst, outChannels);
            }
        };

        bool ok = true;
        if (!rle)
        {
            std::vector<std::uint8_t> rowBuf(std::size_t(width) * inBpp);
            for (std::size_t y = 0; y < std::size_t(height) && ok; ++y)
            {
                if (fread(rowBuf.data(), 1, rowBuf.size(), fp) != rowBuf.size())
                {
                    ok = false;
                    break;
                }
                for (int x = 0; x < width; ++x)
                    placePixel(y * width + x, rowBuf.data() + std::size_t(x) * inBpp);
            }
        }
        else
        {
            // An RLE packet expands to at most count pixels and never more
            // than count * (1 + inBpp) bytes.
            std::vector<std::uint8_t> comp(pixelCount * (std::size_t(inBpp) + 1));
            const std::size_t got = fread(comp.data(), 1, comp.size(), fp);
            std::size_t pos = 0;
            std::size_t produced = 0;
            std::uint8_t pixel[4] = {0};
            while (produced < pixelCount)
            {
                if (pos >= got)
                {
                    ok = false;
                    break;
                }
                const std::uint8_t control = comp[pos++];
                const int count = (control & 0x7f) + 1;
                const bool run = (control & 0x80) != 0;
                if (run)
                {
                    if (pos + std::size_t(inBpp) > got)
                    {
                        ok = false;
                        break;
                    }
                    std::memcpy(pixel, comp.data() + pos, inBpp);
                    pos += inBpp;
                    for (int k = 0; k < count && produced < pixelCount; ++k)
                        placePixel(produced++, pixel);
                }
                else
                {
                    const std::size_t bytes = std::size_t(count) * inBpp;
                    if (pos + bytes > got)
                    {
                        ok = false;
                        break;
                    }
                    for (int k = 0; k < count && produced < pixelCount; ++k)
                    {
                        placePixel(produced++, comp.data() + pos +
                                                       std::size_t(k) * inBpp);
                    }
                    pos += bytes;
                }
            }
        }

        fclose(fp);
        if (!ok)
        {
            LOG(LUX_ERROR, LUX_BADFILE)
                << "Cannot read image '" << name
                << "': truncated or corrupt TGA pixel data";
            return false;
        }

        *out = ImageData(width, height, ImageData::UNSIGNED_CHAR_TYPE,
                         outChannels, std::move(buffer));
        return true;
    }

} // namespace lux2
