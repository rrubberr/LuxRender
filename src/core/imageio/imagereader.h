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

#ifndef LUX2_IMAGEREADER_H
#define LUX2_IMAGEREADER_H

#include <cstdint>
#include <vector>

namespace lux2
{

// Typed image buffer returned by the EXR/PNG readers.
class ImageData
{
  public:
    enum PixelDataType
    {
        UNSIGNED_CHAR_TYPE,
        UNSIGNED_SHORT_TYPE,
        FLOAT_TYPE
    };

    ImageData() : width_(0), height_(0), type_(FLOAT_TYPE), noChannels_(0) {}

    ImageData(int width, int height, PixelDataType type, int noChannels,
              std::vector<std::uint8_t> &&data)
        : width_(width), height_(height), type_(type), noChannels_(noChannels),
          data_(std::move(data))
    {
    }

    int
    Width() const
    {
        return width_;
    }
    int
    Height() const
    {
        return height_;
    }
    int
    Channels() const
    {
        return noChannels_;
    }
    PixelDataType
    Type() const
    {
        return type_;
    }

    std::size_t
    BytesPerChannel() const
    {
        switch (type_)
            {
            case UNSIGNED_CHAR_TYPE:
                return 1;
            case UNSIGNED_SHORT_TYPE:
                return 2;
            case FLOAT_TYPE:
                return 4;
            }
        return 0;
    }

    const void *
    Data() const
    {
        return data_.data();
    }
    void *
    Data()
    {
        return data_.data();
    }

    // Pixel accessors, valid only when the type matches the accessor.
    unsigned char
    GetUChar(int x, int y, int c) const
    {
        return ChannelPtr<unsigned char>()[Index(x, y, c)];
    }
    unsigned short
    GetUShort(int x, int y, int c) const
    {
        return ChannelPtr<unsigned short>()[Index(x, y, c)];
    }
    float
    GetFloat(int x, int y, int c) const
    {
        return ChannelPtr<float>()[Index(x, y, c)];
    }

  private:
    std::size_t
    Index(int x, int y, int c) const
    {
        return (std::size_t(y) * width_ + x) * noChannels_ + c;
    }

    template <typename T>
    const T *
    ChannelPtr() const
    {
        return reinterpret_cast<const T *>(data_.data());
    }

    int width_, height_;
    PixelDataType type_;
    int noChannels_;
    std::vector<std::uint8_t> data_;
};

} // namespace lux2

#endif // LUX2_IMAGEREADER_H
