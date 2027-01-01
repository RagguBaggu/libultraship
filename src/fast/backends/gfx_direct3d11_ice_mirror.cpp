#ifdef ENABLE_DX11

#include "fast/backends/gfx_direct3d_common.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <windows.h>

#include "spdlog/spdlog.h"

// See gfx_dxgi.cpp
void ThrowIfFailed(HRESULT res);

namespace Fast {

using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT IMAGE_SAMPLES = 4;
constexpr UINT TURN_REGISTER = 7;
constexpr UINT FIRST_SIZE = 2 << 20, LARGEST_SIZE = 64 << 20; // of the buffers for corners, in bytes
constexpr int NOISE_SIZE = 256;

// What the vertex shaders of the mirror image do in addition. See IceMirrorDraw for the numbers.
constexpr const char* TURN = R"(
cbuffer IceMirrorTurnCB : register(b7) {
    float4 mirror_height; // above the mirror
    float4 mirror_up;
    float4 mirror_cut; // nothing is drawn where the product with this is below 0
}
struct MirrorVSOutput {
    PSInput v;
    float2 cut : SV_ClipDistance0;
};
MirrorVSOutput Mirrored(PSInput v) {
    MirrorVSOutput result;
    result.cut.x = dot(v.position, mirror_cut);
    v.position -= 2.0 * dot(v.position, mirror_height) * mirror_up;
    result.v = v;
    result.cut.y = v.position.w - v.position.z;
    return result;
}
)";

// Changes one of the vertex shaders so that it puts out what TURN makes of its result.
void TurnOutput(std::string& source, const std::string& type, const std::string& name, const std::string& before,
                const std::string& result) {
    const std::string head = type + " " + name + "(", tail = "return result;";
    const size_t start = source.find(head);
    const size_t end = start != std::string::npos ? source.find(tail, start) : start;
    if (end == std::string::npos) {
        throw std::runtime_error("No " + name + " that could be mirrored");
    }
    source.replace(end, tail.size(), "return Mirrored(" + result + ");");
    source.replace(start, type.size(), before + "MirrorVSOutput");
}

// Soft noise that repeats, made of several layers with so many cells each, from 0 to 1.
std::vector<float> MakeSoftNoise(std::initializer_list<int> layers, uint32_t& seed) {
    std::vector<float> sum(NOISE_SIZE * NOISE_SIZE);
    float strength = 1.0f;
    for (const int cells : layers) {
        std::vector<float> values(cells * cells);
        for (float& value : values) {
            seed = (seed ^ seed >> 15) * 0x2c1b3c6du + 0x9e3779b9u;
            value = (float)(seed / 4294967296.0);
        }
        const auto share = [cells](int at) {
            const float t = (float)(at * cells % NOISE_SIZE) / NOISE_SIZE;
            return t * t * (3.0f - 2.0f * t);
        };
        for (int y = 0; y < NOISE_SIZE; y++) {
            for (int x = 0; x < NOISE_SIZE; x++) {
                const int i = x * cells / NOISE_SIZE, j = y * cells / NOISE_SIZE;
                const auto value = [&](int a, int b) { return values[(i + a) % cells + cells * ((j + b) % cells)]; };
                const float u = share(x), v = share(y);
                sum[y * NOISE_SIZE + x] += strength * ((value(0, 0) * (1.0f - u) + value(1, 0) * u) * (1.0f - v) +
                                                       (value(0, 1) * (1.0f - u) + value(1, 1) * u) * v);
            }
        }
        strength /= 1.9f;
    }
    const auto [lowest, highest] = std::minmax_element(sum.begin(), sum.end());
    const float from = *lowest, range = *highest - *lowest;
    for (float& value : sum) {
        value = (value - from) / range;
    }
    return sum;
}

bool SameRect(const D3D11_RECT& a, const D3D11_RECT& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
} // namespace

// IceMirrorTurnCB above
struct IceMirrorD3D11::TurnConstants {
    float height[4], up[4], cut[4];
};

