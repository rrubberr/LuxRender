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

#include "python/pycontext.h"

#include "core/api.h"
#include "core/context2.h"
#include "core/error.h"

#include <pybind11/numpy.h>

#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace pylux
{
    namespace py = pybind11;

    // -----------------------------------------------------------------------
    // Python error handler.
    // -----------------------------------------------------------------------
    namespace
    {
        PyObject *g_errorHandler = nullptr;

        void error_trampoline(int code, int severity, const char *msg)
        {
            if (!g_errorHandler)
                return;
            py::gil_scoped_acquire gil;
            try
            {
                py::object handler = py::reinterpret_borrow<py::object>(g_errorHandler);
                handler(code, severity, msg ? msg : "");
            }
            catch (py::error_already_set &)
            {
                PyErr_Clear();
            }
        }
    } // namespace

    // Install (or clear) the Python error handler.
    void set_error_handler(PyObject *handler)
    {
        Py_XDECREF(g_errorHandler);
        g_errorHandler = handler;
        Py_XINCREF(g_errorHandler);
        luxErrorHandler(handler ? &error_trampoline : nullptr);
    }

    // -----------------------------------------------------------------------
    // Parameter marshalling.
    // -----------------------------------------------------------------------
    namespace
    {
        struct ParamScratch
        {
            // All backing storage uses deque.
            std::deque<std::string> tokenStrings;
            std::vector<const char *> tokens;
            std::vector<const char *> values;

            std::deque<int> ints;
            std::deque<float> floats;
            std::deque<std::string> strings;
            std::deque<bool> bools;

            void add(const std::string &token, const py::handle &value);
        };

        // Append a contiguous array of numbers.
        template <class Container>
        static const char *append_numbers(Container &dst, const py::iterable &seq)
        {
            using T = typename Container::value_type;
            std::size_t before = dst.size();
            for (py::handle item : seq)
                dst.push_back(item.cast<T>());
            return reinterpret_cast<const char *>(&dst[before]);
        }

        void ParamScratch::add(const std::string &token, const py::handle &value)
        {
            tokenStrings.push_back(token);
            tokens.push_back(tokenStrings.back().c_str());

            // bool must be checked before int.
            if (PyBool_Check(value.ptr()))
            {
                bools.push_back(value.cast<bool>());
                values.push_back(reinterpret_cast<const char *>(&bools.back()));
                return;
            }
            if (py::isinstance<py::str>(value))
            {
                strings.push_back(value.cast<std::string>());
                values.push_back(strings.back().c_str());
                return;
            }
            if (py::isinstance<py::float_>(value))
            {
                floats.push_back(value.cast<float>());
                values.push_back(reinterpret_cast<const char *>(&floats.back()));
                return;
            }
            if (py::isinstance<py::int_>(value))
            {
                ints.push_back(value.cast<int>());
                values.push_back(reinterpret_cast<const char *>(&ints.back()));
                return;
            }
            if (py::isinstance<py::tuple>(value) || py::isinstance<py::list>(value))
            {
                py::iterable seq = py::reinterpret_borrow<py::iterable>(value);
                // Decide element type from the first item.
                bool all_int = true;
                bool any = false;
                for (py::handle item : seq)
                {
                    any = true;
                    if (!py::isinstance<py::int_>(item))
                        all_int = false;
                }
                if (any && all_int)
                {
                    values.push_back(append_numbers(ints, seq));
                }
                else
                {
                    values.push_back(append_numbers(floats, seq));
                }
                return;
            }
            // Unsupported log and push a null so indices stay aligned.
            LOG(lux2::LUX_SEVERE, LUX_CONSISTENCY)
                << "pylux: unrecognised parameter type for token '" << token << "'";
            values.push_back(nullptr);
        }

        // Build scratch from a Python list of (token, value) tuples.
        static ParamScratch build_scratch(const py::list &params)
        {
            ParamScratch s;
            for (py::handle item : params)
            {
                py::tuple t = py::reinterpret_borrow<py::tuple>(item);
                std::string token = t[0].cast<std::string>();
                s.add(token, t[1]);
            }
            return s;
        }

        // Pass helpers forward the scratch arrays to a lux*V() call.
        static const char *const *tok(const ParamScratch &s)
        {
            return s.tokens.empty() ? nullptr : s.tokens.data();
        }
        static const char *const *val(const ParamScratch &s)
        {
            return s.values.empty() ? nullptr : s.values.data();
        }
        static unsigned int cnt(const ParamScratch &s)
        {
            return static_cast<unsigned int>(s.tokens.size());
        }
    } // namespace

    // Copy a C float buffer into a numpy array.
    static py::array_t<float> copy_buffer(const float *src, int n)
    {
        if (!src || n <= 0)
            return py::array_t<float>(0);
        py::array_t<float> out(n);
        std::memcpy(out.mutable_data(), src, std::size_t(n) * sizeof(float));
        return out;
    }

    // -----------------------------------------------------------------------
    // PyContext.
    // -----------------------------------------------------------------------
    class PyContext
    {
    public:
        explicit PyContext(const std::string &name) : m_name(name)
        {
            if (!luxIsInitialized())
                luxInit();
        }

        std::string repr() const
        {
            return "<pylux.Context " + m_name + ">";
        }

        // Lifecycle.
        void cleanup()
        {
            luxCleanup();
            // Reset the context so this handle can build a fresh scene.
            if (lux2::Context2 *c = lux2::Context2::GetActive())
                c->Init();
        }
        bool parse(const std::string &filename)
        {
            return luxParse(filename.c_str()) != 0;
        }
        bool parsePartial(const std::string &filename)
        {
            return luxParsePartial(filename.c_str()) != 0;
        }
        bool parseSuccessful()
        {
            lux2::Context2 *c = lux2::Context2::GetActive();
            return c && c->State() != lux2::LUX2_STATE_PARSE_FAIL;
        }
        void startRenderingAfterParse(bool start) { luxStartRenderingAfterParse(start); }
        void parseEnd() { luxParseEnd(); }

        // Render control.
        void start() { luxStart(); }
        void pause() { luxPause(); }
        void exit() { luxExit(); }
        void abort() { luxAbort(); }
        void wait() { luxWait(); }
        void setHaltSamplesPerPixel(int haltspp, bool enough, bool suspend)
        {
            luxSetHaltSamplesPerPixel(haltspp, enough, suspend);
        }
        void setSeed(unsigned long long seed) { luxSetSeed(seed); }
        void enableDebugMode() { luxEnableDebugMode(); }
        void disableRandomMode() { luxDisableRandomMode(); }

        // Transform / state.
        void identity() { luxIdentity(); }
        void translate(float dx, float dy, float dz) { luxTranslate(dx, dy, dz); }
        void rotate(float a, float ax, float ay, float az) { luxRotate(a, ax, ay, az); }
        void scale(float sx, float sy, float sz) { luxScale(sx, sy, sz); }
        void lookAt(float ex, float ey, float ez, float lx, float ly, float lz,
                    float ux, float uy, float uz)
        {
            luxLookAt(ex, ey, ez, lx, ly, lz, ux, uy, uz);
        }
        void concatTransform(const std::vector<float> &m)
        {
            if (m.size() == 16)
                luxConcatTransform(const_cast<float *>(m.data()));
        }
        void transform(const std::vector<float> &m)
        {
            if (m.size() == 16)
                luxTransform(const_cast<float *>(m.data()));
        }
        void coordinateSystem(const std::string &name) { luxCoordinateSystem(name.c_str()); }
        void coordSysTransform(const std::string &name) { luxCoordSysTransform(name.c_str()); }
        void reverseOrientation() { luxReverseOrientation(); }
        void motionBegin(const std::vector<float> &times)
        {
            luxMotionBegin(static_cast<unsigned int>(times.size()),
                           const_cast<float *>(times.data()));
        }
        void motionEnd() { luxMotionEnd(); }

        // Options block.
        void renderer(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxRendererV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void sampler(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxSamplerV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void accelerator(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxAcceleratorV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void film(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxFilmV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void pixelFilter(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxPixelFilterV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void camera(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxCameraV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void surfaceIntegrator(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxSurfaceIntegratorV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void volumeIntegrator(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxVolumeIntegratorV(name.c_str(), cnt(s), tok(s), val(s));
        }

        // World block.
        void material(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxMaterialV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void makeNamedMaterial(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxMakeNamedMaterialV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void namedMaterial(const std::string &name) { luxNamedMaterial(name.c_str()); }
        void texture(const std::string &texName, const std::string &texType,
                     const std::string &pluginName, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxTextureV(texName.c_str(), texType.c_str(), pluginName.c_str(),
                        cnt(s), tok(s), val(s));
        }
        void lightSource(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxLightSourceV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void areaLightSource(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxAreaLightSourceV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void lightGroup(const std::string &name, const py::list &params)
        {
            // No C entry point; call Context2 directly.
            ParamScratch s = build_scratch(params);
            lux2::ParamSet ps(cnt(s), name.c_str(), tok(s), val(s));
            if (lux2::Context2 *c = lux2::Context2::GetActive())
                c->LightGroup(name, ps);
        }
        void shape(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxShapeV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void portalShape(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxPortalShapeV(name.c_str(), cnt(s), tok(s), val(s));
        }

        // Volumes / objects (TODO: stubs, bindable as-is).
        void volume(const std::string &name, const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxVolumeV(name.c_str(), cnt(s), tok(s), val(s));
        }
        void makeNamedVolume(const std::string &id, const std::string &name,
                             const py::list &params)
        {
            ParamScratch s = build_scratch(params);
            luxMakeNamedVolumeV(id.c_str(), name.c_str(), cnt(s), tok(s), val(s));
        }
        void exterior(const std::string &name) { luxExterior(name.c_str()); }
        void interior(const std::string &name) { luxInterior(name.c_str()); }
        void objectBegin(const std::string &name) { luxObjectBegin(name.c_str()); }
        void objectEnd() { luxObjectEnd(); }
        void objectInstance(const std::string &name) { luxObjectInstance(name.c_str()); }
        void portalInstance(const std::string &name) { luxPortalInstance(name.c_str()); }
        void motionInstance(const std::string &name, float startTime, float endTime,
                            const std::string &toTransform)
        {
            luxMotionInstance(name.c_str(), startTime, endTime, toTransform.c_str());
        }

        // Attribute / transform scoping.
        void attributeBegin() { luxAttributeBegin(); }
        void attributeEnd() { luxAttributeEnd(); }
        void transformBegin() { luxTransformBegin(); }
        void transformEnd() { luxTransformEnd(); }
        void worldBegin() { luxWorldBegin(); }
        void worldEnd() { luxWorldEnd(); }

        // Framebuffer access.
        py::bytearray framebuffer()
        {
            const int n = luxFilmWidth() * luxFilmHeight() * 3;
            unsigned char *buf = luxFramebuffer();
            if (!buf || n <= 0)
                return py::bytearray();
            return py::bytearray(reinterpret_cast<const char *>(buf), std::size_t(n));
        }
        py::array_t<float> floatFramebuffer()
        {
            const int n = luxFilmWidth() * luxFilmHeight() * 3;
            float *buf = luxFloatFramebuffer();
            return copy_buffer(buf, n);
        }
        py::array_t<float> alphaBuffer()
        {
            const int n = luxFilmWidth() * luxFilmHeight();
            float *buf = luxAlphaBuffer();
            return copy_buffer(buf, n);
        }
        py::array_t<float> zBuffer()
        {
            const int n = luxFilmWidth() * luxFilmHeight();
            float *buf = luxZBuffer();
            return copy_buffer(buf, n);
        }
        void updateFramebuffer() { luxUpdateFramebuffer(); }

        // Blender framebuffer helpers.
        py::tuple blenderCombinedDepthBuffers()
        {
            luxUpdateFramebuffer();
            const int w = luxFilmWidth();
            const int h = luxFilmHeight();
            const std::size_t nelms = std::size_t(w) * std::size_t(h);
            const float *color = luxFloatFramebuffer();
            const float *alpha = luxAlphaBuffer();
            const float *z = luxZBuffer();
            const bool preMult = luxGetBoolAttribute("film", "premultiplyAlpha");

            const py::ssize_t nelmss = py::ssize_t(nelms);
            py::array_t<float> pix(4 * nelmss);
            py::array_t<float> zbuf(nelmss);
            float *p = pix.mutable_data();
            float *zp = zbuf.mutable_data();
            for (int y = h - 1; y >= 0; --y)
            {
                for (int x = 0; x < w; ++x)
                {
                    const std::size_t i = std::size_t(y) * w + x;
                    if (color)
                    {
                        *p++ = color[i * 3 + 0];
                        *p++ = color[i * 3 + 1];
                        *p++ = color[i * 3 + 2];
                    }
                    else
                    {
                        p += 3;
                    }
                    *p++ = (preMult && alpha) ? alpha[i] : 1.0f;
                    *zp++ = z ? z[i] : 0.0f;
                }
            }
            return py::make_tuple(pix, zbuf);
        }

        // Histogram (TODO: Implement the histogram!).
        py::bytearray getHistogramImage(unsigned int width, unsigned int height, int options)
        {
            std::vector<unsigned char> out(std::size_t(width) * height * 3, 0);
            luxGetHistogramImage(out.data(), width, height, options);
            return py::bytearray(reinterpret_cast<const char *>(out.data()), out.size());
        }

        // Queryable attributes.
        std::string getAttributes()
        {
            const char *xml = luxGetAttributes();
            return xml ? std::string(xml) : std::string();
        }
        py::object getAttribute(const std::string &obj, const std::string &attr)
        {
            switch (luxGetAttributeType(obj.c_str(), attr.c_str()))
            {
            case LUX_ATTRIBUTETYPE_BOOL:
                return py::cast(luxGetBoolAttribute(obj.c_str(), attr.c_str()));
            case LUX_ATTRIBUTETYPE_INT:
                return py::cast(luxGetIntAttribute(obj.c_str(), attr.c_str()));
            case LUX_ATTRIBUTETYPE_FLOAT:
                return py::cast(luxGetFloatAttribute(obj.c_str(), attr.c_str()));
            case LUX_ATTRIBUTETYPE_DOUBLE:
                return py::cast(luxGetDoubleAttribute(obj.c_str(), attr.c_str()));
            case LUX_ATTRIBUTETYPE_STRING:
            {
                char buf[1024];
                luxGetStringAttribute(obj.c_str(), attr.c_str(), buf, sizeof(buf));
                return py::cast(std::string(buf));
            }
            default:
                return py::none();
            }
        }
        void setAttribute(const std::string &obj, const std::string &attr,
                          const py::object &value)
        {
            if (py::isinstance<py::bool_>(value))
            {
                bool v = value.cast<bool>();
                luxSetAttribute(obj.c_str(), attr.c_str(), 1, &v);
            }
            else if (py::isinstance<py::int_>(value))
            {
                int v = value.cast<int>();
                luxSetAttribute(obj.c_str(), attr.c_str(), 1, &v);
            }
            else if (py::isinstance<py::float_>(value))
            {
                float v = value.cast<float>();
                luxSetAttribute(obj.c_str(), attr.c_str(), 1, &v);
            }
            else if (py::isinstance<py::str>(value))
            {
                std::string v = value.cast<std::string>();
                luxSetStringAttribute(obj.c_str(), attr.c_str(), v.c_str());
            }
        }

        // Film parameters.
        void setParameterValue(luxComponent comp, luxComponentParameters param,
                               double value, unsigned int index)
        {
            luxSetParameterValue(comp, param, value, index);
        }
        double getParameterValue(luxComponent comp, luxComponentParameters param,
                                 unsigned int index)
        {
            return luxGetParameterValue(comp, param, index);
        }
        double getDefaultParameterValue(luxComponent comp, luxComponentParameters param,
                                        unsigned int index)
        {
            return luxGetDefaultParameterValue(comp, param, index);
        }
        void setStringParameterValue(luxComponent comp, luxComponentParameters param,
                                     const std::string &value, unsigned int index)
        {
            luxSetStringParameterValue(comp, param, value.c_str(), index);
        }
        std::string getStringParameterValue(luxComponent comp, luxComponentParameters param,
                                            unsigned int index)
        {
            char buf[1024];
            luxGetStringParameterValue(comp, param, buf, sizeof(buf), index);
            return std::string(buf);
        }
        std::string getDefaultStringParameterValue(luxComponent comp,
                                                   luxComponentParameters param,
                                                   unsigned int index)
        {
            char buf[1024];
            luxGetDefaultStringParameterValue(comp, param, buf, sizeof(buf), index);
            return std::string(buf);
        }

        // Statistics.
        double statistics(const std::string &name) { return luxStatistics(name.c_str()); }

        // Output.
        bool saveEXR(const std::string &name, bool useHalfFloat, bool includeZBuffer,
                     int compressionType, bool tonemapped)
        {
            return luxSaveEXR(name.c_str(), useHalfFloat, includeZBuffer,
                              compressionType, tonemapped) != 0;
        }
        void overrideFilename(const std::string &name)
        {
            luxOverrideFilename(name.c_str());
        }

    private:
        std::string m_name;
    };

    void export_Context(py::module_ &m)
    {
        py::class_<PyContext>(m, "Context")
            .def(py::init<const std::string &>(), py::arg("name") = "pylux")
            .def("__repr__", &PyContext::repr)
            // Lifecycle.
            .def("cleanup", &PyContext::cleanup)
            .def("parse", &PyContext::parse, py::arg("filename"),
                 py::call_guard<py::gil_scoped_release>())
            .def("parsePartial", &PyContext::parsePartial, py::arg("filename"),
                 py::call_guard<py::gil_scoped_release>())
            .def("parseSuccessful", &PyContext::parseSuccessful)
            .def("startRenderingAfterParse", &PyContext::startRenderingAfterParse)
            .def("parseEnd", &PyContext::parseEnd)
            // Render control.
            .def("start", &PyContext::start, py::call_guard<py::gil_scoped_release>())
            .def("pause", &PyContext::pause)
            .def("exit", &PyContext::exit)
            .def("abort", &PyContext::abort)
            .def("wait", &PyContext::wait, py::call_guard<py::gil_scoped_release>())
            .def("setHaltSamplesPerPixel", &PyContext::setHaltSamplesPerPixel,
                 py::arg("haltspp"), py::arg("haveEnoughSamplesPerPixel") = false,
                 py::arg("suspendThreadsWhenDone") = false)
            .def("setSeed", &PyContext::setSeed)
            .def("enableDebugMode", &PyContext::enableDebugMode)
            .def("disableRandomMode", &PyContext::disableRandomMode)
            // Transform / state.
            .def("identity", &PyContext::identity)
            .def("translate", &PyContext::translate)
            .def("rotate", &PyContext::rotate)
            .def("scale", &PyContext::scale)
            .def("lookAt", &PyContext::lookAt)
            .def("concatTransform", &PyContext::concatTransform)
            .def("transform", &PyContext::transform)
            .def("coordinateSystem", &PyContext::coordinateSystem)
            .def("coordSysTransform", &PyContext::coordSysTransform)
            .def("reverseOrientation", &PyContext::reverseOrientation)
            .def("motionBegin", &PyContext::motionBegin)
            .def("motionEnd", &PyContext::motionEnd)
            // Options block
            .def("renderer", &PyContext::renderer)
            .def("sampler", &PyContext::sampler)
            .def("accelerator", &PyContext::accelerator)
            .def("film", &PyContext::film)
            .def("pixelFilter", &PyContext::pixelFilter)
            .def("camera", &PyContext::camera)
            .def("surfaceIntegrator", &PyContext::surfaceIntegrator)
            .def("volumeIntegrator", &PyContext::volumeIntegrator)
            // World block.
            .def("material", &PyContext::material)
            .def("makeNamedMaterial", &PyContext::makeNamedMaterial)
            .def("namedMaterial", &PyContext::namedMaterial)
            .def("texture", &PyContext::texture)
            .def("lightSource", &PyContext::lightSource)
            .def("areaLightSource", &PyContext::areaLightSource)
            .def("lightGroup", &PyContext::lightGroup)
            .def("shape", &PyContext::shape)
            .def("portalShape", &PyContext::portalShape)
            // Volumes / objects.
            .def("volume", &PyContext::volume)
            .def("makeNamedVolume", &PyContext::makeNamedVolume)
            .def("exterior", &PyContext::exterior)
            .def("interior", &PyContext::interior)
            .def("objectBegin", &PyContext::objectBegin)
            .def("objectEnd", &PyContext::objectEnd)
            .def("objectInstance", &PyContext::objectInstance)
            .def("portalInstance", &PyContext::portalInstance)
            .def("motionInstance", &PyContext::motionInstance)
            // Scoping.
            .def("attributeBegin", &PyContext::attributeBegin)
            .def("attributeEnd", &PyContext::attributeEnd)
            .def("transformBegin", &PyContext::transformBegin)
            .def("transformEnd", &PyContext::transformEnd)
            .def("worldBegin", &PyContext::worldBegin)
            .def("worldEnd", &PyContext::worldEnd,
                 py::call_guard<py::gil_scoped_release>())
            // Framebuffer.
            .def("framebuffer", &PyContext::framebuffer)
            .def("floatFramebuffer", &PyContext::floatFramebuffer)
            .def("alphaBuffer", &PyContext::alphaBuffer)
            .def("zBuffer", &PyContext::zBuffer)
            .def("updateFramebuffer", &PyContext::updateFramebuffer)
            .def("blenderCombinedDepthBuffers", &PyContext::blenderCombinedDepthBuffers)
            .def("getHistogramImage", &PyContext::getHistogramImage)
            // Attributes.
            .def("getAttributes", &PyContext::getAttributes)
            .def("getAttribute", &PyContext::getAttribute)
            .def("setAttribute", &PyContext::setAttribute)
            // Film parameters.
            .def("setParameterValue", &PyContext::setParameterValue,
                 py::arg("comp"), py::arg("param"), py::arg("value"),
                 py::arg("index") = 0)
            .def("getParameterValue", &PyContext::getParameterValue,
                 py::arg("comp"), py::arg("param"), py::arg("index") = 0)
            .def("getDefaultParameterValue", &PyContext::getDefaultParameterValue,
                 py::arg("comp"), py::arg("param"), py::arg("index") = 0)
            .def("setStringParameterValue", &PyContext::setStringParameterValue,
                 py::arg("comp"), py::arg("param"), py::arg("value"),
                 py::arg("index") = 0)
            .def("getStringParameterValue", &PyContext::getStringParameterValue,
                 py::arg("comp"), py::arg("param"), py::arg("index") = 0)
            .def("getDefaultStringParameterValue", &PyContext::getDefaultStringParameterValue,
                 py::arg("comp"), py::arg("param"), py::arg("index") = 0)
            // Statistics.
            .def("statistics", &PyContext::statistics)
            // Output.
            .def("saveEXR", &PyContext::saveEXR, py::arg("name"),
                 py::arg("useHalfFloat") = false, py::arg("includeZBuffer") = false,
                 py::arg("compressionType") = 1, py::arg("tonemapped") = false)
            .def("overrideFilename", &PyContext::overrideFilename);
    }

} // namespace pylux
