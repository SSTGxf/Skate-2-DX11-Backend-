// Included in d3d11_unit_test.cpp. FSR of the presenter against AMD's sample shader, with
// constants calculated here by the formulas of FsrEasuCon and FsrRcasCon.

struct FsrPixels {
  uint32_t width = 0, height = 0;
  std::vector<uint32_t> data;
  uint32_t operator()(uint32_t x, uint32_t y) const { return data[size_t(y) * width + x]; }
};

FsrPixels FsrReadback(ID3D11Device* device, ID3D11DeviceContext* context,
                      ID3D11Texture2D* texture) {
  D3D11_TEXTURE2D_DESC desc;
  texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  FsrPixels pixels;
  D3D11_MAPPED_SUBRESOURCE mapping;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) {
    return pixels;
  }
  context->CopyResource(staging.Get(), texture);
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapping))) {
    return pixels;
  }
  pixels.width = desc.Width;
  pixels.height = desc.Height;
  pixels.data.resize(size_t(desc.Width) * desc.Height);
  for (uint32_t y = 0; y < desc.Height; ++y) {
    std::memcpy(pixels.data.data() + size_t(y) * desc.Width,
                static_cast<const uint8_t*>(mapping.pData) + size_t(y) * mapping.RowPitch,
                desc.Width * sizeof(uint32_t));
  }
  context->Unmap(staging.Get(), 0);
  return pixels;
}

// The biggest and the average difference between components, of 1023.
uint32_t FsrDifference(const FsrPixels& a, const FsrPixels& b, uint32_t b_x, uint32_t b_y,
                       double& average_out) {
  uint32_t maximum = 0;
  uint64_t sum = 0;
  for (uint32_t y = 0; y < a.height; ++y) {
    for (uint32_t x = 0; x < a.width; ++x) {
      const uint32_t pixel_a = a(x, y), pixel_b = b(b_x + x, b_y + y);
      for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t difference = uint32_t(std::abs(int32_t((pixel_a >> (10 * i)) & 1023) -
                                                      int32_t((pixel_b >> (10 * i)) & 1023)));
        maximum = std::max(maximum, difference);
        sum += difference;
      }
    }
  }
  average_out = double(sum) / (3.0 * std::max(a.data.size(), size_t(1)));
  return maximum;
}