// IceMirrorCB in shaders/directx/ice_mirror.shader.hlsl
struct IceMirrorD3D11::LayConstants {
    float toWorld[4][4];
    float toPicture[4][4];
    float eye[4];
    float middle[4];
    float look[4];
    float color[4];
    float view[4];
    float size[4];
};

std::string IceMirrorD3D11::MirrorVertexShaders(std::string source) {
    // The static one first: it comes later in the source, and its struct has the clip distance of the usual picture.
    if (source.find("StaticVSOutput VSStatic(") != std::string::npos) {
        TurnOutput(source, "StaticVSOutput", "VSStatic", "", "result.v");
    }
    TurnOutput(source, "PSInput", "VSMain", TURN, "result");
    return source;
}

IceMirrorD3D11::IceMirrorD3D11(GfxRenderingAPIDX11& api) : mApi(api) {
    const std::optional<std::string> source = dx_include_fs("shaders/directx/ice_mirror.shader.hlsl");
    if (!source.has_value()) {
        SPDLOG_ERROR("No mirror images: their shader is missing. Does soh.o2r belong to this version of the game?");
    }
    mSource = source.value_or("");
    MakeStates();
    MakeNoise();
}

void IceMirrorD3D11::MakeStates() {
    ID3D11Device* device = mApi.mDevice.Get();
    const auto constants = [device](UINT size, ComPtr<ID3D11Buffer>& buffer) {
        D3D11_BUFFER_DESC desc = {};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = size;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ThrowIfFailed(device->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()));
    };
    constants(sizeof(TurnConstants), mTurnConstants);
    constants(sizeof(PointLightConstants), mPointLights);
    constants(sizeof(LayConstants), mLayConstants);

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ThrowIfFailed(device->CreateSamplerState(&sampler, mSamplers[0].GetAddressOf()));
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ThrowIfFailed(device->CreateSamplerState(&sampler, mSamplers[1].GetAddressOf()));

    D3D11_BLEND_DESC blend = {};
    D3D11_RENDER_TARGET_BLEND_DESC& target = blend.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ZERO; // It stays 1, as everywhere
    target.DestBlendAlpha = D3D11_BLEND_ONE;
    target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ThrowIfFailed(device->CreateBlendState(&blend, mBlend.GetAddressOf()));
}

