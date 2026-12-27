/**
 * @file        tests/gpu/xenos_assembler.h
 * @brief       Minimal Xenos microcode assembler for GPU backend tests.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include <rex/graphics/format/ucode.h>
#include <rex/graphics/xenos.h>

namespace rex::graphics::test {

// Source operand of an ALU instruction. The swizzle is absolute, 2 bits per
// component.
struct Src {
  uint32_t reg;
  bool is_temp;
  uint32_t swizzle = 0b11100100;
  bool negate = false;

  Src Swizzled(uint32_t x, uint32_t y, uint32_t z, uint32_t w) const {
    Src src = *this;
    src.swizzle = x | (y << 2) | (z << 4) | (w << 6);
    return src;
  }
  Src operator-() const {
    Src src = *this;
    src.negate = !negate;
    return src;
  }
  uint32_t RelativeSwizzle() const {
    uint32_t relative = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      relative |= ((((swizzle >> (2 * i)) & 3) - i) & 3) << (2 * i);
    }
    return relative;
  }
};
inline Src R(uint32_t index) { return Src{index, true}; }
inline Src C(uint32_t index) { return Src{index, false}; }

class XenosAssembler {
 public:
  using Export = ucode::ExportRegister;

  void Alloc(ucode::AllocType type, uint32_t size) {
    FinishExec(false);
    ucode::ControlFlowAllocInstruction cf;
    std::memset(&cf, 0, sizeof(cf));
    uint32_t dwords[2] = {size, 0};
    // alloc_type at 9, opcode at 12 of the high dword.
    dwords[1] = (uint32_t(type) << 9) | (uint32_t(ucode::ControlFlowOpcode::kAlloc) << 12);
    control_flow_.push_back({dwords[0], dwords[1]});
  }

  void VertexFetch(uint32_t dest, uint32_t src, uint32_t fetch_constant, xenos::VertexFormat format,
                   uint32_t stride_dwords, uint32_t offset_dwords, bool is_integer = false,
                   bool is_signed = false, uint32_t dest_swizzle = 0b011010001000) {
    std::array<uint32_t, 3> dwords;
    dwords[0] = uint32_t(ucode::FetchOpcode::kVertexFetch) | (src << 5) | (dest << 12) |
                (UINT32_C(1) << 19) | ((fetch_constant / 3) << 20) | ((fetch_constant % 3) << 25);
    dwords[1] = dest_swizzle | (uint32_t(is_signed) << 12) | (uint32_t(is_integer) << 13) |
                (uint32_t(format) << 16);
    dwords[2] = stride_dwords | (offset_dwords << 8);
    AddInstruction(dwords, true);
  }

  // 2D, using the filters from the fetch constant.
  void TextureFetch2D(uint32_t dest, uint32_t src, uint32_t fetch_constant) {
    std::array<uint32_t, 3> dwords;
    dwords[0] = uint32_t(ucode::FetchOpcode::kTextureFetch) | (src << 5) | (dest << 12) |
                (UINT32_C(1) << 19) | (fetch_constant << 20) | (UINT32_C(0b100100) << 26);
    dwords[1] = 0b011010001000 | (UINT32_C(3) << 12) | (UINT32_C(3) << 14) | (UINT32_C(3) << 16) |
                (UINT32_C(7) << 18) | (UINT32_C(7) << 21) | (UINT32_C(3) << 24) |
                (UINT32_C(3) << 26) | (UINT32_C(1) << 28);
    dwords[2] = uint32_t(xenos::FetchOpDimension::k2D) << 14;
    AddInstruction(dwords, true);
  }

  void Alu(ucode::AluVectorOpcode opcode, uint32_t dest, uint32_t write_mask, const Src& src1,
           const Src& src2, const Src& src3, bool is_export = false) {
    std::array<uint32_t, 3> dwords;
    dwords[0] = dest | (uint32_t(is_export) << 15) | (write_mask << 16) |
                (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26);
    dwords[1] = src3.RelativeSwizzle() | (src2.RelativeSwizzle() << 8) |
                (src1.RelativeSwizzle() << 16) | (uint32_t(src3.negate) << 24) |
                (uint32_t(src2.negate) << 25) | (uint32_t(src1.negate) << 26);
    dwords[2] = src3.reg | (src2.reg << 8) | (src1.reg << 16) | (uint32_t(opcode) << 24) |
                (uint32_t(src3.is_temp) << 29) | (uint32_t(src2.is_temp) << 30) |
                (uint32_t(src1.is_temp) << 31);
    AddInstruction(dwords, false);
  }
  void Mov(uint32_t dest, const Src& src, uint32_t write_mask = 0b1111) {
    Alu(ucode::AluVectorOpcode::kMax, dest, write_mask, src, src, R(0));
  }
  void MovExport(Export dest, const Src& src, uint32_t write_mask = 0b1111) {
    Alu(ucode::AluVectorOpcode::kMax, uint32_t(dest), write_mask, src, src, R(0), true);
  }
  void Mul(uint32_t dest, const Src& src1, const Src& src2, uint32_t write_mask = 0b1111) {
    Alu(ucode::AluVectorOpcode::kMul, dest, write_mask, src1, src2, R(0));
  }
  void MadExport(Export dest, const Src& src1, const Src& src2, const Src& src3,
                 uint32_t write_mask = 0b1111) {
    Alu(ucode::AluVectorOpcode::kMad, uint32_t(dest), write_mask, src1, src2, src3, true);
  }

  std::vector<uint32_t> Assemble() {
    FinishExec(true);
    if (control_flow_.size() & 1) {
      control_flow_.push_back({0, 0});
    }
    uint32_t control_flow_instruction_count = uint32_t(control_flow_.size() / 2);
    std::vector<uint32_t> ucode;
    for (size_t i = 0; i < control_flow_.size(); i += 2) {
      std::array<uint32_t, 2> a = control_flow_[i], b = control_flow_[i + 1];
      auto relocate = [&](std::array<uint32_t, 2>& cf) {
        uint32_t opcode = cf[1] >> 12;
        if (opcode == uint32_t(ucode::ControlFlowOpcode::kExec) ||
            opcode == uint32_t(ucode::ControlFlowOpcode::kExecEnd)) {
          cf[0] += control_flow_instruction_count;
        }
      };
      relocate(a);
      relocate(b);
      ucode.push_back(a[0]);
      ucode.push_back(a[1] | (b[0] << 16));
      ucode.push_back((b[0] >> 16) | (b[1] << 16));
    }
    for (const auto& instruction : instructions_) {
      ucode.insert(ucode.end(), instruction.begin(), instruction.end());
    }
    return ucode;
  }

 private:
  void AddInstruction(const std::array<uint32_t, 3>& dwords, bool is_fetch) {
    if (instructions_.size() - exec_start_ >= 6) {
      FinishExec(false);
    }
    // Serialize everything for simplicity.
    exec_sequence_ |= (uint32_t(is_fetch) | 0b10) << (2 * (instructions_.size() - exec_start_));
    instructions_.push_back(dwords);
  }
  void FinishExec(bool is_end) {
    uint32_t count = uint32_t(instructions_.size() - exec_start_);
    if (!count && !is_end) {
      return;
    }
    control_flow_.push_back(
        {uint32_t(exec_start_) | (count << 12) | (exec_sequence_ << 16),
         uint32_t(is_end ? ucode::ControlFlowOpcode::kExecEnd : ucode::ControlFlowOpcode::kExec)
             << 12});
    exec_start_ = instructions_.size();
    exec_sequence_ = 0;
  }

  std::vector<std::array<uint32_t, 2>> control_flow_;
  std::vector<std::array<uint32_t, 3>> instructions_;
  size_t exec_start_ = 0;
  uint32_t exec_sequence_ = 0;
};

}  // namespace rex::graphics::test
