/**
 * @file        graphics/d3d11/dxbc_util.h
 * @brief       Shader model 5.0 DXBC construction and conversion helpers.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rex::graphics::d3d11 {

// ps_5_0 returning the first vector of b0 as float4 or uint4 SV_Target0.
void BuildConstantColorPixelShader(bool is_uint, std::vector<uint32_t>& container_out);

// vs_5_0 with the inputs of passthrough_position_xy_vs, returning the position if the first
// dword of the raw buffer t0 has any of the bits of the first dword of b0, and otherwise the
// same point for all vertices, so nothing is rasterized.
void BuildBitTestVertexShader(std::vector<uint32_t>& container_out);

// Memory export from vertex shaders on feature level 11_0, where only pixel
// and compute shaders may write to buffers.
//
// Converts the shader model 5.0 vertex shader the DxbcShaderTranslator creates
// for HostVertexShaderType::kMemExportCompute to a compute shader, with one
// thread for each host vertex, in which what's written to the vertex shader
// outputs goes nowhere, but memory exports are kept. All bindings are the same
// as in the vertex shader (b0-b3, t#, s#, and the shared memory UAV in u0), plus
// the following:
// - kMemExportComputeConstantsRegister: MemExportComputeConstants.
// - kMemExportComputeIndexBufferRegister: Buffer<uint> with the indices, if
//   MemExportComputeConstants::is_indexed.
constexpr uint32_t kMemExportComputeConstantsRegister = 13;
constexpr uint32_t kMemExportComputeIndexBufferRegister = 127;
constexpr uint32_t kMemExportComputeGroupSize = 64;
struct MemExportComputeConstants {
  uint32_t vertex_count;
  uint32_t is_indexed;
  uint32_t padding[2];
};
bool ConvertMemExportVertexShaderToCompute(const void* dxbc, size_t dxbc_size,
                                           std::vector<uint32_t>& container_out,
                                           std::string& error_out);

}  // namespace rex::graphics::d3d11
