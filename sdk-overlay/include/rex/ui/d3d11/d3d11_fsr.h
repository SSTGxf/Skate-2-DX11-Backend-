/**
 * @file        rex/ui/d3d11/d3d11_fsr.h
 * @brief       AMD FidelityFX Super Resolution 1.0 on Direct3D 11.0
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include <rex/ui/d3d11/d3d11_api.h>

namespace rex::ui::d3d11 {

// Spatial upscaling of the image being presented (EASU), then sharpening it (RCAS). Doesn't
// know anything about the guest, so it can be tested alone. Not for use from multiple threads
// at once, except for the statistics.
class D3D11Fsr {
 public:
  enum class Path {
    kPixel,
    // EASU with a compute shader. RCAS always needs a pixel shader, as the back buffer can't be
    // written to otherwise on the feature level 11_0.
    kCompute8x8,
    kCompute16x16,
  };

  struct Settings {
    Path path = Path::kPixel;
    bool is_rcas_enabled = true;
    // In stops, 0 is the maximum sharpness.
    float sharpness = 0.2f;
  };

  struct Image {
    ID3D11ShaderResourceView* srv;
    uint32_t width;
    uint32_t height;
  };

  struct Destination {
    ID3D11RenderTargetView* rtv;
    // Of the image in it. May be partially outside.
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
  };

  struct Statistics {
    // Of the frames that have been measured.
    uint64_t frames = 0;
    uint64_t easu_nanoseconds = 0;
    uint64_t rcas_nanoseconds = 0;
    // Of the intermediate textures.
    uint64_t memory_bytes = 0;
  };

  // FSR 1.0 is made for up to 2x in each direction, so more is done in multiple steps.
  static constexpr uint32_t kMaxEasuPasses = 3;

  bool Initialize(ID3D11Device* device);

  // Whether there's something to do: upscaling along at least one axis, not downscaling along
  // the other one.
  static bool IsUseful(uint32_t source_width, uint32_t source_height, uint32_t dest_width,
                       uint32_t dest_height, const Settings& settings);

  // Leaves the state changed. The context may be deferred. If this returns false, nothing has
  // been drawn, and the image must be drawn in another way.
  bool Draw(ID3D11DeviceContext* context, const Image& source, const Destination& destination,
            const Settings& settings);

  // Reads the results of the measurements without waiting.
  void UpdateStatistics(ID3D11DeviceContext* immediate_context);
  // May be called from any thread.
  Statistics GetStatistics() const;

  // Frees everything depending on the size.
  void ReleaseTextures();

 private:
  // Like in fsr.hlsl.
  struct Constants {
    uint32_t easu[4][4];
    uint32_t rcas[4];
    int32_t output_offset[2];
    uint32_t output_size[2];
  };
  struct Texture {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    uint32_t width = 0;
    uint32_t height = 0;
  };
  struct Measurement {
    Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
    // Before EASU, between EASU and RCAS, and after RCAS.
    std::array<Microsoft::WRL::ComPtr<ID3D11Query>, 3> timestamps;
    bool is_pending = false;
  };

  bool EnsureTexture(Texture& texture, uint32_t width, uint32_t height);
  bool UpdateConstants(ID3D11DeviceContext* context, const Constants& constants);
  void DrawRectangle(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
                     ID3D11ShaderResourceView* source, const Destination& destination);

  ID3D11Device* device_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> easu_ps_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> rcas_ps_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> copy_ps_;
  // Null if textures can't be written to by compute shaders.
  std::array<Microsoft::WRL::ComPtr<ID3D11ComputeShader>, 2> easu_cs_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_state_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  std::array<Texture, kMaxEasuPasses> textures_;
  bool is_uav_supported_ = false;

  std::array<Measurement, 4> measurements_;
  uint32_t next_measurement_ = 0;
  std::atomic<uint64_t> stats_frames_{0};
  std::atomic<uint64_t> stats_easu_nanoseconds_{0};
  std::atomic<uint64_t> stats_rcas_nanoseconds_{0};
  std::atomic<uint64_t> stats_memory_bytes_{0};
};

}  // namespace rex::ui::d3d11
