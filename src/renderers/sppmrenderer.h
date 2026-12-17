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

#ifndef LUX2_RENDERERS_SPPMRENDERER_H
#define LUX2_RENDERERS_SPPMRENDERER_H

#include "core/renderer.h"

#include <atomic>
#include <memory>

namespace lux2
{

    struct PluginContext;

    // Renderer state for cooperative cancellation.
    enum class SppmRenderState
    {
        Run,
        Pause,
        Terminate,
        Done // Render() returned normally (halt reached); not rendering.
    };

    // Driver for the SPPM integrator.
    class SPPMRenderer : public Renderer
    {
    public:
        SPPMRenderer() = default;

        void Render(const Scene &scene, SurfaceIntegrator &integrator) override;

        void Pause() override { m_state.store(SppmRenderState::Pause); }
        void Resume() override { m_state.store(SppmRenderState::Run); }
        void Terminate() override
        {
            m_state.store(SppmRenderState::Terminate);
        }
        bool IsRendering() const override
        {
            return m_state.load() == SppmRenderState::Run;
        }
        SppmRenderState State() const { return m_state.load(); }

        static std::shared_ptr<Renderer> CreateRenderer(const PluginContext &ctx);

    private:
        std::atomic<SppmRenderState> m_state{SppmRenderState::Run};
    };

} // namespace lux2

#endif // LUX2_RENDERERS_SPPMRENDERER_H
