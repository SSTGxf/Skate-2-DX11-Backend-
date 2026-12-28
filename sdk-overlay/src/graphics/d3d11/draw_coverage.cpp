/**
 * @file        graphics/d3d11/draw_coverage.cpp
 * @brief       Finding what a simple screen-space draw covers on the CPU.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * The way the vertices are obtained is that of DrawExtentEstimator (originally from Xenia,
 * Copyright 2022 Ben Vanik, BSD license).
 */

#include <rex/graphics/d3d11/draw_coverage.h>

#include <algorithm>
#include <array>
#include <cmath>

#include <rex/graphics/format/ucode.h>
#include <rex/graphics/xenos.h>

namespace rex::graphics::d3d11 {

namespace {

class PositionExportSink final : public ShaderInterpreter::ExportSink {
 public:
  void Export(ucode::ExportRegister export_register, const float* value,
              uint32_t value_mask) override {
    if (export_register == ucode::ExportRegister::kVSPosition) {
      for (uint32_t i = 0; i < 4; ++i) {
        if (value_mask & (1 << i)) {
          position[i] = value[i];
          written |= 1 << i;
        }
      }
    } else if (export_register == ucode::ExportRegister::kVSPointSizeEdgeFlagKillVertex) {
      may_be_killed |= (value_mask & 0b0100) != 0;
    }
  }

