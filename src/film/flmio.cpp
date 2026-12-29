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

#include "film/flmio.h"

#include "core/error.h"

#include <cstring>
#include <istream>
#include <ostream>
#include <vector>

#include <zlib.h>

namespace lux2
{
    namespace flmio
    {
        namespace
        {
            void PutRaw(std::ostream &os, const void *p, std::size_t n)
            {
                os.write(static_cast<const char *>(p),
                         static_cast<std::streamsize>(n));
            }

            bool GetRaw(std::istream &is, void *p, std::size_t n)
            {
                is.read(static_cast<char *>(p),
                        static_cast<std::streamsize>(n));
                return is.gcount() == static_cast<std::streamsize>(n);
            }

            // gzip container 15 + 16; auto-detect gzip/zlib on read; 15 + 32.
            constexpr int kGzipWriteBits = 15 + 16;
            constexpr int kAutoReadBits = 15 + 32;
            constexpr std::size_t kChunk = 1u << 16;
        } // namespace

        // Scalar IO.

        void WriteI32(std::ostream &os, std::int32_t v)
        {
            PutRaw(os, &v, sizeof v);
        }
        void WriteU32(std::ostream &os, std::uint32_t v)
        {
            PutRaw(os, &v, sizeof v);
        }
        void WriteF32(std::ostream &os, float v)
        {
            PutRaw(os, &v, sizeof v);
        }
        void WriteF64(std::ostream &os, double v)
        {
            PutRaw(os, &v, sizeof v);
        }

        bool ReadI32(std::istream &is, std::int32_t &v)
        {
            return GetRaw(is, &v, sizeof v);
        }
        bool ReadU32(std::istream &is, std::uint32_t &v)
        {
            return GetRaw(is, &v, sizeof v);
        }
        bool ReadF32(std::istream &is, float &v)
        {
            return GetRaw(is, &v, sizeof v);
        }
        bool ReadF64(std::istream &is, double &v)
        {
            return GetRaw(is, &v, sizeof v);
        }

        // GzipWriter.

        GzipWriter::GzipWriter(std::ostream &sink, int level)
            : m_sink(&sink), m_stream(nullptr), m_ok(true)
        {
            auto *zs = new z_stream();
            std::memset(zs, 0, sizeof *zs);
            if (deflateInit2(zs, level, Z_DEFLATED, kGzipWriteBits, 8,
                             Z_DEFAULT_STRATEGY) != Z_OK)
            {
                m_ok = false;
                delete zs;
                return;
            }
            m_stream = zs;
        }

        GzipWriter::~GzipWriter()
        {
            if (m_stream)
            {
                auto *zs = static_cast<z_stream *>(m_stream);
                if (m_ok)
                    pump(Z_FINISH);
                deflateEnd(zs);
                delete zs;
            }
        }

        void GzipWriter::pump(int flush)
        {
            auto *zs = static_cast<z_stream *>(m_stream);
            std::vector<char> out(kChunk);
            int ret;
            do
            {
                zs->next_out = reinterpret_cast<Bytef *>(out.data());
                zs->avail_out = static_cast<uInt>(out.size());
                ret = deflate(zs, flush);
                if (ret == Z_STREAM_ERROR)
                {
                    m_ok = false;
                    return;
                }
                const std::size_t produced =
                    out.size() - zs->avail_out;
                if (produced)
                    PutRaw(*m_sink, out.data(), produced);
            } while (zs->avail_out == 0);
        }

        void GzipWriter::write(const void *data, std::size_t n)
        {
            if (!m_ok || !data || n == 0)
                return;
            auto *zs = static_cast<z_stream *>(m_stream);
            zs->next_in = static_cast<Bytef *>(const_cast<void *>(data));
            zs->avail_in = static_cast<uInt>(n);
            pump(Z_NO_FLUSH);
        }

        void GzipWriter::writeF32(float v)
        {
            write(&v, sizeof v);
        }
        void GzipWriter::writeF64(double v)
        {
            write(&v, sizeof v);
        }
        void GzipWriter::writeFloats(const float *src, std::size_t count)
        {
            if (!m_ok || !src || count == 0)
                return;
            write(src, count * sizeof(float));
        }

        // GzipReader.

        GzipReader::GzipReader(std::istream &src)
            : m_src(&src), m_stream(nullptr), m_inBuf(nullptr), m_inAvail(0),
              m_inPos(0), m_ok(true)
        {
            auto *zs = new z_stream();
            std::memset(zs, 0, sizeof *zs);
            if (inflateInit2(zs, kAutoReadBits) != Z_OK)
            {
                m_ok = false;
                delete zs;
                return;
            }
            m_stream = zs;
            m_inBuf = new char[kChunk];
        }

        GzipReader::~GzipReader()
        {
            if (m_stream)
            {
                inflateEnd(static_cast<z_stream *>(m_stream));
                delete static_cast<z_stream *>(m_stream);
            }
            delete[] m_inBuf;
        }

        bool GzipReader::read(void *data, std::size_t n)
        {
            if (!m_ok)
                return false;
            auto *zs = static_cast<z_stream *>(m_stream);
            char *out = static_cast<char *>(data);
            std::size_t got = 0;
            while (got < n)
            {
                zs->next_out = reinterpret_cast<Bytef *>(out + got);
                zs->avail_out = static_cast<uInt>(n - got);

                // Feed input as needed; refill the buffer from the source.
                if (zs->avail_in == 0)
                {
                    m_src->read(m_inBuf, kChunk);
                    const std::streamsize r = m_src->gcount();
                    if (r <= 0)
                    {
                        // Source exhausted before the request was satisfied.
                        m_ok = false;
                        return false;
                    }
                    zs->next_in = reinterpret_cast<Bytef *>(m_inBuf);
                    zs->avail_in = static_cast<uInt>(r);
                }

                const int ret = inflate(zs, Z_NO_FLUSH);
                if (ret == Z_STREAM_ERROR || ret == Z_DATA_ERROR ||
                    ret == Z_ERRNO)
                {
                    m_ok = false;
                    return false;
                }
                const std::size_t produced =
                    static_cast<std::size_t>(n - got) - zs->avail_out;
                got += produced;
                if (ret == Z_STREAM_END && got < n)
                {
                    m_ok = false;
                    return false;
                }
            }
            return true;
        }