// Slopes in the first two channels, large patches and fine grain in the others
void IceMirrorD3D11::MakeNoise() {
    uint32_t seed = 11;
    const std::vector<float> channels[4] = { MakeSoftNoise({ 5, 11, 23 }, seed), MakeSoftNoise({ 5, 11, 23 }, seed),
                                             MakeSoftNoise({ 4, 9, 21, 50 }, seed), MakeSoftNoise({ 40, 80 }, seed) };
    std::vector<std::vector<uint8_t>> levels(1);
    levels[0].resize(NOISE_SIZE * NOISE_SIZE * 4);
    for (size_t i = 0; i < levels[0].size(); i++) {
        levels[0][i] = (uint8_t)(channels[i % 4][i / 4] * 255.0f);
    }
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (int size = NOISE_SIZE; size > 1; size /= 2) {
        const std::vector<uint8_t>& from = levels.back();
        std::vector<uint8_t> to(from.size() / 4);
        for (size_t i = 0; i < to.size(); i++) {
            const size_t x = i / 4 % (size / 2) * 2, y = i / 4 / (size / 2) * 2;
            const auto texel = [&](size_t a, size_t b) { return from[((y + b) * size + x + a) * 4 + i % 4]; };
            to[i] = (uint8_t)((texel(0, 0) + texel(1, 0) + texel(0, 1) + texel(1, 1) + 2) / 4);
        }
        levels.push_back(std::move(to));
    }
    for (size_t i = 0; i < levels.size(); i++) {
        data.push_back({ levels[i].data(), (UINT)(NOISE_SIZE >> i) * 4, 0 });
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = NOISE_SIZE;
    desc.MipLevels = (UINT)levels.size();
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(mApi.mDevice->CreateTexture2D(&desc, data.data(), texture.GetAddressOf()));
    ThrowIfFailed(mApi.mDevice->CreateShaderResourceView(texture.Get(), nullptr, mNoise.GetAddressOf()));
}

// Those that lay the image into a picture with so many samples. They are compiled in the background.
IceMirrorD3D11::LayShaders& IceMirrorD3D11::GetLayShaders(uint32_t samples) {
    const auto [it, first] = mLayShaders.try_emplace(samples);
    LayShaders* shaders = &it->second; // It stays where it is when others are added.
    if (first) {
        mApi.mShaderWorkers.Add(
            [this, shaders, samples]() {
                try {
                    const std::string source = "#define SAMPLES " + std::to_string(samples) + "\n#define ABOVE " +
                                               std::to_string(ICE_MIRROR_ABOVE) + "\n#define BELOW " +
                                               std::to_string(ICE_MIRROR_BELOW) + "\n" + mSource;
                    const ComPtr<ID3DBlob> vertex = mApi.CompileShader(source, "VSMain", "vs_5_0");
                    const ComPtr<ID3DBlob> nearness = mApi.CompileShader(source, "PSNear", "ps_5_0");
                    const ComPtr<ID3DBlob> lay = mApi.CompileShader(source, "PSLay", "ps_5_0");
                    ThrowIfFailed(mApi.mDevice->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(),
                                                                   nullptr, shaders->vertex.GetAddressOf()));
                    ThrowIfFailed(mApi.mDevice->CreatePixelShader(nearness->GetBufferPointer(),
                                                                  nearness->GetBufferSize(), nullptr,
                                                                  shaders->nearness.GetAddressOf()));
                    ThrowIfFailed(mApi.mDevice->CreatePixelShader(lay->GetBufferPointer(), lay->GetBufferSize(),
                                                                  nullptr, shaders->lay.GetAddressOf()));
                    shaders->state = 1;
                } catch (const std::exception& e) {
                    SPDLOG_ERROR("No mirror images: {}", e.what());
                    shaders->state = -1;
                }
            },
            true);
    }
    return *shaders;
}

void IceMirrorD3D11::MakeTargets(uint32_t width, uint32_t height) {
    if (width == mWidth && height == mHeight) {
        return;
    }
    mWidth = width;
    mHeight = height;
    ID3D11Device* device = mApi.mDevice.Get();
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = IMAGE_SAMPLES;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, mDrawn.ReleaseAndGetAddressOf()));
    ThrowIfFailed(device->CreateRenderTargetView(mDrawn.Get(), nullptr, mTarget.ReleaseAndGetAddressOf()));

    desc.MipLevels = 0; // all of them
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, mImage.ReleaseAndGetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(mImage.Get(), nullptr, mImageView.ReleaseAndGetAddressOf()));

    desc.Format = DXGI_FORMAT_R16_FLOAT;
    ComPtr<ID3D11Texture2D> nearness;
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, nearness.GetAddressOf()));
    ThrowIfFailed(device->CreateRenderTargetView(nearness.Get(), nullptr, mNearTarget.ReleaseAndGetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(nearness.Get(), nullptr, mNearView.ReleaseAndGetAddressOf()));

    mDepth.Reset();
    mDepthView.Reset();
    mApi.CreateDepthStencilObjects(width, height, IMAGE_SAMPLES, mDepth.GetAddressOf(), mDepthView.GetAddressOf());
}

ID3D11DepthStencilState* IceMirrorD3D11::DepthState(uint8_t depth) {
    ComPtr<ID3D11DepthStencilState>& state = mDepthStates[depth];
    if (state == nullptr) { // the same as in ApplyDrawState
        D3D11_DEPTH_STENCIL_DESC desc = {};
        desc.DepthEnable = (depth & 3) != 0;
        desc.DepthWriteMask = depth & 2 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = (depth & 1) == 0 ? D3D11_COMPARISON_ALWAYS
                                          : (depth & 4 ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_LESS);
        ThrowIfFailed(mApi.mDevice->CreateDepthStencilState(&desc, state.GetAddressOf()));
    }
    return state.Get();
}