  std::array<float, 4> position{};
  uint32_t written = 0;
  bool may_be_killed = false;
};

}  // namespace

bool GetCoveredRectangle(const RegisterFile& regs, const memory::Memory& memory,
                         ShaderInterpreter& interpreter, const Shader& vertex_shader,
                         EdramTracker::Rectangle& rectangle_out,
                         EdramTracker::Rectangle& bounds_out) {
  auto initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  uint32_t vertex_count;
  // The vertices opposite to each other, if it's known.
  switch (initiator.prim_type) {
    case xenos::PrimitiveType::kRectangleList:
      vertex_count = 3;
      break;
    case xenos::PrimitiveType::kTriangleStrip:
    case xenos::PrimitiveType::kTriangleFan:
    case xenos::PrimitiveType::kQuadList:
      vertex_count = 4;
      break;
    default:
      return false;
  }
  if (initiator.num_indices != vertex_count ||
      (initiator.source_select != xenos::SourceSelect::kDMA &&
       initiator.source_select != xenos::SourceSelect::kAutoIndex)) {
    return false;
  }
  if (xenos::IsMajorModeExplicit(initiator.major_mode, initiator.prim_type) &&
      regs.Get<reg::VGT_OUTPUT_PATH_CNTL>().path_select ==
          xenos::VGTOutputPath::kTessellationEnable) {
    return false;
  }
  auto mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  if (mode.cull_front || mode.cull_back || mode.poly_mode == xenos::PolygonModeEnable::kDualMode ||
      mode.multi_prim_ib_ena) {
    return false;
  }
  auto clip = regs.Get<reg::PA_CL_CLIP_CNTL>();
  if (!clip.clip_disable && clip.ucp_ena) {
    return false;
  }
  if (!ShaderInterpreter::CanInterpretShader(vertex_shader) ||
      vertex_shader.memexport_eM_written()) {
    return false;
  }

  const uint16_t* indices_16 = nullptr;
  const uint32_t* indices_32 = nullptr;
  auto dma_size = regs.Get<reg::VGT_DMA_SIZE>();
  xenos::Endian index_endian = dma_size.swap_mode;
  if (initiator.source_select == xenos::SourceSelect::kDMA) {
    if (dma_size.num_words < vertex_count) {
      return false;
    }
    uint32_t base = regs[XE_GPU_REG_VGT_DMA_BASE];
    if (initiator.index_size == xenos::IndexFormat::kInt16) {
      if (index_endian == xenos::Endian::k8in32) {
        index_endian = xenos::Endian::k8in16;
      } else if (index_endian == xenos::Endian::k16in32) {
        index_endian = xenos::Endian::kNone;
      }
      indices_16 = reinterpret_cast<const uint16_t*>(
          memory.TranslatePhysical(base & ~uint32_t(sizeof(uint16_t) - 1)));
    } else {
      indices_32 = reinterpret_cast<const uint32_t*>(
          memory.TranslatePhysical(base & ~uint32_t(sizeof(uint32_t) - 1)));
    }
  }
  uint32_t index_offset = regs.Get<reg::VGT_INDX_OFFSET>().indx_offset;
  uint32_t min_index = regs.Get<reg::VGT_MIN_VTX_INDX>().min_indx;
  uint32_t max_index = regs.Get<reg::VGT_MAX_VTX_INDX>().max_indx;

  auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  float scale_x = vte.vport_x_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE) : 1.0f;
  float scale_y = vte.vport_y_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE) : 1.0f;
  float offset_x = vte.vport_x_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XOFFSET) : 0.0f;
  float offset_y = vte.vport_y_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET) : 0.0f;
  if (regs.Get<reg::PA_SU_VTX_CNTL>().pix_center == xenos::PixelCenter::kD3DZero) {
    offset_x += 0.5f;
    offset_y += 0.5f;
  }
  if (mode.vtx_window_offset_enable) {
    auto window_offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    offset_x += float(window_offset.window_x_offset);
    offset_y += float(window_offset.window_y_offset);
  }

  std::array<std::array<float, 2>, 4> positions;
  interpreter.SetShader(vertex_shader);
  bool is_supported = true;
  for (uint32_t i = 0; i < vertex_count && is_supported; ++i) {
    uint32_t index = i;
    if (indices_16) {
      index = xenos::GpuSwap(indices_16[i], index_endian);
    } else if (indices_32) {
      index = xenos::GpuSwap(indices_32[i], index_endian) & 0xFFFFFF;
    }
    index = std::min(max_index, std::max(min_index, (index + index_offset) & 0xFFFFFF));
    PositionExportSink sink;
    interpreter.SetExportSink(&sink);
    interpreter.temp_registers()[0] = float(index);
    interpreter.Execute();
    interpreter.SetExportSink(nullptr);
    float w = sink.position[3];
    // The comparisons are also for skipping NaN. Without perspective for simplicity, it's not
    // used for filling the screen.
    if (sink.may_be_killed || sink.written != 0b1111 || !(w == 1.0f) ||
        (!clip.clip_disable && !(sink.position[2] >= 0.0f && sink.position[2] <= 1.0f))) {
      is_supported = false;
      break;
    }
    positions[i] = {sink.position[0] * scale_x + offset_x, sink.position[1] * scale_y + offset_y};
    is_supported = std::abs(positions[i][0]) <= 16384.0f && std::abs(positions[i][1]) <= 16384.0f;
  }
  if (!is_supported) {
    return false;
  }

  float min_x = positions[0][0], max_x = min_x, min_y = positions[0][1], max_y = min_y;
  for (uint32_t i = 1; i < vertex_count; ++i) {
    min_x = std::min(min_x, positions[i][0]);
    max_x = std::max(max_x, positions[i][0]);
    min_y = std::min(min_y, positions[i][1]);
    max_y = std::max(max_y, positions[i][1]);
  }
  // All vertices must be different corners. Bit 0 is right, bit 1 is bottom.
  std::array<uint32_t, 4> corners{};
  uint32_t corners_used = 0;
  for (uint32_t i = 0; i < vertex_count; ++i) {
    bool is_right = positions[i][0] == max_x, is_bottom = positions[i][1] == max_y;
    if ((!is_right && positions[i][0] != min_x) || (!is_bottom && positions[i][1] != min_y)) {
      return false;
    }
    corners[i] = uint32_t(is_right) | (uint32_t(is_bottom) << 1);
    corners_used |= 1 << corners[i];
  }
  if (rex::bit_count(corners_used) != vertex_count) {
    return false;
  }
  if (initiator.prim_type == xenos::PrimitiveType::kTriangleStrip) {
    // The common edge is between the middle vertices.
    if ((corners[1] ^ corners[2]) != 0b11) {
      return false;
    }
  } else if (initiator.prim_type != xenos::PrimitiveType::kRectangleList) {
    if ((corners[0] ^ corners[2]) != 0b11) {
      return false;
    }
  }

  // The samples nearest to the edge of a pixel are 1/8 from it. Allow some error, also when
  // scaled 4 times, because of the fixed-point coordinates in the rasterizer.
  constexpr float kTolerance = 1.0f / 64.0f;
  auto to_pixel = [](float value) { return uint32_t(std::max(value, 0.0f)); };
  rectangle_out.left = to_pixel(std::ceil(min_x - kTolerance));
  rectangle_out.top = to_pixel(std::ceil(min_y - kTolerance));
  rectangle_out.right = to_pixel(std::floor(max_x + kTolerance));
  rectangle_out.bottom = to_pixel(std::floor(max_y + kTolerance));
  // With a pixel around for any rounding.
  bounds_out.left = to_pixel(std::floor(min_x) - 1.0f);
  bounds_out.top = to_pixel(std::floor(min_y) - 1.0f);
  bounds_out.right = to_pixel(std::ceil(max_x) + 1.0f);
  bounds_out.bottom = to_pixel(std::ceil(max_y) + 1.0f);
  return true;
}