void TestFsr(ID3D11Device* device, ID3D11DeviceContext* context) {
  using rex::ui::d3d11::D3D11Fsr;
  const DXGI_FORMAT format = DXGI_FORMAT_R10G10B10A2_UNORM;
  auto create_texture = [&](uint32_t width, uint32_t height, const uint32_t* data) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags =
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA subresource = {data, width * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, data ? &subresource : nullptr, &texture)));
    return texture;
  };
  auto create_srv = [&](ID3D11Texture2D* texture) {
    ComPtr<ID3D11ShaderResourceView> srv;
    CHECK(SUCCEEDED(device->CreateShaderResourceView(texture, nullptr, &srv)));
    return srv;
  };

  // The reference.
  ComPtr<ID3D11ComputeShader> reference_easu, reference_rcas;
  CHECK(SUCCEEDED(device->CreateComputeShader(fsr_reference_easu_cs, sizeof(fsr_reference_easu_cs),
                                              nullptr, &reference_easu)));
  CHECK(SUCCEEDED(device->CreateComputeShader(fsr_reference_rcas_cs, sizeof(fsr_reference_rcas_cs),
                                              nullptr, &reference_rcas)));
  D3D11_SAMPLER_DESC sampler_desc = {};
  sampler_desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW =
      D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  ComPtr<ID3D11SamplerState> sampler;
  CHECK(SUCCEEDED(device->CreateSamplerState(&sampler_desc, &sampler)));
  auto dispatch_reference = [&](ID3D11ComputeShader* shader, ID3D11Texture2D* source,
                                const uint32_t (&constants)[20], uint32_t width, uint32_t height) {
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = sizeof(constants);
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA data = {constants, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    CHECK(SUCCEEDED(device->CreateBuffer(&desc, &data, &buffer)));
    ComPtr<ID3D11Texture2D> dest = create_texture(width, height, nullptr);
    ComPtr<ID3D11UnorderedAccessView> uav;
    CHECK(SUCCEEDED(device->CreateUnorderedAccessView(dest.Get(), nullptr, &uav)));
    ComPtr<ID3D11ShaderResourceView> srv = create_srv(source);
    context->ClearState();
    context->CSSetShader(shader, nullptr, 0);
    context->CSSetConstantBuffers(0, 1, buffer.GetAddressOf());
    context->CSSetSamplers(0, 1, sampler.GetAddressOf());
    context->CSSetShaderResources(0, 1, srv.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    context->Dispatch((width + 15) / 16, (height + 15) / 16, 1);
    context->ClearState();
    return dest;
  };
  auto as_uint = [](float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
  };

  D3D11Fsr fsr;
  CHECK(fsr.Initialize(device));
  ComPtr<ID3D11DeviceContext> deferred_context;
  CHECK(SUCCEEDED(device->CreateDeferredContext(0, &deferred_context)));

  struct Size {
    uint32_t input_width, input_height, output_width, output_height;
  };
  // The quality presets for a small output, odd sizes, one axis only, 1:1, and the size of the
  // game in a 1680x1050 window.
  const Size sizes[] = {{246, 138, 320, 180}, {213, 120, 320, 180}, {188, 106, 320, 180},
                        {160, 90, 320, 180},  {101, 57, 173, 113},  {64, 90, 127, 90},
                        {96, 64, 96, 64},     {1280, 720, 1680, 945}};
  uint32_t random = 1;
  uint32_t worst = 0;
  double worst_average = 0.0;
  for (const Size& size : sizes) {
    // Gradients, hard edges in many directions, thin lines and noise.
    std::vector<uint32_t> source(size_t(size.input_width) * size.input_height);
    for (uint32_t y = 0; y < size.input_height; ++y) {
      for (uint32_t x = 0; x < size.input_width; ++x) {
        random = random * 1664525 + 1013904223;
        uint32_t r = x * 1023 / size.input_width;
        uint32_t g = ((x * 3 + y * 5) / 23 + (x * 7 - y * 2) / 31) & 1 ? 940 : 60;
        uint32_t b = (x + y * 2) % 17 == 0 ? 1023 : y * 1023 / size.input_height;
        if (x > size.input_width * 3 / 4) {
          r = random >> 22;
          g = (random >> 12) & 1023;
        }
        source[size_t(y) * size.input_width + x] = r | (g << 10) | (b << 20) | (3u << 30);
      }
    }
    ComPtr<ID3D11Texture2D> source_texture =
        create_texture(size.input_width, size.input_height, source.data());
    ComPtr<ID3D11ShaderResourceView> source_srv = create_srv(source_texture.Get());

    const float input_width = float(size.input_width), input_height = float(size.input_height);
    // Rounded like in AMD's code.
    const float output_width_inv = 1.0f / float(size.output_width);
    const float output_height_inv = 1.0f / float(size.output_height);
    const float ratio_x = input_width * output_width_inv;
    const float ratio_y = input_height * output_height_inv;
    const uint32_t easu_constants[20] = {
        as_uint(ratio_x),
        as_uint(ratio_y),
        as_uint(0.5f * input_width * output_width_inv - 0.5f),
        as_uint(0.5f * input_height * output_height_inv - 0.5f),
        as_uint(1.0f / input_width),
        as_uint(1.0f / input_height),
        as_uint(1.0f / input_width),
        as_uint(-1.0f / input_height),
        as_uint(-1.0f / input_width),
        as_uint(2.0f / input_height),
        as_uint(1.0f / input_width),
        as_uint(2.0f / input_height),
        as_uint(0.0f),
        as_uint(4.0f / input_height)};
    const bool is_upscaling =
        size.output_width > size.input_width || size.output_height > size.input_height;
    ComPtr<ID3D11Texture2D> easu =
        is_upscaling ? dispatch_reference(reference_easu.Get(), source_texture.Get(),
                                          easu_constants, size.output_width, size.output_height)
                     : source_texture;

    // Where the image is in the window, with borders.
    constexpr uint32_t kX = 13, kY = 7;
    // Sharpest, default, least sharp, and only upscaling.
    for (float sharpness : {0.0f, 0.2f, 2.0f, -1.0f}) {
      const bool is_rcas_enabled = sharpness >= 0.0f;
      ComPtr<ID3D11Texture2D> expected = easu;
      if (is_rcas_enabled) {
        const uint32_t rcas_constants[20] = {as_uint(std::exp2(-sharpness))};
        expected = dispatch_reference(reference_rcas.Get(), easu.Get(), rcas_constants,
                                      size.output_width, size.output_height);
      }
      if (is_rcas_enabled) {
        // Only RCAS.
        ComPtr<ID3D11Texture2D> window =
            create_texture(size.output_width, size.output_height, nullptr);
        ComPtr<ID3D11RenderTargetView> rtv;
        CHECK(SUCCEEDED(device->CreateRenderTargetView(window.Get(), nullptr, &rtv)));
        ComPtr<ID3D11ShaderResourceView> easu_srv = create_srv(easu.Get());
        D3D11Fsr::Settings settings;
        settings.sharpness = sharpness;
        CHECK(fsr.Draw(context, {easu_srv.Get(), size.output_width, size.output_height},
                       {rtv.Get(), 0, 0, size.output_width, size.output_height}, settings));
        double average = 0.0;
        CHECK(FsrDifference(FsrReadback(device, context, expected.Get()),
                            FsrReadback(device, context, window.Get()), 0, 0, average) <= 1);
      }
      const FsrPixels expected_pixels = FsrReadback(device, context, expected.Get());
      for (D3D11Fsr::Path path : {D3D11Fsr::Path::kPixel, D3D11Fsr::Path::kCompute8x8,
                                  D3D11Fsr::Path::kCompute16x16}) {
        ComPtr<ID3D11Texture2D> window =
            create_texture(size.output_width + 2 * kX, size.output_height + 2 * kY, nullptr);
        ComPtr<ID3D11RenderTargetView> rtv;
        CHECK(SUCCEEDED(device->CreateRenderTargetView(window.Get(), nullptr, &rtv)));
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        deferred_context->ClearRenderTargetView(rtv.Get(), black);
        D3D11Fsr::Settings settings;
        settings.path = path;
        settings.is_rcas_enabled = is_rcas_enabled;
        settings.sharpness = std::max(sharpness, 0.0f);
        const bool is_drawn = fsr.Draw(
            deferred_context.Get(), {source_srv.Get(), size.input_width, size.input_height},
            {rtv.Get(), kX, kY, size.output_width, size.output_height}, settings);
        // Nothing to do if there's neither upscaling nor sharpening.
        CHECK(is_drawn == (is_upscaling || is_rcas_enabled));
        ComPtr<ID3D11CommandList> command_list;
        CHECK(SUCCEEDED(deferred_context->FinishCommandList(FALSE, &command_list)));
        context->ExecuteCommandList(command_list.Get(), TRUE);
        if (!is_drawn) {
          continue;
        }
        const FsrPixels pixels = FsrReadback(device, context, window.Get());
        fsr.UpdateStatistics(context);
        double average = 0.0;
        const uint32_t difference = FsrDifference(expected_pixels, pixels, kX, kY, average);
        // Rounding to 10 bits differs between render targets and unordered access views, by 1.
        // RCAS amplifies that a lot near black, where the ratio of neighbors depends on it, so
        // if the rounding of its input isn't the same as in the sample, only the average is
        // compared. RCAS itself is compared with the same input below.
        const bool is_input_same = !is_rcas_enabled || !is_upscaling || path != D3D11Fsr::Path::kPixel;
        worst_average = std::max(worst_average, average);
        if (is_input_same) {
          worst = std::max(worst, difference);
        }
        if ((is_input_same && difference > 1) || average > 1.0) {
          std::printf("FSR %ux%u to %ux%u, sharpness %.1f, path %u: up to %u/1023, average %.3f\n",
                      size.input_width, size.input_height, size.output_width, size.output_height,
                      sharpness, uint32_t(path), difference, average);
        }
        CHECK(!is_input_same || difference <= 1);
        CHECK(average <= 1.0);
        // The borders are still black.
        bool are_borders_black = true;
        for (uint32_t x = 0; x < pixels.width; ++x) {
          are_borders_black &= !(pixels(x, kY - 1) & 0x3FFFFFFF) &&
                               !(pixels(x, kY + size.output_height) & 0x3FFFFFFF);
        }
        for (uint32_t y = 0; y < pixels.height; ++y) {
          are_borders_black &= !(pixels(kX - 1, y) & 0x3FFFFFFF) &&
                               !(pixels(kX + size.output_width, y) & 0x3FFFFFFF);
        }
        CHECK(are_borders_black);
      }
    }
  }
  std::printf("FSR: up to %u/1023 from AMD's sample, average at most %.3f\n", worst, worst_average);

  // Not for downscaling, and more than 2x in steps.
  D3D11Fsr::Settings settings;
  CHECK(!D3D11Fsr::IsUseful(2560, 1440, 1680, 945, settings));
  CHECK(!D3D11Fsr::IsUseful(1280, 720, 1920, 700, settings));
  CHECK(D3D11Fsr::IsUseful(1280, 720, 1280, 720, settings));
  settings.is_rcas_enabled = false;
  CHECK(!D3D11Fsr::IsUseful(1280, 720, 1280, 720, settings));
  std::vector<uint32_t> white(32 * 18, 0xFFFFFFFF);
  ComPtr<ID3D11Texture2D> small_texture = create_texture(32, 18, white.data());
  ComPtr<ID3D11ShaderResourceView> small_srv = create_srv(small_texture.Get());
  for (uint32_t scale : {3u, 7u, 11u}) {
    ComPtr<ID3D11Texture2D> window = create_texture(32 * scale, 18 * scale, nullptr);
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(SUCCEEDED(device->CreateRenderTargetView(window.Get(), nullptr, &rtv)));
    // Partially outside.
    CHECK(fsr.Draw(context, {small_srv.Get(), 32, 18}, {rtv.Get(), -3, -2, 32 * scale + 6, 18 * scale + 4},
                   settings));
    const FsrPixels pixels = FsrReadback(device, context, window.Get());
    CHECK(std::all_of(pixels.data.begin(), pixels.data.end(),
                      [](uint32_t pixel) { return pixel == 0xFFFFFFFF; }));
  }
  CHECK(fsr.GetStatistics().memory_bytes);
  fsr.ReleaseTextures();
  CHECK(!fsr.GetStatistics().memory_bytes);
  context->ClearState();
}