ID3D11RasterizerState* IceMirrorD3D11::Rasterizer(bool decal, StaticMeshCull cull) {
    ComPtr<ID3D11RasterizerState>& state = mRasterizers[decal ? 1 : 0][(int)cull];
    if (state == nullptr) {
        D3D11_RASTERIZER_DESC desc = {};
        desc.FillMode = D3D11_FILL_SOLID;
        desc.CullMode = cull == StaticMeshCull::None   ? D3D11_CULL_NONE
                        : cull == StaticMeshCull::Back ? D3D11_CULL_BACK
                                                       : D3D11_CULL_FRONT;
        desc.FrontCounterClockwise = false; // the other way round than usual, as everything is in a mirror
        desc.SlopeScaledDepthBias = decal ? mDecalBias : 0.0f;
        desc.ScissorEnable = true;
        ThrowIfFailed(mApi.mDevice->CreateRasterizerState(&desc, state.GetAddressOf()));
    }
    return state.Get();
}

void IceMirrorD3D11::Part::Clear() {
    kept.clear();
    constants.clear();
    textureSizes.clear();
    picture = 0;
}

// Gets a part ready to be filled.
void IceMirrorD3D11::Prepare(Part& part) {
    part.Clear();
    for (Corners& corners : part.corners) {
        if (corners.buffer == nullptr || (corners.full && corners.size < LARGEST_SIZE)) {
            corners.size = corners.buffer == nullptr ? FIRST_SIZE : corners.size * 2;
            D3D11_BUFFER_DESC desc = {};
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.ByteWidth = corners.size;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ThrowIfFailed(mApi.mDevice->CreateBuffer(&desc, nullptr, corners.buffer.ReleaseAndGetAddressOf()));
        }
        corners.used = 0;
        corners.full = false;
    }
}

bool IceMirrorD3D11::Start(const IceMirrorDraw& draw) {
    const FramebufferDX11& fb = mApi.mFrameBuffers[mApi.mCurrentFramebuffer];
    if (fb.depth_stencil_srv == nullptr || GetLayShaders(fb.msaa_level).state != 1) {
        return false;
    }
    mCurrentAfter = 1 - mCurrentAfter;
    for (Part* part : { &mBefore, &mAfter[mCurrentAfter] }) {
        Prepare(*part);
        part->view = draw;
        part->picture = mApi.mPicture;
    }
    mMade = mLaid = false;
    return true;
}

void IceMirrorD3D11::Forget() {
    for (Part* part : { &mBefore, &mAfter[0], &mAfter[1] }) {
        part->Clear();
    }
}

// Returns where they are now. There has to be room for them.
UINT IceMirrorD3D11::Put(Corners& corners, const void* data, UINT size) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    ThrowIfFailed(mApi.mContext->Map(corners.buffer.Get(), 0,
                                     corners.used == 0 ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0,
                                     &mapped));
    memcpy((char*)mapped.pData + corners.used, data, size);
    mApi.mContext->Unmap(corners.buffer.Get(), 0);
    corners.used += size;
    return corners.used - size;
}

// The current state of the renderer
IceMirrorD3D11::Kept& IceMirrorD3D11::Add(const Shaders& shaders, StaticMeshCull cull, bool sky) {
    Part& part = mMade ? mAfter[mCurrentAfter] : mBefore;
    Kept& kept = part.kept.emplace_back();
    kept.program = mApi.mShaderProgram;
    kept.shaders = shaders;
    kept.blend = mApi.mLastBlendState.Get();
    kept.depth =
        (mApi.mCurrentDepthTest ? 1 : 0) | (mApi.mCurrentDepthMask ? 2 : 0) | (mApi.mCurrentZmodeDecal ? 4 : 0);
    kept.cull = cull;
    kept.sky = sky;
    kept.viewport = mApi.mViewport;
    kept.scissor = mApi.mScissor;
    for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
        if (kept.program->usedTextures[i] && mApi.mCurrentTextureIds[i] < mApi.mTextures.size()) {
            const TextureData& texture = mApi.mTextures[mApi.mCurrentTextureIds[i]];
            kept.textures[i] = texture.resource_view;
            kept.samplers[i] = texture.sampler_state;
        }
    }
    if (mApi.mCurrentFilterMode == FILTER_THREE_POINT) {
        const uint8_t* sizes = (const uint8_t*)&mApi.mPerDrawCbData;
        constexpr size_t SIZE = sizeof(PerDrawCB);
        if (part.textureSizes.empty() ||
            memcmp(&part.textureSizes[part.textureSizes.size() - SIZE], sizes, SIZE) != 0) {
            part.textureSizes.insert(part.textureSizes.end(), sizes, sizes + SIZE);
        }
        kept.textureSizes = part.textureSizes.size() - SIZE;
    }
    return kept;
}

