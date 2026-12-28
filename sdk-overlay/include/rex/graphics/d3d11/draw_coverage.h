/**
 * @file        graphics/d3d11/draw_coverage.h
 * @brief       Finding what a simple screen-space draw covers on the CPU.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>

#include <rex/graphics/d3d11/edram_tracker.h>
#include <rex/graphics/pipeline/shader/interpreter.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/memory.h>

namespace rex::graphics::d3d11 {

// If the current draw is a single axis-aligned rectangle, returns the pixels it's proven to
// cover entirely, with all their samples, before scissoring, and also the pixels outside which
// nothing is drawn. Rectangles drawn as anything else,
// or whose vertices can't be calculated on the CPU, are not recognized, and that's always safe.
//
// The vertex shader must have its microcode analyzed, and the vertices must not have been
// written by the GPU.
bool GetCoveredRectangle(const RegisterFile& regs, const memory::Memory& memory,
                         ShaderInterpreter& interpreter, const Shader& vertex_shader,
                         EdramTracker::Rectangle& rectangle_out,
                         EdramTracker::Rectangle& bounds_out);

// What parts of the render targets the current draw replaces where it covers them, not
// depending on the previous contents. Of the color render targets as a bit mask, and of the
// depth buffer as EdramTracker aspects.
struct OverwrittenOutputs {
  uint32_t color_targets = 0;
  uint8_t depth_aspects = 0;
  uint8_t stencil_value = 0;
};
OverwrittenOutputs GetOverwrittenOutputs(const RegisterFile& regs, const Shader* pixel_shader,
                                         reg::RB_DEPTHCONTROL normalized_depth_control,
                                         uint32_t normalized_color_mask);

EdramTracker::StencilWrite GetStencilWrite(const RegisterFile& regs,
                                           reg::RB_DEPTHCONTROL normalized_depth_control);

}  // namespace rex::graphics::d3d11
