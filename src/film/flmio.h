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

#ifndef LUX2_FILM_FLMIO_H
#define LUX2_FILM_FLMIO_H

// Film binary serialization primitives.

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace lux2
{
    namespace flmio
    {
        // Legacy FLM magic number and format version.
        constexpr std::int32_t kMagic = 0xCEBCD816;
        constexpr std::int32_t kVersion = 0;

        // FlmParameterType values.
        enum ParamType : std::int32_t
        {
            kParamFloat = 0,
            kParamString = 1,
            kParamDouble = 2
        };

        // BufferType values.
        enum BufferType : std::int32_t
        {
            kBufPerPixel = 0,
            kBufPerScreen = 1,
            kBufPerScreenScaled = 2,
            kBufRaw = 3,
            kNumBufferTypes = 4
        };

        // Scalar IO.
        void WriteI32(std::ostream &os, std::int32_t v);
        void WriteU32(std::ostream &os, std::uint32_t v);
        void WriteF32(std::ostream &os, float v);
        void WriteF64(std::ostream &os, double v);

        bool ReadI32(std::istream &is, std::int32_t &v);
        bool ReadU32(std::istream &is, std::uint32_t &v);
        bool ReadF32(std::istream &is, float &v);
        bool ReadF64(std::istream &is, double &v);

        // Wrap a raw sink ostream and emit a gzip container.
        class GzipWriter
        {
        public:
            explicit GzipWriter(std::ostream &sink, int level = 4);
            ~GzipWriter();

            GzipWriter(const GzipWriter &) = delete;
            GzipWriter &operator=(const GzipWriter &) = delete;

            void write(const void *data, std::size_t n);
            // Scalar/bulk float writes.
            void writeF32(float v);
            void writeF64(double v);
            void writeFloats(const float *src, std::size_t count);
            bool ok() const { return m_ok; }

        private:
            void pump(int flush);

            std::ostream *m_sink;
            void *m_stream; // z_stream* hidden from the header
            bool m_ok;
        };

        // Decompress a gzip (or zlib) stream.
        class GzipReader
        {
        public:
            explicit GzipReader(std::istream &src);
            ~GzipReader();

            GzipReader(const GzipReader &) = delete;
            GzipReader &operator=(const GzipReader &) = delete;

            bool read(void *data, std::size_t n);
            bool ok() const { return m_ok; }

            // Scalar reads.
            bool ReadI32(std::int32_t &v);
            bool ReadU32(std::uint32_t &v);
            bool ReadF32(float &v);
            bool ReadF64(double &v);
            // Bulk float read.
            bool readFloats(float *dst, std::size_t count);

        private:
            std::istream *m_src;
            void *m_stream; // z_stream* hidden from the header
            char *m_inBuf;
            std::size_t m_inAvail;
            std::size_t m_inPos;
            bool m_ok;
        };

        // Header/parameter records.
        struct Param
        {
            std::int32_t type = kParamFloat; // ParamType
            std::int32_t id = 0;             // luxComponentParameters value
            std::uint32_t index = 0;         // light group index (0 for scalars)
            double fval = 0.0;               // used for float & double
            std::string sval;                // used for string
        };

        struct Header
        {
            std::uint32_t xRes = 0;
            std::uint32_t yRes = 0;
            std::uint32_t numGroups = 0;
            std::uint32_t numConfigs = 0;
            std::vector<std::int32_t> bufferTypes;
            std::vector<Param> params;
        };

        // Write/read the header through a gzip stream.
        void WriteHeader(GzipWriter &gw, const Header &h);
        bool ReadHeader(GzipReader &gr, Header &h);
    } // namespace flmio
} // namespace lux2

#endif // LUX2_FILM_FLMIO_H