bool IceMirrorD3D11::KeepTriangles(const Shaders& shaders, StaticMeshCull cull, bool sky, const float* corners,
                                   size_t triangles, const ShadowedTriangles* shadowed, Place& place) {
    const ShaderProgramD3D11* program = mApi.mShaderProgram;
    if ((program->shader_id1 & SHADER_OPT(PRIM_DEPTH)) != 0) {
        return false;
    }
    Part& part = mMade ? mAfter[mCurrentAfter] : mBefore;
    const UINT count = (UINT)triangles * 3;
    const UINT strides[2] = { program->numFloats * (UINT)sizeof(float),
                              shadowed != nullptr ? (UINT)(shadowed->floats * sizeof(float)) : 0 };
    for (int i = 0; i < 2; i++) {
        if (part.corners[i].used + strides[i] * count > part.corners[i].size) {
            part.corners[i].full = true;
            return false;
        }
    }
    place.offsets[0] = Put(part.corners[0], corners, strides[0] * count);
    place.offsets[1] = shadowed != nullptr ? Put(part.corners[1], shadowed->values, strides[1] * count) : 0;
    for (int i = 0; i < 2; i++) {
        place.buffers[i] = part.corners[i].buffer.Get();
    }

    Kept& kept = Add(shaders, cull, sky);
    kept.corners = count;
    kept.shadeInputs = shadowed != nullptr ? shadowed->shadeInputs : 0;
    kept.lights = shadowed != nullptr ? shadowed->lights : 0;
    std::copy_n(place.offsets, 2, kept.offsets);
    std::copy_n(strides, 2, kept.strides);

    // The renderer splits long shapes. Here the parts become one again.
    if (part.kept.size() >= 2) {
        Kept& last = part.kept[part.kept.size() - 2];
        if (last.mesh == 0 && last.program == kept.program && last.shaders.kind == shaders.kind &&
            last.shaders.pixel == shaders.pixel && last.shaders.input == shaders.input && last.blend == kept.blend &&
            last.depth == kept.depth && last.cull == cull && last.sky == sky && last.shadeInputs == kept.shadeInputs &&
            last.lights == kept.lights && last.textureSizes == kept.textureSizes &&
            memcmp(&last.viewport, &kept.viewport, sizeof(kept.viewport)) == 0 &&
            SameRect(last.scissor, kept.scissor) &&
            std::equal(std::begin(kept.textures), std::end(kept.textures), last.textures) &&
            std::equal(std::begin(kept.samplers), std::end(kept.samplers), last.samplers) &&
            last.offsets[0] + last.corners * strides[0] == kept.offsets[0] &&
            (strides[1] == 0 || last.offsets[1] + last.corners * strides[1] == kept.offsets[1])) {
            last.corners += count;
            part.kept.pop_back();
        }
    }
    return true;
}

void IceMirrorD3D11::KeepMesh(const Shaders& shaders, StaticMeshCull cull, bool sky, uint32_t mesh,
                              const StaticMeshConstants& constants) {
    const ShaderProgramD3D11* program = mApi.mShaderProgram;
    if ((program->shader_id1 & SHADER_OPT(PRIM_DEPTH)) != 0) {
        return;
    }
    Kept& kept = Add(shaders, cull, sky);
    Part& part = mMade ? mAfter[mCurrentAfter] : mBefore;
    kept.mesh = mesh;
    kept.constants = (uint32_t)part.constants.size();
    part.constants.push_back(constants);
}