        bool GzipReader::ReadI32(std::int32_t &v)
        {
            return read(&v, sizeof v);
        }
        bool GzipReader::ReadU32(std::uint32_t &v)
        {
            return read(&v, sizeof v);
        }
        bool GzipReader::ReadF32(float &v)
        {
            return read(&v, sizeof v);
        }
        bool GzipReader::ReadF64(double &v)
        {
            return read(&v, sizeof v);
        }

        bool GzipReader::readFloats(float *dst, std::size_t count)
        {
            if (!m_ok || !dst || count == 0)
                return m_ok;
            return read(dst, count * sizeof(float));
        }

        // Header/parameter records.

        void WriteHeader(GzipWriter &gw, const Header &h)
        {
            // Serialize the header into a scratch buffer.
            std::vector<char> buf;
            auto put = [&buf](const void *p, std::size_t n)
            {
                const char *c = static_cast<const char *>(p);
                buf.insert(buf.end(), c, c + n);
            };
            auto putI32 = [&put](std::int32_t v) { put(&v, sizeof v); };
            auto putU32 = [&put](std::uint32_t v) { put(&v, sizeof v); };
            auto putF32 = [&put](float v) { put(&v, sizeof v); };
            auto putF64 = [&put](double v) { put(&v, sizeof v); };

            putI32(kMagic);
            putI32(kVersion);
            putU32(h.xRes);
            putU32(h.yRes);
            putU32(h.numGroups);
            putU32(h.numConfigs);
            for (std::int32_t t : h.bufferTypes)
                putI32(t);

            putU32(static_cast<std::uint32_t>(h.params.size()));
            for (const Param &p : h.params)
            {
                putI32(p.type);
                std::uint32_t size;
                if (p.type == kParamString)
                    size = static_cast<std::uint32_t>(p.sval.size());
                else if (p.type == kParamDouble)
                    size = 8;
                else
                    size = 4;
                putU32(size);
                putI32(p.id);
                putU32(p.index);
                if (p.type == kParamString)
                    put(p.sval.data(), p.sval.size());
                else if (p.type == kParamDouble)
                    putF64(p.fval);
                else
                    putF32(static_cast<float>(p.fval));
            }

            gw.write(buf.data(), buf.size());
        }

        bool ReadHeader(GzipReader &gr, Header &h)
        {
            std::int32_t magic = 0, version = 0;
            if (!gr.ReadI32(magic))
                return false;
            if (magic != kMagic)
            {
                LOG(LUX_ERROR, LUX_SYSTEM)
                    << "Invalid FLM magic number (expected=" << kMagic
                    << ", received=" << magic << ")";
                return false;
            }
            if (!gr.ReadI32(version))
                return false;
            if (version != kVersion)
            {
                LOG(LUX_ERROR, LUX_SYSTEM)
                    << "Invalid FLM version (expected=" << kVersion
                    << ", received=" << version << ")";
                return false;
            }
            if (!gr.ReadU32(h.xRes) || !gr.ReadU32(h.yRes))
                return false;
            if (h.xRes == 0 || h.yRes == 0)
            {
                LOG(LUX_ERROR, LUX_SYSTEM) << "Invalid FLM resolution";
                return false;
            }
            if (!gr.ReadU32(h.numGroups) || !gr.ReadU32(h.numConfigs))
                return false;

            h.bufferTypes.resize(h.numConfigs);
            for (std::uint32_t i = 0; i < h.numConfigs; ++i)
            {
                if (!gr.ReadI32(h.bufferTypes[i]))
                    return false;
                if (h.bufferTypes[i] < 0 ||
                    h.bufferTypes[i] >= kNumBufferTypes)
                {
                    LOG(LUX_ERROR, LUX_SYSTEM)
                        << "Invalid FLM buffer type " << h.bufferTypes[i];
                    return false;
                }
            }

            std::uint32_t numParams = 0;
            if (!gr.ReadU32(numParams))
                return false;
            h.params.resize(numParams);
            for (std::uint32_t i = 0; i < numParams; ++i)
            {
                Param &p = h.params[i];
                std::int32_t type = 0;
                std::uint32_t size = 0;
                if (!gr.ReadI32(type) || !gr.ReadU32(size))
                    return false;
                if (!gr.ReadI32(p.id) || !gr.ReadU32(p.index))
                    return false;
                p.type = type;
                if (type == kParamFloat)
                {
                    if (size != 4)
                        return false;
                    float f = 0.f;
                    if (!gr.ReadF32(f))
                        return false;
                    p.fval = f;
                }
                else if (type == kParamDouble)
                {
                    if (size != 8)
                        return false;
                    double d = 0.0;
                    if (!gr.ReadF64(d))
                        return false;
                    p.fval = d;
                }
                else if (type == kParamString)
                {
                    p.sval.resize(size);
                    if (size && !gr.read(p.sval.data(), size))
                        return false;
                }
                else
                {
                    LOG(LUX_ERROR, LUX_SYSTEM)
                        << "Invalid FLM parameter type " << type;
                    return false;
                }
            }
            return true;
        }
    } // namespace flmio
} // namespace lux2
