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
#include <chrono>
#include <memory>
#include <thread>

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

        // Pause is synchronous.
        void Pause() override
        {
            SppmRenderState expected = SppmRenderState::Run;
            if (!m_state.compare_exchange_strong(expected,
                                                 SppmRenderState::Pause))
                return; // already paused/terminating/done
            while (!m_parked.load(std::memory_order_acquire))
            {
                const SppmRenderState s =
                    m_state.load(std::memory_order_acquire);
                if (s == SppmRenderState::Done ||
                    s == SppmRenderState::Terminate)
                    break;
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
        void Resume() override
        {
            SppmRenderState expected = SppmRenderState::Pause;
            m_state.compare_exchange_strong(expected, SppmRenderState::Run);
        }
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
        // Set by the driver loop while it waits in the Pause state.
        std::atomic<bool> m_parked{false};
    };

} // namespace lux2

#endif // LUX2_RENDERERS_SPPMRENDERER_H
