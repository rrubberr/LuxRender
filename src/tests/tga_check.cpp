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
// Verifies the TGA writer/reader: round-trips for RGB/RGBA, and reader
// coverage for paletted, 15/16-bit, RLE, and no-alpha 32-bit files built
// byte-by-byte.

#include "core/imageio/tgaio.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace lux2;

namespace
{

    int g_failures = 0;

    void Check(bool cond, const char *what)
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

    FILE *OpenOut(const char *name)
    {
        FILE *f = fopen(name, "wb");
        if (!f)
        {
            std::cerr << "  FAIL: cannot create '" << name << "'" << std::endl;
            ++g_failures;
        }
        return f;
    }

    // Write an 18-byte TGA header.
    void WriteHeader(FILE *f, int type, int w, int h, int bpp, int desc,
                     int mapOrigin = 0, int mapLen = 0, int mapEntry = 0)
    {
        std::uint8_t header[18] = {0};
        header[1] = (mapLen > 0) ? 1 : 0;
        header[2] = static_cast<std::uint8_t>(type);
        header[3] = static_cast<std::uint8_t>(mapOrigin & 0xff);
        header[4] = static_cast<std::uint8_t>((mapOrigin >> 8) & 0xff);
        header[5] = static_cast<std::uint8_t>(mapLen & 0xff);
        header[6] = static_cast<std::uint8_t>((mapLen >> 8) & 0xff);
        header[7] = static_cast<std::uint8_t>(mapEntry);
        header[12] = static_cast<std::uint8_t>(w & 0xff);
        header[13] = static_cast<std::uint8_t>((w >> 8) & 0xff);
        header[14] = static_cast<std::uint8_t>(h & 0xff);
        header[15] = static_cast<std::uint8_t>((h >> 8) & 0xff);
        header[16] = static_cast<std::uint8_t>(bpp);
        header[17] = static_cast<std::uint8_t>(desc);
        fwrite(header, 1, sizeof(header), f);
    }

    // Paletted 8-bit, 2x1 top-down. Palette entries are BGR on disk:
    // entry0 = (B=255,G=0,R=0) -> blue; entry1 = (B=0,G=0,R=255) -> red.
    void CheckPaletted()
    {
        FILE *f = OpenOut("tga_palette.tga");
        if (!f)
            return;
        WriteHeader(f, 1, 2, 1, 8, 0x20, 0, 2, 24);
        const std::uint8_t body[] = {255, 0, 0, 0, 0, 255, 0, 1};
        fwrite(body, 1, sizeof(body), f);
        fclose(f);

        ImageData img;
        Check(ReadTgaImage("tga_palette.tga", &img) && img.Channels() == 3,
              "paletted reads");
        if (img.Channels() == 3)
        {
            Check(img.GetUChar(0, 0, 0) == 0 && img.GetUChar(0, 0, 2) == 255,
                  "palette px0 = blue");
            Check(img.GetUChar(1, 0, 0) == 255 && img.GetUChar(1, 0, 2) == 0,
                  "palette px1 = red");
        }
    }

    // Palette origin=250, length=8: entries past index 255 must be skipped
    // without writing out of bounds.
    void CheckPaletteOriginOverflow()
    {
        FILE *f = OpenOut("tga_palette_origin.tga");
        if (!f)
            return;
        WriteHeader(f, 1, 1, 1, 8, 0x20, 250, 8, 24);
        std::uint8_t map[8 * 3] = {0};
        for (int i = 0; i < 8; ++i)
            map[i * 3] = static_cast<std::uint8_t>(i + 1);
        fwrite(map, 1, sizeof(map), f);
        const std::uint8_t body[] = {250};
        fwrite(body, 1, 1, f);
        fclose(f);

        ImageData img;
        // First byte of entry 250 is blue -> channel 2.
        Check(ReadTgaImage("tga_palette_origin.tga", &img) &&
                  img.GetUChar(0, 0, 2) == 1,
              "palette origin overflow safe");
    }

    // 15-bit truecolor: pure red (0x7C00), pure green (0x03E0).
    void CheckFifteenBit()
    {
        FILE *f = OpenOut("tga_15bit.tga");
        if (!f)
            return;
        WriteHeader(f, 2, 2, 1, 15, 0x20);
        const std::uint8_t body[] = {0x00, 0x7C, 0xE0, 0x03};
        fwrite(body, 1, sizeof(body), f);
        fclose(f);

        ImageData img;
        Check(ReadTgaImage("tga_15bit.tga", &img) && img.Channels() == 3,
              "15-bit reads");
        if (img.Channels() == 3)
        {
            Check(img.GetUChar(0, 0, 0) == 255 && img.GetUChar(0, 0, 1) == 0 &&
                      img.GetUChar(0, 0, 2) == 0,
                  "15-bit red");
            Check(img.GetUChar(1, 0, 0) == 0 && img.GetUChar(1, 0, 1) == 255 &&
                      img.GetUChar(1, 0, 2) == 0,
                  "15-bit green");
        }
    }

    // 16-bit grayscale: gray byte first, alpha byte second.
    void CheckSixteenBitGray()
    {
        FILE *f = OpenOut("tga_16bit_gray.tga");
        if (!f)
            return;
        WriteHeader(f, 3, 2, 1, 16, 0x20);
        const std::uint8_t body[] = {100, 0, 200, 0};
        fwrite(body, 1, sizeof(body), f);
        fclose(f);

        ImageData img;
        Check(ReadTgaImage("tga_16bit_gray.tga", &img) && img.Channels() == 1,
              "16-bit gray reads");
        if (img.Channels() == 1)
            Check(img.GetUChar(0, 0, 0) == 100 && img.GetUChar(1, 0, 0) == 200,
                  "16-bit gray values");
    }