OverwrittenOutputs GetOverwrittenOutputs(const RegisterFile& regs, const Shader* pixel_shader,
                                         reg::RB_DEPTHCONTROL depth_control,
                                         uint32_t normalized_color_mask) {
  OverwrittenOutputs outputs;
  auto color_control = regs.Get<reg::RB_COLORCONTROL>();
  // Without a pixel shader, no samples can be discarded.
  if (pixel_shader &&
      (pixel_shader->kills_pixels() || color_control.alpha_to_mask_enable ||
       (color_control.alpha_test_enable &&
        color_control.alpha_func != xenos::CompareFunction::kAlways))) {
    return outputs;
  }
  bool backface = depth_control.backface_enable != 0;
  bool stencil_passes = !depth_control.stencil_enable ||
                        (depth_control.stencilfunc == xenos::CompareFunction::kAlways &&
                         (!backface ||
                          depth_control.stencilfunc_bf == xenos::CompareFunction::kAlways));
  bool depth_passes =
      !depth_control.z_enable || depth_control.zfunc == xenos::CompareFunction::kAlways;
  if (!stencil_passes || !depth_passes) {
    return outputs;
  }
  if (depth_control.z_enable && depth_control.z_write_enable) {
    outputs.depth_aspects |= EdramTracker::kMain;
  }
  if (depth_control.stencil_enable) {
    auto ref_mask = regs.Get<reg::RB_STENCILREFMASK>();
    auto ref_mask_bf = regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF);
    bool is_replaced = (depth_control.stencilzpass == xenos::StencilOp::kReplace ||
                        depth_control.stencilzpass == xenos::StencilOp::kZero) &&
                       ref_mask.stencilwritemask == 0xFF;
    if (backface) {
      is_replaced &= depth_control.stencilzpass_bf == depth_control.stencilzpass &&
                     (ref_mask_bf.value & 0xFF00FF) == (ref_mask.value & 0xFF00FF);
    }
    if (is_replaced) {
      outputs.depth_aspects |= EdramTracker::kStencil;
      outputs.stencil_value = depth_control.stencilzpass == xenos::StencilOp::kReplace
                                  ? uint8_t(ref_mask.stencilref)
                                  : 0;
    }
  }
  if (pixel_shader) {
    for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
      if (((normalized_color_mask >> (4 * i)) & 0b1111) != 0b1111) {
        continue;
      }
      auto blend = regs.Get<reg::RB_BLENDCONTROL>(reg::RB_BLENDCONTROL::rt_register_indices[i]);
      if (blend.color_srcblend == xenos::BlendFactor::kOne &&
          blend.color_destblend == xenos::BlendFactor::kZero &&
          blend.color_comb_fcn == xenos::BlendOp::kAdd &&
          blend.alpha_srcblend == xenos::BlendFactor::kOne &&
          blend.alpha_destblend == xenos::BlendFactor::kZero &&
          blend.alpha_comb_fcn == xenos::BlendOp::kAdd) {
        outputs.color_targets |= UINT32_C(1) << i;
      }
    }
  }
  return outputs;
}

EdramTracker::StencilWrite GetStencilWrite(const RegisterFile& regs,
                                           reg::RB_DEPTHCONTROL depth_control) {
  EdramTracker::StencilWrite write;
  if (!depth_control.stencil_enable) {
    return write;
  }
  auto ref_mask = regs.Get<reg::RB_STENCILREFMASK>();
  auto ref_mask_bf = regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF);
  bool backface = depth_control.backface_enable != 0;
  write.write_mask =
      uint8_t(ref_mask.stencilwritemask | (backface ? ref_mask_bf.stencilwritemask : 0));
  bool may_replace = false;
  auto add = [&](xenos::StencilOp operation) {
    switch (operation) {
      case xenos::StencilOp::kKeep:
        break;
      case xenos::StencilOp::kZero:
        write.may_zero = true;
        break;
      case xenos::StencilOp::kReplace:
        may_replace = true;
        break;
      default:
        write.may_set_any = true;
        break;
    }
  };
  add(depth_control.stencilfail);
  add(depth_control.stencilzpass);
  add(depth_control.stencilzfail);
  if (backface) {
    add(depth_control.stencilfail_bf);
    add(depth_control.stencilzpass_bf);
    add(depth_control.stencilzfail_bf);
  }
  if (may_replace) {
    // The host can use only one of them for both faces, so either.
    write.replace_values[write.replace_count++] = uint8_t(ref_mask.stencilref);
    if (backface) {
      write.replace_values[write.replace_count++] = uint8_t(ref_mask_bf.stencilref);
    }
  }
  return write;
}

}  // namespace rex::graphics::d3d11
