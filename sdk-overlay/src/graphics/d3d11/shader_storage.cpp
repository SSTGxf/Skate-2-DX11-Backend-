/**
 * @file        graphics/d3d11/shader_storage.cpp
 * @brief       Persistent storage of the guest shaders used by a title.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/graphics/d3d11/shader_storage.h>

#include <cstddef>
#include <system_error>

#include <rex/filesystem.h>
#include <rex/hash.h>
#include <rex/logging.h>

namespace rex::graphics::d3d11 {

namespace {

constexpr uint32_t kFileMagic = 0x31445852;    // RXD1
constexpr uint32_t kRecordMagic = 0x52535852;  // RXSR
// Xenos microcode memory is much smaller.
constexpr uint32_t kMaxUcodeDwordCount = 1 << 16;

}  // namespace

uint64_t ShaderStorage::HashUcode(const uint32_t* ucode, uint32_t ucode_dword_count) {
  return XXH3_64bits(ucode, size_t(ucode_dword_count) * sizeof(uint32_t));
}

uint64_t ShaderStorage::CalculateChecksum(const FileHeader& header) {
  return XXH3_64bits(&header, offsetof(FileHeader, checksum));
}

uint64_t ShaderStorage::CalculateChecksum(const RecordHeader& header, const uint32_t* payload) {
  return XXH3_64bits_withSeed(payload, size_t(header.payload_dword_count) * sizeof(uint32_t),
                              XXH3_64bits(&header, offsetof(RecordHeader, checksum)));
}

ShaderStorage::OpenResult ShaderStorage::Open(const std::filesystem::path& path,
                                              uint32_t translator_version,
                                              uint64_t configuration_key,
                                              std::vector<Shader>& shaders_out,
                                              std::vector<Pipeline>* pipelines_out) {
  Close();
  shaders_out.clear();
  if (pipelines_out) {
    pipelines_out->clear();
  }

  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);

  OpenResult result = OpenResult::kCreated;
  uint64_t valid_size = 0;
  if (std::FILE* existing = rex::filesystem::OpenFile(path, "rb")) {
    result = OpenResult::kInvalidated;
    FileHeader header;
    if (std::fread(&header, sizeof(header), 1, existing) == 1 && header.magic == kFileMagic &&
        header.format_version == kFormatVersion &&
        header.translator_version == translator_version &&
        header.configuration_key == configuration_key &&
        header.checksum == CalculateChecksum(header)) {
      valid_size = sizeof(header);
      result = OpenResult::kLoaded;
      std::unordered_map<uint64_t, size_t> shader_indices;
      std::vector<uint32_t> payload;
      while (true) {
        RecordHeader record;
        size_t header_bytes = std::fread(&record, 1, sizeof(record), existing);
        if (!header_bytes) {
          break;
        }
        // Damaged unless everything below succeeds.
        result = OpenResult::kRecovered;
        if (header_bytes != sizeof(record) || record.magic != kRecordMagic ||
            record.payload_dword_count > kMaxUcodeDwordCount) {
          break;
        }
        payload.resize(record.payload_dword_count);
        if (record.payload_dword_count &&
            std::fread(payload.data(), sizeof(uint32_t), payload.size(), existing) !=
                payload.size()) {
          break;
        }
        if (record.checksum != CalculateChecksum(record, payload.data())) {
          break;
        }
        if (record.type == RecordType::kUcode) {
          if (record.ucode_hash != HashUcode(payload.data(), record.payload_dword_count) ||
              record.shader_type > uint32_t(xenos::ShaderType::kPixel)) {
            break;
          }
          if (shader_indices.emplace(record.ucode_hash, shaders_out.size()).second) {
            Shader& shader = shaders_out.emplace_back();
            shader.ucode_hash = record.ucode_hash;
            shader.type = xenos::ShaderType(record.shader_type);
            shader.ucode = payload;
            stored_[record.ucode_hash];
          }
        } else if (record.type == RecordType::kModification) {
          auto it = shader_indices.find(record.ucode_hash);
          if (it == shader_indices.end()) {
            break;
          }
          if (stored_[record.ucode_hash].emplace(record.modification).second) {
            shaders_out[it->second].modifications.push_back(record.modification);
          }
        } else if (record.type == RecordType::kPipeline) {
          if (record.ucode_hash != HashUcode(payload.data(), record.payload_dword_count)) {
            break;
          }
          if (stored_pipelines_.emplace(record.ucode_hash).second && pipelines_out) {
            pipelines_out->push_back(payload);
          }
        } else {
          break;
        }
        valid_size += sizeof(record) + payload.size() * sizeof(uint32_t);
        result = OpenResult::kLoaded;
      }
    }
    std::fclose(existing);
  }

  if (valid_size) {
    if (result == OpenResult::kRecovered) {
      std::filesystem::resize_file(path, valid_size, error);
      if (error) {
        REXGPU_ERROR("Failed to remove the damaged part of the shader storage {}: {}",
                     path.string(), error.message());
        return OpenResult::kRecovered;
      }
    }
    file_ = rex::filesystem::OpenFile(path, "ab");
  } else {
    file_ = rex::filesystem::OpenFile(path, "wb");
    if (file_) {
      FileHeader header = {};
      header.magic = kFileMagic;
      header.format_version = kFormatVersion;
      header.translator_version = translator_version;
      header.configuration_key = configuration_key;
      header.checksum = CalculateChecksum(header);
      std::fwrite(&header, sizeof(header), 1, file_);
      std::fflush(file_);
    }
  }
  if (!file_) {
    REXGPU_ERROR("Failed to open the shader storage {} for writing", path.string());
    return valid_size ? result : OpenResult::kFailed;
  }
  return result;
}

void ShaderStorage::Close() {
  if (file_) {
    std::fclose(file_);
    file_ = nullptr;
  }
  stored_.clear();
  stored_pipelines_.clear();
}

void ShaderStorage::Append(RecordHeader header, const uint32_t* payload) {
  header.magic = kRecordMagic;
  header.checksum = CalculateChecksum(header, payload);
  std::fwrite(&header, sizeof(header), 1, file_);
  if (header.payload_dword_count) {
    std::fwrite(payload, sizeof(uint32_t), header.payload_dword_count, file_);
  }
  // New shaders are rare, and the process may be terminated at any moment.
  std::fflush(file_);
}

void ShaderStorage::StoreShader(uint64_t ucode_hash, xenos::ShaderType type, const uint32_t* ucode,
                                uint32_t ucode_dword_count) {
  if (!file_ || !ucode_dword_count || ucode_dword_count > kMaxUcodeDwordCount ||
      !stored_.try_emplace(ucode_hash).second) {
    return;
  }
  RecordHeader header = {};
  header.type = RecordType::kUcode;
  header.shader_type = uint32_t(type);
  header.payload_dword_count = ucode_dword_count;
  header.ucode_hash = ucode_hash;
  Append(header, ucode);
}

void ShaderStorage::StoreModification(uint64_t ucode_hash, uint64_t modification) {
  if (!file_) {
    return;
  }
  auto it = stored_.find(ucode_hash);
  if (it == stored_.end() || !it->second.emplace(modification).second) {
    return;
  }
  RecordHeader header = {};
  header.type = RecordType::kModification;
  header.ucode_hash = ucode_hash;
  header.modification = modification;
  Append(header, nullptr);
}

void ShaderStorage::StorePipeline(const uint32_t* pipeline, uint32_t dword_count) {
  if (!file_ || !dword_count || dword_count > kMaxUcodeDwordCount) {
    return;
  }
  const uint64_t hash = HashUcode(pipeline, dword_count);
  if (!stored_pipelines_.emplace(hash).second) {
    return;
  }
  RecordHeader header = {};
  header.type = RecordType::kPipeline;
  header.payload_dword_count = dword_count;
  header.ucode_hash = hash;
  Append(header, pipeline);
}

}  // namespace rex::graphics::d3d11