// Draws everything of a part once more, into the image.
void IceMirrorD3D11::DrawPart(const Part& part) {
    ID3D11DeviceContext* context = mApi.mContext.Get();
    const IceMirrorDraw& view = part.view;
    const Kept* last = nullptr;
    const ExtraShadersD3D11* last_vertex = nullptr;
    int turned = -1;
    for (const Kept& kept : part.kept) {
        const StaticMeshD3D11* mesh = nullptr;
        if (kept.mesh != 0) {
            const auto it = mApi.mStaticMeshes.find(kept.mesh);
            if (it == mApi.mStaticMeshes.end()) {
                continue; // deleted since
            }
            mesh = &it->second;
        }
        const ExtraShadersD3D11* vertex = mApi.GetExtraShaders(
            kept.program, kept.shaders.kind | ShaderProgramD3D11::MIRROR, GfxRenderingAPIDX11::When::Soon);
        if (vertex == nullptr) {
            continue; // not compiled yet
        }

        if (turned != (kept.sky ? 1 : 0)) {
            turned = kept.sky ? 1 : 0;
            TurnConstants constants = {};
            std::copy_n(kept.sky ? view.overEye : view.height, 4, constants.height);
            std::copy_n(view.up, 4, constants.up);
            if (!kept.sky) {
                std::copy_n(view.height, 4, constants.cut);
                for (int i = 0; i < 4; i++) {
                    constants.cut[i] -= view.cut * view.toWorld[3][i];
                }
                constants.cut[3] += view.cutAway;
            }
            mApi.UploadBuffer(mTurnConstants.Get(), &constants, sizeof(constants));
        }
        if (vertex != last_vertex) {
            context->VSSetShader(vertex->vertex.Get(), nullptr, 0);
        }
        if (last == nullptr || last->shaders.pixel != kept.shaders.pixel) {
            context->PSSetShader(kept.shaders.pixel, nullptr, 0);
        }
        if (last == nullptr || last->shaders.input != kept.shaders.input) {
            context->IASetInputLayout(kept.shaders.input);
        }
        if (last == nullptr || last->blend != kept.blend) {
            context->OMSetBlendState(kept.blend, nullptr, 0xFFFFFFFF);
        }
        if (last == nullptr || last->depth != kept.depth) {
            context->OMSetDepthStencilState(DepthState(kept.depth), 0);
        }
        if (last == nullptr || last->cull != kept.cull || ((last->depth ^ kept.depth) & 4) != 0) {
            context->RSSetState(Rasterizer((kept.depth & 4) != 0, kept.cull));
        }
        if (last == nullptr || memcmp(&last->viewport, &kept.viewport, sizeof(kept.viewport)) != 0) {
            const D3D11_VIEWPORT& v = kept.viewport;
            const D3D11_VIEWPORT half = {
                v.TopLeftX / 2.0f, v.TopLeftY / 2.0f, v.Width / 2.0f, v.Height / 2.0f, 0.0f, 1.0f
            };
            context->RSSetViewports(1, &half);
        }
        if (last == nullptr || !SameRect(last->scissor, kept.scissor)) {
            const D3D11_RECT& s = kept.scissor;
            const D3D11_RECT half = { s.left / 2, s.top / 2, (s.right + 1) / 2, (s.bottom + 1) / 2 };
            context->RSSetScissorRects(1, &half);
        }
        for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
            if (!kept.program->usedTextures[i]) {
                continue;
            }
            if (mTextures[i] != kept.textures[i].Get()) {
                mTextures[i] = kept.textures[i].Get();
                context->PSSetShaderResources(i, 1, &mTextures[i]);
            }
            if (mTextureSamplers[i] != kept.samplers[i].Get()) {
                mTextureSamplers[i] = kept.samplers[i].Get();
                context->PSSetSamplers(i, 1, &mTextureSamplers[i]);
            }
        }
        if (!part.textureSizes.empty() && (last == nullptr || last->textureSizes != kept.textureSizes)) {
            mApi.UploadBuffer(mApi.mPerDrawCb.Get(), &part.textureSizes[kept.textureSizes], sizeof(PerDrawCB));
        }

        if (mesh != nullptr) {
            const UINT stride = sizeof(StaticMeshVertex), offset = 0;
            mApi.UploadBuffer(mApi.mStaticMeshCb.Get(), &part.constants[kept.constants], sizeof(StaticMeshConstants));
            context->IASetVertexBuffers(0, 1, mesh->vertex_buffer.GetAddressOf(), &stride, &offset);
            context->IASetIndexBuffer(mesh->index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
            context->DrawIndexed(mesh->num_indices, 0, 0);
        } else {
            if (kept.shadeInputs != 0 && (last == nullptr || last->mesh != 0 || last->shadeInputs != kept.shadeInputs ||
                                          last->lights != kept.lights)) {
                const StaticMeshConstants constants =
                    GfxRenderingAPIDX11::ShadowedTriangleConstants(kept.shadeInputs, kept.lights);
                mApi.UploadBuffer(mApi.mStaticMeshCb.Get(), &constants, sizeof(constants));
            }
            ID3D11Buffer* const buffers[2] = { part.corners[0].buffer.Get(), part.corners[1].buffer.Get() };
            context->IASetVertexBuffers(0, kept.strides[1] != 0 ? 2 : 1, buffers, kept.strides, kept.offsets);
            context->Draw(kept.corners, 0);
        }
        last = &kept;
        last_vertex = vertex;
    }
}

