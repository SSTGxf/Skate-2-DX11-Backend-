/**
 * @file        graphics/d3d11/dxbc_util.cpp
 * @brief       Shader model 5.0 DXBC construction and conversion helpers.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "thirdparty/dxbc/DXBCChecksum.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include <rex/graphics/d3d11/dxbc_util.h>
#include <rex/graphics/format/dxbc.h>

namespace rex::graphics::d3d11 {

namespace {

constexpr uint32_t MakeFourCC(char a, char b, char c, char d) {
  return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) |
         (uint32_t(uint8_t(d)) << 24);
}
constexpr uint32_t kFourCCContainer = MakeFourCC('D', 'X', 'B', 'C');
constexpr uint32_t kFourCCInputSignature = MakeFourCC('I', 'S', 'G', 'N');
constexpr uint32_t kFourCCOutputSignature = MakeFourCC('O', 'S', 'G', 'N');
constexpr uint32_t kFourCCShaderEx = MakeFourCC('S', 'H', 'E', 'X');

// The operand factories are static, so the target is per thread.
class ScopedShaderModel5_0 {
 public:
  ScopedShaderModel5_0() { dxbc::SetTargetShaderModel(dxbc::TargetShaderModel::k5_0); }
  ~ScopedShaderModel5_0() { dxbc::SetTargetShaderModel(dxbc::TargetShaderModel::k5_1); }
};

using Blob = std::pair<uint32_t, std::vector<uint32_t>>;

void WriteContainer(const std::vector<Blob>& blobs, std::vector<uint32_t>& container_out) {
  container_out.clear();
  // Four-character code, checksum, version, size, blob count, blob offsets.
  container_out.resize(8 + blobs.size());
  container_out[0] = kFourCCContainer;
  container_out[5] = 1;
  container_out[7] = uint32_t(blobs.size());
  for (size_t i = 0; i < blobs.size(); ++i) {
    container_out[8 + i] = uint32_t(container_out.size() * sizeof(uint32_t));
    container_out.push_back(blobs[i].first);
    container_out.push_back(uint32_t(blobs[i].second.size() * sizeof(uint32_t)));
    container_out.insert(container_out.end(), blobs[i].second.begin(), blobs[i].second.end());
  }
  uint32_t size_bytes = uint32_t(container_out.size() * sizeof(uint32_t));
  container_out[6] = size_bytes;
  CalculateDXBCChecksum(reinterpret_cast<unsigned char*>(container_out.data()), size_bytes,
                        reinterpret_cast<unsigned int*>(&container_out[1]));
}

// No parameters, and the offset of where the parameters would be.
const std::vector<uint32_t> kEmptySignature = {0, 8};

// Rewrites the operands of the vertex shader instructions.
class MemExportConverter {
 public:
  explicit MemExportConverter(std::string& error) : error_(error) {}

  bool Convert(const uint32_t* program, size_t program_dwords, std::vector<uint32_t>& out) {
    if (program_dwords < 2 || program[1] != program_dwords) {
      return Fail("bad shader program length");
    }
    if (program[0] != dxbc::VersionToken(dxbc::ProgramType::kVertexShader, 5, 0)) {
      return Fail("not a shader model 5.0 vertex shader");
    }
    // Gather the information about the registers needed for allocating new ones.
    uint32_t output_count = 0;
    const uint32_t* end = program + program_dwords;
    for (const uint32_t* in = program + 2; in < end;) {
      uint32_t length = GetLength(in, end);
      if (!length) {
        return Fail("bad instruction length");
      }
      switch (dxbc::Opcode(in[0] & 0x7FF)) {
        case dxbc::Opcode::kDclTemps:
          temp_count_ = in[1];
          break;
        case dxbc::Opcode::kDclOutput:
        case dxbc::Opcode::kDclOutputSIV:
          // Operand token, register index.
          if (length < 3) {
            return Fail("bad output declaration");
          }
          output_count = std::max(output_count, in[2] + 1);
          break;
        default:
          break;
      }
      in += length;
    }
    vertex_index_temp_ = temp_count_;
    first_output_temp_ = vertex_index_temp_ + 1;

    out.clear();
    out.push_back(dxbc::VersionToken(dxbc::ProgramType::kComputeShader, 5, 0));
    out.push_back(0);
    dxbc::Statistics stat;
    std::memset(&stat, 0, sizeof(stat));
    dxbc::Assembler a(out, stat);
    bool in_declarations = true;
    for (const uint32_t* in = program + 2; in < end;) {
      uint32_t length = GetLength(in, end);
      auto opcode = dxbc::Opcode(in[0] & 0x7FF);
      const uint32_t* instruction_end = in + length;
      if (IsDeclaration(opcode)) {
        switch (opcode) {
          case dxbc::Opcode::kDclInput:
          case dxbc::Opcode::kDclInputSGV:
          case dxbc::Opcode::kDclInputSIV:
          case dxbc::Opcode::kDclOutput:
          case dxbc::Opcode::kDclOutputSIV:
            break;
          case dxbc::Opcode::kDclTemps:
            // Written after the other declarations.
            break;
          default:
            out.insert(out.end(), in, instruction_end);
            break;
        }
      } else if (opcode == dxbc::Opcode::kCustomData) {
        // May be an immediate constant buffer.
        out.insert(out.end(), in, instruction_end);
      } else {
        if (in_declarations) {
          in_declarations = false;
          WritePrologue(a, output_count);
        }
        if (!ConvertInstruction(in, instruction_end, out)) {
          return false;
        }
      }
      in = instruction_end;
    }
    if (in_declarations) {
      return Fail("no instructions");
    }
    out[1] = uint32_t(out.size());
    return true;
  }

 private:
  bool Fail(const char* message) {
    if (error_.empty()) {
      error_ = message;
    }
    return false;
  }

  static uint32_t GetLength(const uint32_t* in, const uint32_t* end) {
    uint32_t length;
    if (dxbc::Opcode(in[0] & 0x7FF) == dxbc::Opcode::kCustomData) {
      length = end - in >= 2 ? in[1] : 0;
    } else {
      length = (in[0] >> 24) & 0x7F;
    }
    return length <= size_t(end - in) ? length : 0;
  }

  static bool IsDeclaration(dxbc::Opcode opcode) {
    uint32_t value = uint32_t(opcode);
    // dcl_resource to dcl_globalFlags, dcl_stream to dcl_resource_structured.
    return (value >= 88 && value <= 106) || (value >= 143 && value <= 162);
  }

  void WritePrologue(dxbc::Assembler& a, uint32_t output_count) {
    a.OpDclConstantBuffer(dxbc::Src::CB(dxbc::Src::Dcl, 0, kMemExportComputeConstantsRegister,
                                        kMemExportComputeConstantsRegister),
                          1);
    a.OpDclResource(dxbc::ResourceDimension::kBuffer,
                    dxbc::ResourceReturnTypeX4Token(dxbc::ResourceReturnType::kUInt),
                    dxbc::Src::T(dxbc::Src::Dcl, 0, kMemExportComputeIndexBufferRegister,
                                 kMemExportComputeIndexBufferRegister));
    a.OpDclInput(dxbc::Dest::VThreadID(0b0001));
    a.OpDclTemps(first_output_temp_ + output_count);
    a.OpDclThreadGroup(kMemExportComputeGroupSize, 1, 1);

    dxbc::Dest index_dest(dxbc::Dest::R(vertex_index_temp_, 0b0001));
    dxbc::Src index_src(dxbc::Src::R(vertex_index_temp_, dxbc::Src::kXXXX));
    dxbc::Src thread_src(dxbc::Src::VThreadID(dxbc::Src::kXXXX));
    // Don't export beyond the vertex count in the last group.
    a.OpUGE(index_dest, thread_src,
            dxbc::Src::CB(0, kMemExportComputeConstantsRegister, 0, dxbc::Src::kXXXX));
    a.OpRetC(true, index_src);
    a.OpMov(index_dest, thread_src);
    a.OpIf(true, dxbc::Src::CB(0, kMemExportComputeConstantsRegister, 0, dxbc::Src::kYYYY));
    a.OpLd(index_dest, index_src, 0b0001,
           dxbc::Src::T(0, kMemExportComputeIndexBufferRegister));
    a.OpEndIf();
  }

  bool ConvertInstruction(const uint32_t* in, const uint32_t* end, std::vector<uint32_t>& out) {
    // Only types and indices of the operands are modified, the length stays the
    // same.
    uint32_t token = *(in++);
    out.push_back(token);
    while (token >> 31) {
      if (in >= end) {
        return Fail("truncated extended opcode");
      }
      token = *(in++);
      out.push_back(token);
    }
    while (in < end) {
      if (!ConvertOperand(in, end, out)) {
        return false;
      }
    }
    return true;
  }

  bool ConvertOperand(const uint32_t*& in, const uint32_t* end, std::vector<uint32_t>& out) {
    uint32_t token = *(in++);
    auto type = dxbc::OperandType((token >> 12) & 0xFF);
    uint32_t dimension = (token >> 20) & 3;
    size_t token_position = out.size();
    out.push_back(token);
    uint32_t extended = token;
    while (extended >> 31) {
      if (in >= end) {
        return Fail("truncated extended operand");
      }
      extended = *(in++);
      out.push_back(extended);
    }
    if (type == dxbc::OperandType::kImmediate32) {
      uint32_t components = (token & 3) == 1 ? 1 : 4;
      if (size_t(end - in) < components) {
        return Fail("truncated immediate operand");
      }
      out.insert(out.end(), in, in + components);
      in += components;
      return true;
    }
    bool is_input = type == dxbc::OperandType::kInput;
    bool is_output = type == dxbc::OperandType::kOutput;
    if (is_input || is_output) {
      if (dimension != 1 || ((token >> 22) & 7) != 0) {
        return Fail("dynamically indexed vertex shader input or output");
      }
      out[token_position] =
          (token & ~(uint32_t(0xFF) << 12)) | (uint32_t(dxbc::OperandType::kTemp) << 12);
    }
    for (uint32_t i = 0; i < dimension; ++i) {
      // 0 - 32-bit immediate, 2 - relative, 3 - both.
      uint32_t representation = (token >> (22 + 3 * i)) & 7;
      if (representation != 0 && representation != 2 && representation != 3) {
        return Fail("unsupported operand index representation");
      }
      if (representation != 2) {
        if (in >= end) {
          return Fail("truncated operand index");
        }
        uint32_t index = *(in++);
        if (is_input) {
          if (index != 0) {
            return Fail("unexpected vertex shader input");
          }
          index = vertex_index_temp_;
        } else if (is_output) {
          index += first_output_temp_;
        }
        out.push_back(index);
      }
      if (representation != 0) {
        if (in >= end) {
          return Fail("truncated relative operand index");
        }
        if (!ConvertOperand(in, end, out)) {
          return false;
        }
      }
    }
    return true;
  }

  std::string& error_;
  uint32_t temp_count_ = 0;
  uint32_t vertex_index_temp_ = 0;
  uint32_t first_output_temp_ = 0;
};

}  // namespace

void BuildConstantColorPixelShader(bool is_uint, std::vector<uint32_t>& container_out) {
  ScopedShaderModel5_0 scoped_shader_model;
  std::vector<Blob> blobs;
  blobs.emplace_back(kFourCCInputSignature, kEmptySignature);
  // SV_Target0.
  std::vector<uint32_t> output_signature = {
      1, 8,
      // Semantic name offset, semantic index, system value (undefined for
      // SV_Target), component type (1 - uint, 3 - float), register, masks.
      32, 0, 0, is_uint ? UINT32_C(1) : UINT32_C(3), 0, 0b1111};
  dxbc::AppendAlignedString(output_signature, "SV_Target");
  blobs.emplace_back(kFourCCOutputSignature, std::move(output_signature));
  std::vector<uint32_t> program;
  program.push_back(dxbc::VersionToken(dxbc::ProgramType::kPixelShader, 5, 0));
  program.push_back(0);
  dxbc::Statistics stat;
  std::memset(&stat, 0, sizeof(stat));
  dxbc::Assembler a(program, stat);
  a.OpDclGlobalFlags(0);
  a.OpDclConstantBuffer(dxbc::Src::CB(dxbc::Src::Dcl, 0, 0, 0), 1);
  a.OpDclOutput(dxbc::Dest::O(0));
  a.OpMov(dxbc::Dest::O(0), dxbc::Src::CB(0, 0, 0));
  a.OpRet();
  program[1] = uint32_t(program.size());
  blobs.emplace_back(kFourCCShaderEx, std::move(program));
  WriteContainer(blobs, container_out);
}

void BuildBitTestVertexShader(std::vector<uint32_t>& container_out) {
  ScopedShaderModel5_0 scoped_shader_model;
  std::vector<Blob> blobs;
  // Semantic name offset, semantic index, system value, component type (3 - float),
  // register, masks.
  std::vector<uint32_t> input_signature = {1, 8, 32, 0, 0, 3, 0, 0b0011 | (0b0011 << 8)};
  dxbc::AppendAlignedString(input_signature, "POSITION");
  blobs.emplace_back(kFourCCInputSignature, std::move(input_signature));
  std::vector<uint32_t> output_signature = {
      1, 8, 32, 0, uint32_t(dxbc::Name::kPosition), 3, 0, 0b1111};
  dxbc::AppendAlignedString(output_signature, "SV_Position");
  blobs.emplace_back(kFourCCOutputSignature, std::move(output_signature));
  std::vector<uint32_t> program;
  program.push_back(dxbc::VersionToken(dxbc::ProgramType::kVertexShader, 5, 0));
  program.push_back(0);
  dxbc::Statistics stat;
  std::memset(&stat, 0, sizeof(stat));
  dxbc::Assembler a(program, stat);
  a.OpDclGlobalFlags(0);
  a.OpDclConstantBuffer(dxbc::Src::CB(dxbc::Src::Dcl, 0, 0, 0), 1);
  a.OpDclResourceRaw(dxbc::Src::T(dxbc::Src::Dcl, 0, 0, 0));
  a.OpDclInput(dxbc::Dest::V1D(0, 0b0011));
  a.OpDclOutputSIV(dxbc::Dest::O(0), dxbc::Name::kPosition);
  a.OpDclTemps(1);
  a.OpLdRaw(dxbc::Dest::R(0, 0b0001), dxbc::Src::LU(0),
            dxbc::Src::T(0, 0, dxbc::Src::kXXXX));
  a.OpAnd(dxbc::Dest::R(0, 0b0001), dxbc::Src::R(0, dxbc::Src::kXXXX),
          dxbc::Src::CB(0, 0, 0, dxbc::Src::kXXXX));
  a.OpMovC(dxbc::Dest::O(0, 0b0011), dxbc::Src::R(0, dxbc::Src::kXXXX), dxbc::Src::V1D(0),
           dxbc::Src::LF(-2.0f));
  a.OpMov(dxbc::Dest::O(0, 0b1100), dxbc::Src::LF(0.0f, 0.0f, 0.0f, 1.0f));
  a.OpRet();
  program[1] = uint32_t(program.size());
  blobs.emplace_back(kFourCCShaderEx, std::move(program));
  WriteContainer(blobs, container_out);
}

bool ConvertMemExportVertexShaderToCompute(const void* dxbc, size_t dxbc_size,
                                           std::vector<uint32_t>& container_out,
                                           std::string& error_out) {
  ScopedShaderModel5_0 scoped_shader_model;
  error_out.clear();
  container_out.clear();
  if (dxbc_size < 32 || (dxbc_size & 3)) {
    error_out = "bad DXBC container size";
    return false;
  }
  std::vector<uint32_t> container(dxbc_size / sizeof(uint32_t));
  std::memcpy(container.data(), dxbc, dxbc_size);
  uint32_t blob_count = container[7];
  if (container[0] != kFourCCContainer || container[6] != dxbc_size ||
      blob_count > container.size() - 8) {
    error_out = "not a DXBC container";
    return false;
  }
  for (uint32_t i = 0; i < blob_count; ++i) {
    size_t offset = container[8 + i];
    if ((offset & 3) || offset + 8 > dxbc_size ||
        size_t(container[offset / 4 + 1]) > dxbc_size - offset - 8) {
      error_out = "bad DXBC blob";
      return false;
    }
    if (container[offset / 4] != kFourCCShaderEx) {
      continue;
    }
    std::vector<uint32_t> program;
    if (!MemExportConverter(error_out)
             .Convert(container.data() + offset / 4 + 2, container[offset / 4 + 1] / 4, program)) {
      return false;
    }
    std::vector<Blob> blobs;
    blobs.emplace_back(kFourCCInputSignature, kEmptySignature);
    blobs.emplace_back(kFourCCOutputSignature, kEmptySignature);
    blobs.emplace_back(kFourCCShaderEx, std::move(program));
    WriteContainer(blobs, container_out);
    return true;
  }
  error_out = "no shader program";
  return false;
}

}  // namespace rex::graphics::d3d11