    // 16-bit truecolor with the alpha bit set: opaque red.
    void CheckSixteenBitAlpha()
    {
        FILE *f = OpenOut("tga_16bit_rgba.tga");
        if (!f)
            return;
        WriteHeader(f, 2, 1, 1, 16, 0x28);
        const std::uint8_t body[] = {0x00, 0xFC};
        fwrite(body, 1, sizeof(body), f);
        fclose(f);

        ImageData img;
        Check(ReadTgaImage("tga_16bit_rgba.tga", &img) && img.Channels() == 4,
              "16-bit RGBA reads");
        if (img.Channels() == 4)
            Check(img.GetUChar(0, 0, 0) == 255 && img.GetUChar(0, 0, 3) == 255,
                  "16-bit alpha bit");
    }

    // RLE truecolor 24-bit: run of 2 (B=0,G=0,R=255)=red + raw (255,0,0)=blue.
    void CheckRle()
    {
        FILE *f = OpenOut("tga_rle.tga");
        if (!f)
            return;
        WriteHeader(f, 10, 3, 1, 24, 0x00);
        const std::uint8_t body[] = {0x81, 0, 0, 255, 0x00, 255, 0, 0};
        fwrite(body, 1, sizeof(body), f);
        fclose(f);

        ImageData img;
        Check(ReadTgaImage("tga_rle.tga", &img) && img.Channels() == 3,
              "RLE reads");
        if (img.Channels() == 3)
        {
            Check(img.GetUChar(0, 0, 0) == 255 && img.GetUChar(1, 0, 0) == 255,
                  "RLE run red");
            Check(img.GetUChar(2, 0, 2) == 255, "RLE raw blue");
        }
    }

    // 32-bit truecolor declaring no alpha loads as RGB (no OOB write).
    void CheckThirtyTwoBitNoAlpha()
    {
        FILE *f = OpenOut("tga_32bit_noalpha.tga");
        if (!f)
            return;
        WriteHeader(f, 2, 1, 1, 32, 0x20);
        const std::uint8_t body[] = {0, 0, 255, 0};
        fwrite(body, 1, sizeof(body), f);
        fclose(f);

        ImageData img;
        Check(ReadTgaImage("tga_32bit_noalpha.tga", &img) &&
                  img.Channels() == 3 && img.GetUChar(0, 0, 0) == 255,
              "32-bit no-alpha -> RGB");
    }

    // Writer/reader round-trip, RGB.
    void CheckRgbRoundTrip()
    {
        const int w = 7, h = 5;
        std::vector<RGBColor> pixels(size_t(w) * h);
        std::vector<float> alpha(size_t(w) * h, 1.f);
        for (int i = 0; i < w * h; ++i)
            pixels[i] = RGBColor(float(i) / 34.f, 0.5f, 1.f - float(i) / 34.f);

        Check(WriteTgaImage(2, "tga_rt_rgb.tga", pixels, alpha, w, h, w, h, 0, 0),
              "TGA write RGB");
        ImageData img;
        bool ok = ReadTgaImage("tga_rt_rgb.tga", &img) && img.Width() == w &&
                  img.Height() == h && img.Channels() == 3;
        Check(ok, "RGB round-trip header");
        if (ok)
        {
            bool px = true;
            for (int i = 0; i < w * h; ++i)
                for (int c = 0; c < 3; ++c)
                    px = px && std::abs(int(img.GetUChar(i % w, i / w, c)) -
                                        int(pixels[i][c] * 255.f)) <= 2;
            Check(px, "RGB round-trip pixels within tolerance");
        }
    }

    // Writer/reader round-trip, RGBA with non-opaque alpha.
    void CheckRgbaRoundTrip()
    {
        const int w = 4, h = 3;
        std::vector<RGBColor> pixels(size_t(w) * h);
        std::vector<float> alpha(size_t(w) * h);
        for (int i = 0; i < w * h; ++i)
        {
            pixels[i] = RGBColor(0.2f, 0.6f, 0.9f);
            alpha[i] = 0.5f + float(i) / float(w * h) * 0.5f;
        }

        Check(WriteTgaImage(3, "tga_rt_rgba.tga", pixels, alpha, w, h, w, h, 0, 0),
              "TGA write RGBA");
        ImageData img;
        bool ok = ReadTgaImage("tga_rt_rgba.tga", &img) && img.Channels() == 4;
        Check(ok, "RGBA round-trip (4 channels)");
        if (ok)
        {
            bool px = true, a = true;
            for (int i = 0; i < w * h; ++i)
            {
                for (int c = 0; c < 3; ++c)
                    px = px && std::abs(int(img.GetUChar(i % w, i / w, c)) -
                                        int(pixels[i][c] * 255.f)) <= 2;
                a = a && std::abs(int(img.GetUChar(i % w, i / w, 3)) -
                                  int(alpha[i] * 255.f)) <= 2;
            }
            Check(px, "RGBA round-trip pixels within tolerance");
            Check(a, "RGBA round-trip alpha (0.5..1.0) within tolerance");
        }
    }

} // namespace

int main()
{
    CheckPaletted();
    CheckPaletteOriginOverflow();
    CheckFifteenBit();
    CheckSixteenBitGray();
    CheckSixteenBitAlpha();
    CheckRle();
    CheckThirtyTwoBitNoAlpha();
    CheckRgbRoundTrip();
    CheckRgbaRoundTrip();

    if (g_failures != 0)
    {
        std::cerr << g_failures << " TGA check(s) FAILED" << std::endl;
        return 1;
    }
    std::cout << "All TGA checks passed" << std::endl;
    return 0;
}
