/**
 * @file        graphics/d3d11/shader_storage.h
 * @brief       Persistent storage of the guest shaders used by a title.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/graphics/xenos.h>

namespace rex::graphics::d3d11 {

// Remembers the guest microcode and the modifications of it that were drawn, so
// all of them can be translated and created before the title starts drawing.
//
// What's stored is the input of the translation and not the resulting DXBC,
// because translating takes much less time than creating the host shaders, and
// drivers have a cache for the latter. A stale translation can't be loaded this
// way, but modifications still have a meaning only for the same translator
// version and configuration, so the file is started over if they're different.
//
// The file is only appended to while running. Every record has a checksum. The
// file is cut at the first damaged record, such as an incomplete one written
// while the process was being terminated.
class ShaderStorage {
 public:
  static constexpr uint32_t kFormatVersion = 1;

  struct Shader {
    uint64_t ucode_hash = 0;
    xenos::ShaderType type = xenos::ShaderType::kVertex;
    // As in the guest memory (big-endian).
    std::vector<uint32_t> ucode;
    std::vector<uint64_t> modifications;
  };

  enum class OpenResult {
    kFailed,
    // No file existed.
    kCreated,
    // Written for a different version or configuration, or not recognized.
    kInvalidated,
    // Loaded, but something at the end was damaged and has been removed.
    kRecovered,
    kLoaded,
  };

  ShaderStorage() = default;
  ShaderStorage(const ShaderStorage&) = delete;
  ShaderStorage& operator=(const ShaderStorage&) = delete;
  ~ShaderStorage() { Close(); }

  OpenResult Open(const std::filesystem::path& path, uint32_t translator_version,
                  uint64_t configuration_key, std::vector<Shader>& shaders_out);
  void Close();
  bool IsOpen() const { return file_ != nullptr; }

  // Do nothing if already stored. The microcode must be stored before its
  // modifications.
  void StoreShader(uint64_t ucode_hash, xenos::ShaderType type, const uint32_t* ucode,
                   uint32_t ucode_dword_count);
  void StoreModification(uint64_t ucode_hash, uint64_t modification);

  static uint64_t HashUcode(const uint32_t* ucode, uint32_t ucode_dword_count);

 private:
  struct FileHeader {
    uint32_t magic;
    uint32_t format_version;
    uint32_t translator_version;
    uint32_t reserved;
    uint64_t configuration_key;
    uint64_t checksum;
  };
  enum class RecordType : uint32_t { kUcode = 1, kModification = 2 };
  struct RecordHeader {
    uint32_t magic;
    RecordType type;
    uint32_t shader_type;
    uint32_t payload_dword_count;
    uint64_t ucode_hash;
    uint64_t modification;
    uint64_t checksum;
  };

  static uint64_t CalculateChecksum(const FileHeader& header);
  static uint64_t CalculateChecksum(const RecordHeader& header, const uint32_t* payload);
  void Append(RecordHeader header, const uint32_t* payload);

  std::FILE* file_ = nullptr;
  std::unordered_map<uint64_t, std::unordered_set<uint64_t>> stored_;
};

}  // namespace rex::graphics::d3d11
