#ifdef ENABLE_DX11

#include "fast/backends/gfx_direct3d11_floor_fog.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

#include <windows.h>

#include "spdlog/spdlog.h"

// See gfx_dxgi.cpp
void ThrowIfFailed(HRESULT res);

namespace Fast {

using Microsoft::WRL::ComPtr;

namespace {
constexpr int STEPS = 10;           // along a line of sight
constexpr int PRESSURE_ROUNDS = 8;  // more of them make the swirls livelier
constexpr float FOG_RETURNS = 3.5f; // seconds
constexpr int NOISE_SIZE = 64;
constexpr double NOISE_REPEATS = 1000.0; // seconds after which the drifting noise is where it was
constexpr double SHORTEST_STEP = 1.0 / 75.0, LONGEST_STEP = 1.0 / 40.0; // seconds between two steps of the stirring
constexpr double PAUSE = 0.5;                                           // after this long without fog it starts afresh
constexpr float JUMP = 200.0f; // a body that is this far from where it was didn't move there through the fog

// Soft noise that repeats, made of several layers with so many cells each, from 0 to 1.
std::vector<float> MakeNoise(std::initializer_list<int> layers, uint32_t& seed) {
    const auto random = [&seed]() {
        seed = (seed ^ seed >> 15) * 0x2c1b3c6du + 0x9e3779b9u;
        return (float)(seed / 4294967296.0);
    };
    std::vector<float> sum(NOISE_SIZE * NOISE_SIZE * NOISE_SIZE);
    float strength = 1.0f;
    for (const int cells : layers) {
        std::vector<float> values(cells * cells * cells);
        std::generate(values.begin(), values.end(), random);
        const auto corner = [cells](int at) { return at * cells / NOISE_SIZE; };
        const auto share = [cells](int at) {
            const float t = (float)(at * cells % NOISE_SIZE) / NOISE_SIZE;
            return t * t * (3.0f - 2.0f * t);
        };
        float* out = sum.data();
        for (int z = 0; z < NOISE_SIZE; z++) {
            for (int y = 0; y < NOISE_SIZE; y++) {
                for (int x = 0; x < NOISE_SIZE; x++, out++) {
                    for (int c = 0; c < 8; c++) {
                        const int i = (corner(x) + (c & 1)) % cells, j = (corner(y) + (c >> 1 & 1)) % cells,
                                  k = (corner(z) + (c >> 2)) % cells;
                        *out += strength * values[i + cells * (j + cells * k)] * (c & 1 ? share(x) : 1.0f - share(x)) *
                                (c & 2 ? share(y) : 1.0f - share(y)) * (c & 4 ? share(z) : 1.0f - share(z));
                    }
                }
            }
        }
        strength *= 0.5f;
    }
    const auto [lowest, highest] = std::minmax_element(sum.begin(), sum.end());
    const float from = *lowest, range = *highest - *lowest;
    for (float& value : sum) {
        value = (value - from) / range;
    }
    return sum;
}

// For values up to 65504. What is too small for a half float becomes 0.
uint16_t ToHalf(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = bits >> 16 & 0x8000;
    const uint32_t rest = (bits & 0x7FFFFFFF) + 0x1000; // rounded
    if (rest < 113u << 23) {
        return (uint16_t)sign;
    }
    return (uint16_t)(sign | std::min(rest - (112u << 23), 0x0F7FE000u) >> 13);
}
} // namespace

// FloorFogCB in the shader
struct FloorFogD3D11::Constants {
    float toWorld[4][4];
    float eye[4];
    float room[4];
    float layer[4];
    float deep[4];
    float pale[4];
    float view[4];
    float halfSize[4];
    float stir[4];
    float counts[4];
    float lampAt[FLOOR_FOG_LAMPS][4];
    float lampColor[FLOOR_FOG_LAMPS][4];
    float body[FLOOR_FOG_BODIES][4];
    float move[FLOOR_FOG_BODIES][4];
};

FloorFogD3D11::FloorFogD3D11(ID3D11Device* device, ID3D11DeviceContext* context, std::string source, Compile compile,
                             BackgroundWorkers& workers)
    : mDevice(device), mContext(context),
      mSource("#define MAP " + std::to_string(FLOOR_FOG_MAP) + ".0\n#define REACH " + std::to_string(FLOOR_FOG_REACH) +
              ".0\n#define BODIES " + std::to_string(FLOOR_FOG_BODIES) + "\n#define LAMPS " +
              std::to_string(FLOOR_FOG_LAMPS) + "\n" + source),
      mCompile(std::move(compile)), mWorkers(workers) {
    D3D11_BUFFER_DESC buffer = {};
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.ByteWidth = sizeof(Constants);
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ThrowIfFailed(mDevice->CreateBuffer(&buffer, nullptr, mConstants.GetAddressOf()));

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ThrowIfFailed(mDevice->CreateSamplerState(&sampler, mSamplers[0].GetAddressOf()));
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ThrowIfFailed(mDevice->CreateSamplerState(&sampler, mSamplers[1].GetAddressOf()));

    D3D11_RASTERIZER_DESC rasterizer = {};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    ThrowIfFailed(mDevice->CreateRasterizerState(&rasterizer, mRasterizer.GetAddressOf()));
    const D3D11_DEPTH_STENCIL_DESC depth = {};
    ThrowIfFailed(mDevice->CreateDepthStencilState(&depth, mNoDepth.GetAddressOf()));

    D3D11_BLEND_DESC blend = {};
    D3D11_RENDER_TARGET_BLEND_DESC& target = blend.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = D3D11_BLEND_ONE;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ZERO; // It stays 1, as everywhere
    target.DestBlendAlpha = D3D11_BLEND_ONE;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ThrowIfFailed(mDevice->CreateBlendState(&blend, mBlend.GetAddressOf()));

    const std::pair<Maps*, DXGI_FORMAT> formats[] = { { &mAir, DXGI_FORMAT_R16G16_FLOAT },
                                                      { &mPressure, DXGI_FORMAT_R16_FLOAT },
                                                      { &mFog, DXGI_FORMAT_R16G16B16A16_FLOAT } };
    for (const auto& [maps, format] : formats) {
        maps->now = MakeMap(FLOOR_FOG_MAP, FLOOR_FOG_MAP, format);
        maps->next = MakeMap(FLOOR_FOG_MAP, FLOOR_FOG_MAP, format);
    }
    mWorkers.Add([this]() { Prepare(); }, true);
}

FloorFogD3D11::Map FloorFogD3D11::MakeMap(uint32_t width, uint32_t height, DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(mDevice->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
    Map map;
    map.width = width;
    map.height = height;
    ThrowIfFailed(mDevice->CreateRenderTargetView(texture.Get(), nullptr, map.target.GetAddressOf()));
    ThrowIfFailed(mDevice->CreateShaderResourceView(texture.Get(), nullptr, map.view.GetAddressOf()));
    return map;
}

ComPtr<ID3D11PixelShader> FloorFogD3D11::MakePixelShader(const std::string& source, const char* entry) {
    const ComPtr<ID3DBlob> code = mCompile(source, entry, "ps_5_0");
    ComPtr<ID3D11PixelShader> shader;
    ThrowIfFailed(
        mDevice->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.GetAddressOf()));
    return shader;
}

// In the background: about half a second of work the first time
void FloorFogD3D11::Prepare() {
    try {
        const std::string source = "#define SAMPLES 1\n" + mSource;
        const ComPtr<ID3DBlob> code = mCompile(source, "VSMain", "vs_5_0");
        ThrowIfFailed(mDevice->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                  mVertexShader.GetAddressOf()));
        constexpr const char* NAMES[NUM_PASSES] = { "PSAir", "PSPressure", "PSFlow", "PSFog", "PSMarch", "PSSmooth" };
        for (int i = 0; i < NUM_PASSES; i++) {
            mShaders[i] = MakePixelShader(source, NAMES[i]);
        }

        uint32_t seed = 7;
        const std::vector<float> billows = MakeNoise({ 4, 8, 16 }, seed), wisps = MakeNoise({ 5, 10, 20, 40 }, seed);
        std::vector<uint8_t> texels(billows.size() * 2);
        for (size_t i = 0; i < billows.size(); i++) {
            texels[i * 2] = (uint8_t)(billows[i] * 255.0f);
            texels[i * 2 + 1] = (uint8_t)(wisps[i] * 255.0f);
        }
        D3D11_TEXTURE3D_DESC desc = {};
        desc.Width = desc.Height = desc.Depth = NOISE_SIZE;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8_UNORM;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data = { texels.data(), NOISE_SIZE * 2, NOISE_SIZE * NOISE_SIZE * 2 };
        ComPtr<ID3D11Texture3D> texture;
        ThrowIfFailed(mDevice->CreateTexture3D(&desc, &data, texture.GetAddressOf()));
        ThrowIfFailed(mDevice->CreateShaderResourceView(texture.Get(), nullptr, mNoise.GetAddressOf()));
        mReady = true;
    } catch (const std::exception& e) { SPDLOG_ERROR("No fog on floors: {}", e.what()); }
}