void IceMirrorD3D11::DrawImage() {
    ID3D11DeviceContext* context = mApi.mContext.Get();
    const float bias = mApi.DecalDepthBias();
    if (bias != mDecalBias) {
        mDecalBias = bias;
        for (ComPtr<ID3D11RasterizerState>& state : mRasterizers[1]) {
            state.Reset();
        }
    }

    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    context->OMSetRenderTargets(1, mTarget.GetAddressOf(), mDepth.Get());
    context->ClearRenderTargetView(mTarget.Get(), black);
    context->ClearDepthStencilView(mDepth.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    context->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetConstantBuffers(TURN_REGISTER, 1, mTurnConstants.GetAddressOf());
    if (mApi.mPointLightCb != nullptr) {
        // A surface is lit on the side that is seen, and here it is seen from below the floor.
        PointLightConstants lights = mApi.mPointLightValues;
        const IceMirrorDraw& view = mBefore.view;
        std::copy_n(view.eye, 3, lights.eye);
        lights.eye[1] = 2.0f * view.mirror.y - view.eye[1];
        mApi.UploadBuffer(mPointLights.Get(), &lights, sizeof(lights));
        context->PSSetConstantBuffers(6, 1, mPointLights.GetAddressOf());
    }
    std::fill(std::begin(mTextures), std::end(mTextures), nullptr);
    std::fill(std::begin(mTextureSamplers), std::end(mTextureSamplers), nullptr);

    DrawPart(mBefore);
    const Part& after = mAfter[1 - mCurrentAfter];
    if (after.picture + 1 == mApi.mPicture) {
        DrawPart(after);
    }
    if (mApi.mPointLightCb != nullptr) {
        context->PSSetConstantBuffers(6, 1, mApi.mPointLightCb.GetAddressOf());
    }
    context->ResolveSubresource(mImage.Get(), 0, mDrawn.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    context->GenerateMips(mImageView.Get());
}

// Draws the image of what was kept so far, once in a picture. False: there is none in this one. The state of the device
// context is changed.
bool IceMirrorD3D11::MakeImage() {
    if (mBefore.picture != mApi.mPicture) {
        return false;
    }
    if (mMade) {
        return true;
    }
    const FramebufferDX11& fb = mApi.mFrameBuffers[mApi.mCurrentFramebuffer];
    const LayShaders& shaders = GetLayShaders(fb.msaa_level);
    if (shaders.state != 1) {
        return false;
    }
    mMade = true;
    const TextureData& picture = mApi.mTextures[fb.texture_id];
    MakeTargets((picture.width + 1) / 2, (picture.height + 1) / 2);
    DrawImage();

    ID3D11DeviceContext* context = mApi.mContext.Get();
    UploadLayConstants();
    const D3D11_VIEWPORT whole = { 0.0f, 0.0f, (float)mWidth, (float)mHeight, 0.0f, 1.0f };
    const D3D11_RECT whole_rect = { 0, 0, (LONG)mWidth, (LONG)mHeight };
    ID3D11ShaderResourceView* const none = nullptr;
    context->RSSetState(Rasterizer(false, StaticMeshCull::None));
    context->OMSetDepthStencilState(DepthState(0), 0);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(shaders.vertex.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, mLayConstants.GetAddressOf());
    context->OMSetRenderTargets(1, mNearTarget.GetAddressOf(), nullptr);
    context->RSSetViewports(1, &whole);
    context->RSSetScissorRects(1, &whole_rect);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context->PSSetShader(shaders.nearness.Get(), nullptr, 0);
    context->PSSetShaderResources(4, 1, mDepthView.GetAddressOf());
    context->Draw(3, 0);
    context->PSSetShaderResources(4, 1, &none);
    context->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(), nullptr);
    context->GenerateMips(mNearView.Get());
    return true;
}

void IceMirrorD3D11::UploadLayConstants() {
    const IceMirrorDraw& view = mBefore.view;
    const IceMirror& mirror = view.mirror;
    const D3D11_VIEWPORT& viewport = mApi.mViewport;
    LayConstants constants;
    memcpy(constants.toWorld, view.toWorld, sizeof(constants.toWorld));
    memcpy(constants.toPicture, view.toPicture, sizeof(constants.toPicture));
    const float eye[4] = { view.eye[0], view.eye[1], view.eye[2], mirror.y };
    const float middle[4] = { mirror.x, mirror.z, mirror.radius, 0.0f };
    const float look[4] = { mirror.strength, mirror.blur * viewport.Height, mirror.unevenness, 0.0f };
    const float color[4] = { mirror.color[0], mirror.color[1], mirror.color[2], 0.0f };
    const float place[4] = { viewport.TopLeftX, viewport.TopLeftY, 1.0f / viewport.Width, 1.0f / viewport.Height };
    // The image may be a little larger than half the picture.
    const float size[4] = { 0.5f / (float)mWidth, 0.5f / (float)mHeight, 0.0f, 0.0f };
    memcpy(constants.eye, eye, sizeof(eye));
    memcpy(constants.middle, middle, sizeof(middle));
    memcpy(constants.look, look, sizeof(look));
    memcpy(constants.color, color, sizeof(color));
    memcpy(constants.view, place, sizeof(place));
    memcpy(constants.size, size, sizeof(size));
    mApi.UploadBuffer(mLayConstants.Get(), &constants, sizeof(constants));
}

void IceMirrorD3D11::Lay() {
    if (mLaid || !MakeImage()) {
        return;
    }
    mLaid = true;
    ID3D11DeviceContext* context = mApi.mContext.Get();
    const FramebufferDX11& fb = mApi.mFrameBuffers[mApi.mCurrentFramebuffer];
    const LayShaders& shaders = GetLayShaders(fb.msaa_level);

    ID3D11ShaderResourceView* const none[4] = {}; // for what becomes a target
    ID3D11SamplerState* const samplers[2] = { mSamplers[0].Get(), mSamplers[1].Get() };
    context->RSSetState(Rasterizer(false, StaticMeshCull::None));
    context->OMSetDepthStencilState(DepthState(0), 0);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(shaders.vertex.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, mLayConstants.GetAddressOf());
    context->PSSetSamplers(0, 2, samplers);
    context->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(), nullptr); // its depth is read
    context->RSSetViewports(1, &mApi.mViewport);
    context->RSSetScissorRects(1, &mApi.mScissor);
    context->OMSetBlendState(mBlend.Get(), nullptr, 0xFFFFFFFF);
    context->PSSetShader(shaders.lay.Get(), nullptr, 0);
    ID3D11ShaderResourceView* const maps[4] = { fb.depth_stencil_srv.Get(), mImageView.Get(), mNearView.Get(),
                                                mNoise.Get() };
    context->PSSetShaderResources(0, 4, maps);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 4, none);
}

} // namespace Fast
#endif