FloorFogD3D11::DepthShaders& FloorFogD3D11::GetDepthShaders(uint32_t samples) {
    const auto [it, first] = mDepthShaders.try_emplace(samples);
    DepthShaders* shaders = &it->second; // It stays where it is when others are added.
    if (first) {
        mWorkers.Add(
            [this, shaders, samples]() {
                try {
                    const std::string source = "#define SAMPLES " + std::to_string(samples) + "\n" + mSource;
                    shaders->depth = MakePixelShader(source, "PSDepth");
                    shaders->blend = MakePixelShader(source, "PSBlend");
                    shaders->ready = true;
                } catch (const std::exception& e) { SPDLOG_ERROR("No fog on floors: {}", e.what()); }
            },
            true);
    }
    return *shaders;
}

void FloorFogD3D11::Upload(const Constants& constants) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    ThrowIfFailed(mContext->Map(mConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
    memcpy(mapped.pData, &constants, sizeof(constants));
    mContext->Unmap(mConstants.Get(), 0);
}

// maps: for t0 and on. part: of the target, nullptr = all of it
void FloorFogD3D11::Run(ID3D11PixelShader* shader, const Map& target,
                        std::initializer_list<ID3D11ShaderResourceView*> maps, const Part* part) {
    ID3D11ShaderResourceView* const none[6] = {};
    mContext->PSSetShaderResources(0, ARRAYSIZE(none), none); // One of them may be the target
    mContext->OMSetRenderTargets(1, target.target.GetAddressOf(), nullptr);
    D3D11_VIEWPORT viewport = { 0.0f, 0.0f, (float)target.width, (float)target.height, 0.0f, 1.0f };
    if (part != nullptr) {
        const float left = (float)std::max(part->left, 0), top = (float)std::max(part->top, 0);
        viewport = { left,
                     top,
                     std::min((float)part->right, viewport.Width) - left,
                     std::min((float)part->bottom, viewport.Height) - top,
                     0.0f,
                     1.0f };
    }
    mContext->RSSetViewports(1, &viewport);
    mContext->PSSetShaderResources(0, (UINT)maps.size(), maps.begin());
    mContext->PSSetShader(shader, nullptr, 0);
    mContext->Draw(3, 0);
}

void FloorFogD3D11::Step(Constants& constants) {
    Upload(constants);
    Run(mShaders[AIR].Get(), mAir.next, { mAir.now.view.Get() });
    mAir.Swap();
    for (int i = 0; i < PRESSURE_ROUNDS; i++) {
        Run(mShaders[PRESSURE].Get(), mPressure.next, { mAir.now.view.Get(), mPressure.now.view.Get() });
        mPressure.Swap();
    }
    Run(mShaders[FLOW].Get(), mAir.next, { mAir.now.view.Get(), mPressure.now.view.Get() });
    mAir.Swap();
    Run(mShaders[FOG].Get(), mFog.next, { mAir.now.view.Get(), nullptr, mFog.now.view.Get() });
    mFog.Swap();
}

// Not in every picture: many tiny steps would blur the map, and at 280 pictures a second nobody sees the difference.
void FloorFogD3D11::Stir(const FloorFogDraw& draw, Constants& constants) {
    const double passed = draw.seconds - mSeconds;
    const bool afresh = passed < 0.0 || passed > PAUSE ||
                        std::hypot(draw.here[0] - mHere[0], draw.here[1] - mHere[1]) > FLOOR_FOG_REACH / 2.0f;
    if (!afresh && passed < SHORTEST_STEP) {
        return;
    }
    if (afresh) {
        const float nothing[4] = {};
        for (const Maps* maps : { &mAir, &mPressure, &mFog }) {
            mContext->ClearRenderTargetView(maps->now.target.Get(), nothing);
        }
        mPlaces.clear();
    }
    mSeconds = draw.seconds;
    mHere[0] = draw.here[0];
    mHere[1] = draw.here[1];

    const int steps = afresh ? 1 : (int)std::ceil(passed / LONGEST_STEP);
    const size_t count = std::min(draw.bodies->size(), (size_t)FLOOR_FOG_BODIES);
    std::unordered_map<int32_t, std::pair<float, float>> places;
    std::pair<float, float> from[FLOOR_FOG_BODIES];
    for (size_t i = 0; i < count; i++) {
        const FloorFogBody& body = (*draw.bodies)[i];
        const auto last = mPlaces.find(body.id);
        const bool moved =
            last != mPlaces.end() && std::hypot(body.x - last->second.first, body.z - last->second.second) < JUMP;
        from[i] = moved ? last->second : std::pair{ body.x, body.z };
        places[body.id] = { body.x, body.z };
        constants.move[i][0] = body.speedX;
        constants.move[i][1] = body.speedZ;
        constants.move[i][2] = std::max(body.radius, 1.0f);
        constants.move[i][3] = std::clamp(body.touch, 0.0f, 1.0f);
    }
    mPlaces = std::move(places);
    constants.counts[0] = (float)count;
    constants.stir[0] = draw.here[0];
    constants.stir[1] = draw.here[1];
    constants.stir[2] = afresh ? 0.0f : (float)(passed / steps);
    constants.stir[3] = FOG_RETURNS;
    for (int step = 1; step <= steps; step++) {
        for (size_t i = 0; i < count; i++) {
            const FloorFogBody& body = (*draw.bodies)[i];
            for (int end = 0; end < 2; end++) { // where this step ends, and where it starts
                const float t = (float)(step - end) / (float)steps;
                constants.body[i][end * 2] = from[i].first + (body.x - from[i].first) * t;
                constants.body[i][end * 2 + 1] = from[i].second + (body.z - from[i].second) * t;
            }
        }
        Step(constants);
    }
}

void FloorFogD3D11::UpdateGround(const FloorFogDraw& draw) {
    auto& ground = mGrounds[draw.area];
    if (ground.texture == nullptr) {
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = desc.Height = FLOOR_FOG_CELLS;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R16G16_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ThrowIfFailed(mDevice->CreateTexture2D(&desc, nullptr, ground.texture.GetAddressOf()));
        ThrowIfFailed(mDevice->CreateShaderResourceView(ground.texture.Get(), nullptr, ground.view.GetAddressOf()));
    } else if (ground.version == draw.ground->version) {
        return;
    }
    ground.version = draw.ground->version;
    // Half floats are only exact near 0, and a room can lie high up.
    ground.base = (draw.fog->lowest + draw.fog->highest) * 0.5f;
    std::vector<uint16_t> texels;
    texels.reserve(draw.ground->cells.size() * 2);
    for (const auto& cell : draw.ground->cells) {
        for (const float value : { cell[0] - ground.base, cell[1] }) {
            texels.push_back(ToHalf(value));
        }
    }
    mContext->UpdateSubresource(ground.texture.Get(), 0, nullptr, texels.data(), FLOOR_FOG_CELLS * 4, 0);
}

void FloorFogD3D11::Draw(const FloorFogDraw& draw, const Picture& picture) {
    const DepthShaders& depth_shaders = GetDepthShaders(picture.samples);
    if (!mReady || !depth_shaders.ready) {
        return;
    }
    const uint32_t half_width = (picture.width + 1) / 2, half_height = (picture.height + 1) / 2;
    if (mHalfDepth.width != half_width || mHalfDepth.height != half_height) {
        mHalfDepth = MakeMap(half_width, half_height, DXGI_FORMAT_R32_FLOAT);
        for (Map& map : mHalfFog) {
            map = MakeMap(half_width, half_height, DXGI_FORMAT_R16G16B16A16_FLOAT);
        }
    }
    UpdateGround(draw);

    const FloorFogArea& fog = *draw.fog;
    Constants constants = {};
    const auto set = [](float(&out)[4], float x, float y, float z, float w) {
        out[0] = x;
        out[1] = y;
        out[2] = z;
        out[3] = w;
    };
    memcpy(constants.toWorld, draw.toWorld, sizeof(constants.toWorld));
    set(constants.eye, draw.eye[0], draw.eye[1], draw.eye[2], (float)std::fmod(draw.seconds, NOISE_REPEATS));
    set(constants.room, fog.x, fog.z, 1.0f / fog.width, 1.0f / fog.depth);
    set(constants.layer, fog.lowest, fog.highest, fog.height, fog.density);
    const float(&light)[3] = draw.light;
    set(constants.deep, 0.22f * light[0], 0.36f * light[1], 0.52f * light[2], mGrounds[draw.area].base);
    set(constants.pale, 0.74f * light[0], 0.90f * light[1], 1.00f * light[2], 0.0f);
    set(constants.view, picture.view.TopLeftX, picture.view.TopLeftY, 1.0f / picture.view.Width,
        1.0f / picture.view.Height);
    set(constants.halfSize, 1.0f / (float)half_width, 1.0f / (float)half_height, draw.toWorld[3][2],
        draw.toWorld[3][3]);
    set(constants.counts, 0.0f, (float)draw.numLamps, (float)STEPS, 0.0f);
    for (int i = 0; i < draw.numLamps; i++) {
        memcpy(constants.lampAt[i], draw.lamps[i], sizeof(constants.lampAt[i]));
        set(constants.lampColor[i], draw.lampColors[i][0], draw.lampColors[i][1], draw.lampColors[i][2], 0.0f);
    }

    mContext->IASetInputLayout(nullptr);
    mContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    mContext->VSSetShader(mVertexShader.Get(), nullptr, 0);
    mContext->PSSetConstantBuffers(0, 1, mConstants.GetAddressOf());
    ID3D11SamplerState* samplers[2] = { mSamplers[0].Get(), mSamplers[1].Get() };
    mContext->PSSetSamplers(0, 2, samplers);
    mContext->RSSetState(mRasterizer.Get());
    mContext->OMSetDepthStencilState(mNoDepth.Get(), 0);
    mContext->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);

    Stir(draw, constants);
    const float* seen = draw.part;
    if (seen[0] >= seen[2] || seen[1] >= seen[3]) {
        return;
    }
    // Every pass looks some pixels further than the one after it.
    const auto& view = picture.view;
    const auto edge = [](float start, float size, float share, float more) {
        return (int)std::floor(start + size * share + more);
    };
    const Part full = { edge(view.TopLeftX, view.Width, seen[0], 0.0f), edge(view.TopLeftY, view.Height, seen[1], 0.0f),
                        edge(view.TopLeftX, view.Width, seen[2], 1.0f),
                        edge(view.TopLeftY, view.Height, seen[3], 1.0f) };
    const auto half = [&full](int more) {
        return Part{ full.left / 2 - more, full.top / 2 - more, full.right / 2 + 1 + more, full.bottom / 2 + 1 + more };
    };
    const Part smoothed = half(2), marched = half(5);
    Upload(constants);
    ID3D11ShaderResourceView* half_depth = mHalfDepth.view.Get();
    Run(depth_shaders.depth.Get(), mHalfDepth, { picture.depth }, &marched);
    Run(mShaders[MARCH].Get(), mHalfFog[0],
        { nullptr, half_depth, mFog.now.view.Get(), mGrounds[draw.area].view.Get(), mNoise.Get() }, &marched);
    Run(mShaders[SMOOTH].Get(), mHalfFog[1], { nullptr, half_depth, nullptr, nullptr, nullptr, mHalfFog[0].view.Get() },
        &smoothed);

    mContext->OMSetBlendState(mBlend.Get(), nullptr, 0xFFFFFFFF);
    mContext->RSSetState(picture.rasterizer);
    Map target;
    target.target = picture.target;
    target.width = picture.width;
    target.height = picture.height;
    Run(depth_shaders.blend.Get(), target,
        { picture.depth, half_depth, nullptr, nullptr, nullptr, mHalfFog[1].view.Get() }, &full);
    ID3D11ShaderResourceView* const none[6] = {};
    mContext->PSSetShaderResources(0, ARRAYSIZE(none), none);
}

} // namespace Fast
#endif
