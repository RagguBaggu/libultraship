#ifdef ENABLE_DX11

#include "fast/backends/gfx_direct3d_common.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <windows.h>

#include "spdlog/spdlog.h"

// See gfx_dxgi.cpp
void ThrowIfFailed(HRESULT res);

namespace Fast {

using Microsoft::WRL::ComPtr;

namespace {
// How it looks. The rest is in shaders/directx/grass.shader.hlsl.
constexpr float SPACE = 3.0f;   // between two blades close to the camera, in units of the world
constexpr float HEIGHT = 12.0f; // of a usual blade
constexpr float HIGHEST = 2.1f; // times the usual one
constexpr float WIDTH = 1.7f;
constexpr float REACHES[GRASS_LEVELS] = { 0.19f, 0.48f, 1.0f }; // of the three levels, as part of the whole
constexpr float GROW_SECONDS = 0.5f; // until it is there, when the shaders are only ready while one can already see

// The map of the ground
constexpr UINT MAP = 2048;          // texels across
constexpr float MAP_AHEAD = 384.0f; // The map is drawn again when the camera has come this far.
constexpr float MAP_STEP = 64.0f;   // The middle lies on such a grid.
constexpr float ABOVE = 26.0f; // What is so far above the floor or so far below it is not the ground: the crowns of
constexpr float BELOW = 42.0f; // trees, roofs, bridges.
constexpr float COVERS[2] = { 1.5f, 40.0f }; // Another floor so far above the grass keeps it away.
constexpr float LAYER_BIAS = 3.0f;           // What is painted on the ground may lie so far below it.

// The map around Link
constexpr UINT BEND_MAP = 1024;
constexpr double STEPS_PER_SECOND = 60.0;
constexpr int MOST_STEPS = 4;  // in one picture
constexpr double PAUSE = 0.6;  // Seconds. After a longer one all grass stands up straight.
constexpr float JUMP = 150.0f; // A body that is this far from where it was didn't walk there.
constexpr double BLAST = 0.8;  // seconds that its wind can be felt

constexpr UINT MOST_SQUARES = 4096; // of each level
constexpr float CLUMP_TILE = 896.0f;
constexpr UINT CLUMP_MAP = 512, CLUMPS = 64; // texels and clumps along the tile
constexpr UINT NOISE = 256;
constexpr UINT MAPS = 10;                           // that the shader of the blades reads
constexpr UINT CORNERS[GRASS_LEVELS] = { 7, 5, 3 }; // of a blade

// Added to the shaders of a material. PSMain gives the colour that the ground would have in white light.
constexpr const char* GROUND_SHADERS = R"(
cbuffer GrassGroundCB : register(b7) {
    float4 ground_window; // how far above and below the floor the ground can be, as depth; 1 = it covers what is below
}
Texture2D<float> ground_floor : register(t11);
struct GroundCorner {
    PSInput v;
    float4 surface : SURFACE; // the normal; w = 1 if it has one and no painted light
    float far_clip : SV_ClipDistance0;
};
GroundCorner VSGround(float3 aPos : POSITION, float2 aUv : TEXCOORD0, float4 aColor : COLOR0, float4 aNormal : NORMAL) {
    StaticVSOutput usual = VSStatic(aPos, aUv, aColor, aNormal);
    float3 normal = floor(aColor.rgb * 255.0 + 0.5);
    normal -= 256.0 * step(128.0, normal);
    GroundCorner result;
    result.v = usual.v;
    result.far_clip = usual.far_clip;
    result.surface.xyz = float3(dot(normal, static_mesh[43].xyz), dot(normal, static_mesh[44].xyz),
                                dot(normal, static_mesh[45].xyz)) / 127.0;
    result.surface.w = static_mesh[26].w > 0.5 ? 1.0 : 0.0;
    return result;
}
struct GroundPixel {
    float4 color : SV_Target0;
    float4 normal : SV_Target1;
};
GroundPixel PSGround(PSInput input, float4 surface : SURFACE) {
    float above = ground_floor.Load(int3(input.position.xy, 0)) - input.position.z;
    if (above > ground_window.x || above < -ground_window.y) {
        discard;
    }
    float4 at = input.position;
    GroundPixel result;
    result.color = PSMain(input, at).color;
    result.color.a = ground_window.z > 0.5 ? 1.0 : result.color.a;
    result.normal = float4(normalize(surface.xyz + float3(0.0, 0.0001, 0.0)) * 0.5 + 0.5, surface.w);
    return result;
}
)";
} // namespace

struct GrassD3D11::Ground {
    GroundMesh mesh;
    ShaderProgramD3D11* program;
    ComPtr<ID3D11ShaderResourceView> textures[SHADER_MAX_TEXTURES];
    ComPtr<ID3D11SamplerState> samplers[SHADER_MAX_TEXTURES];
    PerDrawCB textureSizes;
    uint64_t picture; // when it was seen first
    bool drawn;       // it is in the map, as far as it belongs there
};

// GrassFloorCB in shaders/directx/grass.shader.hlsl
struct GrassD3D11::FloorConstants {
    float place[4], gap[4];
};

// GrassStirCB
struct GrassD3D11::StirConstants {
    float here[4];
    float step[4];
    float bodies[GRASS_BODIES][2][4];
    float cuts[GRASS_CUTS][2][4];
};

// GrassCB
struct GrassD3D11::BladeConstants {
    float toPicture[4][4];
    float fogZ[4];
    float eye[4];
    float mapPlace[4];
    float mapHigh[4];
    float look[4];
    float reach[4];
    float wind[4];
    float link[4];
    float fog[4];
    float fogColor[4];
    float ambient[4];
    float lightDir[MAX_STATIC_MESH_LIGHTS][4];
    float lightColor[MAX_STATIC_MESH_LIGHTS][4];
    float sun[4];
    float lamps[4];
    float sunWay[4];
};

std::string GrassD3D11::GroundShaders(std::string source) {
    return std::move(source) + GROUND_SHADERS;
}

GrassD3D11::GrassD3D11(GfxRenderingAPIDX11& api) : mApi(api) {
    MakeStates();
    CompileShaders();
}

GrassD3D11::~GrassD3D11() = default;

GrassD3D11::Target GrassD3D11::MakeTarget(DXGI_FORMAT format, UINT size, bool mips) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = size;
    desc.MipLevels = mips ? 6 : 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    Target target;
    ID3D11Device* device = mApi.mDevice.Get();
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, target.texture.GetAddressOf()));
    ThrowIfFailed(device->CreateRenderTargetView(target.texture.Get(), nullptr, target.target.GetAddressOf()));
    ThrowIfFailed(device->CreateShaderResourceView(target.texture.Get(), nullptr, target.view.GetAddressOf()));
    return target;
}

GrassD3D11::DepthTarget GrassD3D11::MakeDepthTarget(UINT size) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = size;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16_TYPELESS;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    DepthTarget target;
    ID3D11Device* device = mApi.mDevice.Get();
    ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
    D3D11_DEPTH_STENCIL_VIEW_DESC depth = {};
    depth.Format = DXGI_FORMAT_D16_UNORM;
    depth.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    ThrowIfFailed(device->CreateDepthStencilView(texture.Get(), &depth, target.target.GetAddressOf()));
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
    view.Format = DXGI_FORMAT_R16_UNORM;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), &view, target.view.GetAddressOf()));
    return target;
}

ComPtr<ID3D11Buffer> GrassD3D11::MakeBuffer(UINT size, UINT kind) {
    D3D11_BUFFER_DESC desc = {};
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.ByteWidth = size;
    desc.BindFlags = kind;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> buffer;
    ThrowIfFailed(mApi.mDevice->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()));
    return buffer;
}

ComPtr<ID3D11ShaderResourceView> GrassD3D11::MakePicture(DXGI_FORMAT format, UINT size, const void* pixels,
                                                         UINT pixelSize) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = size;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data = { pixels, size * pixelSize, 0 };
    ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(mApi.mDevice->CreateTexture2D(&desc, &data, texture.GetAddressOf()));
    ComPtr<ID3D11ShaderResourceView> view;
    ThrowIfFailed(mApi.mDevice->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf()));
    return view;
}

void GrassD3D11::MakeStates() {
    ID3D11Device* device = mApi.mDevice.Get();
    mFloorConstants = MakeBuffer(sizeof(FloorConstants), D3D11_BIND_CONSTANT_BUFFER);
    mStirConstants = MakeBuffer(sizeof(StirConstants), D3D11_BIND_CONSTANT_BUFFER);
    mBladeConstants = MakeBuffer(sizeof(BladeConstants), D3D11_BIND_CONSTANT_BUFFER);
    mGroundConstants = MakeBuffer(4 * sizeof(float), D3D11_BIND_CONSTANT_BUFFER);
    mSquareBuffer = MakeBuffer(GRASS_LEVELS * MOST_SQUARES * sizeof(GrassSquare), D3D11_BIND_VERTEX_BUFFER);

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    ThrowIfFailed(device->CreateSamplerState(&sampler, mEnds.GetAddressOf()));
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ThrowIfFailed(device->CreateSamplerState(&sampler, mRepeats.GetAddressOf()));

    D3D11_RASTERIZER_DESC rasterizer = {};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = true;
    ThrowIfFailed(device->CreateRasterizerState(&rasterizer, mRasterizer.GetAddressOf()));

    D3D11_DEPTH_STENCIL_DESC depth = {};
    ThrowIfFailed(device->CreateDepthStencilState(&depth, mNoDepth.GetAddressOf()));
    depth.DepthEnable = true;
    depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ThrowIfFailed(device->CreateDepthStencilState(&depth, mTestDepth.GetAddressOf()));
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ThrowIfFailed(device->CreateDepthStencilState(&depth, mWriteDepth.GetAddressOf()));

    D3D11_BLEND_DESC blend = {};
    blend.IndependentBlendEnable = true;
    D3D11_RENDER_TARGET_BLEND_DESC& target = blend.RenderTarget[0];
    target.BlendEnable = true;
    target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.SrcBlendAlpha = D3D11_BLEND_ZERO; // It doesn't change what belongs to the ground.
    target.DestBlendAlpha = D3D11_BLEND_ONE;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ThrowIfFailed(device->CreateBlendState(&blend, mLayerBlend.GetAddressOf())); // It writes no normals.
}

// Everything that needs a lot of memory, when there is grass for the first time
void GrassD3D11::MakeMaps() {
    if (mNoise != nullptr) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        mBend[i] = MakeTarget(DXGI_FORMAT_R16G16B16A16_FLOAT, BEND_MAP, false);
        mMark[i] = MakeTarget(DXGI_FORMAT_R16G16B16A16_FLOAT, BEND_MAP, false);
    }
    MakeNoise();
    MakeClumps();
    MakeBlades();
}

void GrassD3D11::MakeLayer(int layer) {
    Layer& made = mLayers[layer];
    if (made.colors.view == nullptr) {
        made.colors = MakeTarget(DXGI_FORMAT_R8G8B8A8_UNORM, MAP, true);
        made.normals = MakeTarget(DXGI_FORMAT_R8G8B8A8_UNORM, MAP, false);
        made.depth = MakeDepthTarget(MAP);
        made.floor = MakeDepthTarget(MAP);
    }
}

// Soft noise that repeats, in several layers, each with twice as many cells. The last two channels are the wind, which
// runs fast: small cells would make the blades tremble.
void GrassD3D11::MakeNoise() {
    std::vector<uint8_t> pixels(NOISE * NOISE * 4);
    uint32_t seed = 7;
    const auto random = [&seed]() {
        seed = (seed ^ seed >> 15) * 0x2c1b3c6du + 0x9e3779b9u;
        return (float)(seed / 4294967296.0);
    };
    for (UINT channel = 0; channel < 4; channel++) {
        std::vector<float> sum(NOISE * NOISE);
        float strength = 1.0f;
        for (UINT cells = 5; cells <= (channel < 2 ? 40u : 10u); cells *= 2) {
            std::vector<float> values(cells * cells);
            std::generate(values.begin(), values.end(), random);
            for (UINT i = 0; i < NOISE * NOISE; i++) {
                const float at[2] = { (float)(i % NOISE * cells) / NOISE, (float)(i / NOISE * cells) / NOISE };
                const UINT x = (UINT)at[0], y = (UINT)at[1];
                const auto smooth = [](float t) { return t * t * (3.0f - 2.0f * t); };
                const float u = smooth(at[0] - (float)x), v = smooth(at[1] - (float)y);
                const auto value = [&](UINT a, UINT b) { return values[(x + a) % cells + cells * ((y + b) % cells)]; };
                sum[i] += strength * ((value(0, 0) * (1.0f - u) + value(1, 0) * u) * (1.0f - v) +
                                      (value(0, 1) * (1.0f - u) + value(1, 1) * u) * v);
            }
            strength *= 0.5f;
        }
        const auto [lowest, highest] = std::minmax_element(sum.begin(), sum.end());
        const float from = *lowest, range = *highest - *lowest;
        for (UINT i = 0; i < NOISE * NOISE; i++) {
            pixels[i * 4 + channel] = (uint8_t)((sum[i] - from) / range * 255.0f);
        }
    }
    mNoise = MakePicture(DXGI_FORMAT_R8G8B8A8_UNORM, NOISE, pixels.data(), 4);
}

// For every place in a tile: the middle of the closest clump, and two random numbers that belong to it
void GrassD3D11::MakeClumps() {
    struct Clump {
        float x, z, size, tone;
    };
    std::vector<Clump> clumps(CLUMPS * CLUMPS);
    uint32_t seed = 3;
    const auto random = [&seed]() {
        seed = (seed ^ seed >> 15) * 0x2c1b3c6du + 0x9e3779b9u;
        return (float)(seed / 4294967296.0);
    };
    constexpr float CELL = CLUMP_TILE / CLUMPS;
    for (UINT i = 0; i < CLUMPS * CLUMPS; i++) {
        const float x = ((float)(i % CLUMPS) + random()) * CELL, z = ((float)(i / CLUMPS) + random()) * CELL;
        const float size = random(), tone = random();
        clumps[i] = { x, z, size, tone };
    }
    std::vector<Clump> pixels(CLUMP_MAP * CLUMP_MAP);
    for (UINT i = 0; i < CLUMP_MAP * CLUMP_MAP; i++) {
        const float x = ((float)(i % CLUMP_MAP) + 0.5f) / CLUMP_MAP * CLUMP_TILE;
        const float z = ((float)(i / CLUMP_MAP) + 0.5f) / CLUMP_MAP * CLUMP_TILE;
        const int cell_x = (int)(x / CELL), cell_z = (int)(z / CELL);
        float shortest = 1e9f;
        for (int j = 0; j < 9; j++) {
            const int at_x = (cell_x + j % 3 - 1 + (int)CLUMPS) % (int)CLUMPS;
            const int at_z = (cell_z + j / 3 - 1 + (int)CLUMPS) % (int)CLUMPS;
            const Clump& clump = clumps[at_z * CLUMPS + at_x];
            float dx = clump.x - x, dz = clump.z - z;
            dx -= std::round(dx / CLUMP_TILE) * CLUMP_TILE;
            dz -= std::round(dz / CLUMP_TILE) * CLUMP_TILE;
            const float away = dx * dx + dz * dz;
            if (away < shortest) {
                shortest = away;
                pixels[i] = clump;
            }
        }
    }
    mClumps = MakePicture(DXGI_FORMAT_R32G32B32A32_FLOAT, CLUMP_MAP, pixels.data(), sizeof(Clump));
}

// The triangles of all blades in a square, for each level. Where their corners are is up to the shader.
void GrassD3D11::MakeBlades() {
    std::vector<uint16_t> indices;
    for (int level = 0; level < GRASS_LEVELS; level++) {
        mBladeFirst[level] = (UINT)indices.size();
        for (UINT blade = 0; blade < GRASS_SIDE * GRASS_SIDE; blade++) {
            for (UINT k = 0; k + 2 < CORNERS[level]; k++) {
                for (UINT i = 0; i < 3; i++) {
                    indices.push_back((uint16_t)(blade * CORNERS[level] + k + i));
                }
            }
        }
        mBladeCount[level] = (UINT)indices.size() - mBladeFirst[level];
    }
    D3D11_BUFFER_DESC desc = {};
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.ByteWidth = (UINT)(indices.size() * sizeof(uint16_t));
    desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA data = { indices.data(), 0, 0 };
    ThrowIfFailed(mApi.mDevice->CreateBuffer(&desc, &data, mBladeIndices.GetAddressOf()));
}

void GrassD3D11::CompileShaders() {
    const std::optional<std::string> file = dx_include_fs("shaders/directx/grass.shader.hlsl");
    if (!file.has_value()) {
        SPDLOG_ERROR("No grass: its shader is missing. Does soh.o2r belong to this version of the game?");
        mShaderState = -1;
        return;
    }
    std::string source;
    const auto define = [&source](const char* name, const std::string& value) {
        source += std::string("#define ") + name + " " + value + "\n";
    };
    define("MAP", std::to_string(MAP) + ".0");
    define("REACH", std::to_string(GRASS_REACH) + ".0");
    define("BEND_MAP", std::to_string(BEND_MAP) + ".0");
    define("BODIES", std::to_string(GRASS_BODIES));
    define("CUTS", std::to_string(GRASS_CUTS));
    define("SIDE", std::to_string(GRASS_SIDE));
    define("BELOW", std::to_string((int)GRASS_BELOW) + ".0");
    define("CLUMP_TILE", std::to_string((int)CLUMP_TILE) + ".0");
    define("CLUMP_MAP", std::to_string(CLUMP_MAP) + ".0");
    source += *file;
    mApi.mShaderWorkers.Add(
        [this, source]() {
            try {
                ID3D11Device* device = mApi.mDevice.Get();
                const auto vertex = [&](const char* entry, ComPtr<ID3D11VertexShader>& shader) {
                    const ComPtr<ID3DBlob> code = mApi.CompileShader(source, entry, "vs_5_0");
                    ThrowIfFailed(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                             shader.GetAddressOf()));
                    return code;
                };
                const auto pixel = [&](const char* entry, ComPtr<ID3D11PixelShader>& shader) {
                    const ComPtr<ID3DBlob> code = mApi.CompileShader(source, entry, "ps_5_0");
                    ThrowIfFailed(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                            shader.GetAddressOf()));
                };
                const auto input = [device](const ComPtr<ID3DBlob>& code, const D3D11_INPUT_ELEMENT_DESC& element,
                                            ComPtr<ID3D11InputLayout>& layout) {
                    ThrowIfFailed(device->CreateInputLayout(&element, 1, code->GetBufferPointer(),
                                                            code->GetBufferSize(), layout.GetAddressOf()));
                };
                input(vertex("VSFloor", mFloorShader), { "CORNER", 0, DXGI_FORMAT_R32G32B32_FLOAT }, mFloorInput);
                input(vertex("VSBlade", mBladeCorners),
                      { "SQUARE", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                      mSquareInput);
                vertex("VSWhole", mWhole);
                pixel("PSBelow", mBelow);
                pixel("PSJoin", mJoin);
                pixel("PSCover", mCover);
                pixel("PSStir", mStir);
                pixel("PSBlade", mBlade);
                mShaderState = 1;
            } catch (const std::exception& e) {
                SPDLOG_ERROR("No grass: {}", e.what());
                mShaderState = -1;
            }
        },
        true);
}

// ---- The map of the ground -----------------------------------------------------------------------------------------

void GrassD3D11::KeepGround(const GroundMesh& mesh) {
    ShaderProgramD3D11* program = mApi.mShaderProgram;
    if (mShaderState < 0 || (program->shader_id1 & SHADER_OPT(PRIM_DEPTH)) != 0) {
        return;
    }
    CheckPlace();
    Ground now = { mesh, program };
    for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
        if (program->usedTextures[i] && mApi.mCurrentTextureIds[i] < mApi.mTextures.size()) {
            const TextureData& texture = mApi.mTextures[mApi.mCurrentTextureIds[i]];
            now.textures[i] = texture.resource_view;
            now.samplers[i] = texture.sampler_state;
            now.textureSizes.mTextures[i] = { texture.width, texture.height, texture.linear_filtering };
        }
    }
    const auto known = mGroundOf.find(mesh.mesh);
    if (known == mGroundOf.end()) {
        now.picture = mApi.mPicture;
        mGroundOf[mesh.mesh] = mGround.size();
        mGround.push_back(std::move(now));
        return;
    }
    // The same mesh with other textures or colours, such as those of another texture pack
    Ground& last = mGround[known->second];
    const auto differs = [](const float* a, const float* b, size_t count) {
        for (size_t i = 0; i < count; i++) {
            if (std::fabs(a[i] - b[i]) > 0.03f) {
                return true;
            }
        }
        return false;
    };
    const StaticMeshConstants &a = last.mesh.constants, &b = mesh.constants;
    const bool painted = b.ambient[3] < 0.5f;
    if (last.program != program || !std::equal(now.textures, now.textures + SHADER_MAX_TEXTURES, last.textures) ||
        differs(a.input[0], b.input[0], sizeof(a.input) / sizeof(float)) ||
        (painted && differs(a.ambient, b.ambient, 4))) {
        now.picture = last.picture;
        last = std::move(now);
    }
}

void GrassD3D11::DropGround(uint32_t mesh) {
    const auto known = mGroundOf.find(mesh);
    if (known == mGroundOf.end()) {
        return;
    }
    mGroundChanged |= mGround[known->second].drawn;
    mGround.erase(mGround.begin() + (ptrdiff_t)known->second);
    mGroundOf.clear();
    for (size_t i = 0; i < mGround.size(); i++) {
        mGroundOf[mGround[i].mesh.mesh] = i;
    }
}

void GrassD3D11::Forget() {
    mGround.clear();
    mGroundOf.clear();
    mHasMap = false;
}

// At another place, the rooms of the last one are no longer the ground.
void GrassD3D11::CheckPlace() {
    if (mGroundVersion != gGrass.floorVersion) {
        mGroundVersion = gGrass.floorVersion;
        Forget();
    }
}

// Whether the map has to be drawn again, and everything for that is ready. Moves it to where the camera is then.
bool GrassD3D11::NeedsMap(const GrassDraw& draw) {
    const float width = 2.0f * (GRASS_USUAL * gGrass.look.distance + MAP_AHEAD + MAP_STEP);
    const bool elsewhere =
        !mHasMap || mMapVersion != gGrass.floorVersion || width != mMapWidth ||
        std::max(std::fabs(draw.eye[0] - mMapMiddle[0]), std::fabs(draw.eye[2] - mMapMiddle[1])) > MAP_AHEAD;
    bool waits = false, changed = mGroundChanged;
    for (const Ground& ground : mGround) {
        // What was seen first in this picture comes into the next map: what is painted on the ground is drawn after the
        // grass, and there would be grass on the paths for a moment.
        if (ground.picture == mApi.mPicture) {
            continue;
        }
        changed |= !ground.drawn;
        if (!ground.drawn || elsewhere) {
            mApi.GetExtraShaders(ground.program, ShaderProgramD3D11::GROUND, GfxRenderingAPIDX11::When::Soon);
            const auto state = ground.program->extra_shaders[ShaderProgramD3D11::GROUND]->state.load();
            waits |= state == ExtraShadersD3D11::Waiting || state == ExtraShadersD3D11::Compiling;
        }
    }
    if (waits || !(changed || elsewhere) || mGround.empty()) {
        return false;
    }
    if (elsewhere) {
        mMapWidth = width;
        mMapMiddle[0] = std::round(draw.eye[0] / MAP_STEP) * MAP_STEP;
        mMapMiddle[1] = std::round(draw.eye[2] / MAP_STEP) * MAP_STEP;
    }
    return true;
}

void GrassD3D11::DrawFloor(int layer, const FloorConstants& constants) {
    ID3D11DeviceContext* context = mApi.mContext.Get();
    if (mFloorVersion != gGrass.floorVersion) {
        mFloorVersion = gGrass.floorVersion;
        std::vector<float> corners;
        corners.reserve(gGrass.floor.size() * 9);
        for (int32_t kind = 0; kind < 3; kind++) {
            mFirstCorner[kind] = (UINT)(corners.size() / 3);
            for (const GrassFloor& floor : gGrass.floor) {
                if (floor.kind == kind) {
                    corners.insert(corners.end(), floor.corner[0], floor.corner[0] + 9);
                }
            }
            mCorners[kind] = (UINT)(corners.size() / 3) - mFirstCorner[kind];
        }
        D3D11_BUFFER_DESC desc = {};
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.ByteWidth = (UINT)(corners.size() * sizeof(float));
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        const D3D11_SUBRESOURCE_DATA data = { corners.data(), 0, 0 };
        ThrowIfFailed(mApi.mDevice->CreateBuffer(&desc, &data, mFloorCorners.ReleaseAndGetAddressOf()));
    }
    mApi.UploadBuffer(mFloorConstants.Get(), &constants, sizeof(constants));
    // For the second layer, what lies below the first one goes to the place of its depth for a moment.
    const DepthTarget& target = layer == 0 ? mLayers[0].floor : mLayers[layer].depth;
    ID3D11ShaderResourceView* const none[2] = {};
    context->PSSetShaderResources(0, 2, none);
    context->ClearDepthStencilView(target.target.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    context->OMSetRenderTargets(0, nullptr, target.target.Get());
    context->OMSetDepthStencilState(mWriteDepth.Get(), 0);
    context->VSSetConstantBuffers(0, 1, mFloorConstants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, mFloorConstants.GetAddressOf());
    context->PSSetShader(layer == 0 ? nullptr : mBelow.Get(), nullptr, 0);
    if (layer != 0) {
        context->PSSetShaderResources(0, 1, mLayers[0].floor.view.GetAddressOf());
    }
    const UINT stride = 3 * sizeof(float), offset = 0;
    context->IASetInputLayout(mFloorInput.Get());
    context->IASetVertexBuffers(0, 1, mFloorCorners.GetAddressOf(), &stride, &offset);
    context->VSSetShader(mFloorShader.Get(), nullptr, 0);
    context->Draw(mCorners[GRASS_FLOOR_GROWS], mFirstCorner[GRASS_FLOOR_GROWS]);
    if (layer == 0) {
        return;
    }
    // Around it the first layer goes on, or the grass would get thin along the edge.
    const DepthTarget& joined = mLayers[layer].floor;
    context->ClearDepthStencilView(joined.target.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    context->OMSetRenderTargets(0, nullptr, joined.target.Get());
    context->PSSetShaderResources(1, 1, target.view.GetAddressOf());
    context->IASetInputLayout(nullptr);
    context->VSSetShader(mWhole.Get(), nullptr, 0);
    context->PSSetShader(mJoin.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 2, none);
}

// A mesh of the room, seen from above and in white light
void GrassD3D11::DrawGround(const Ground& ground) {
    const ExtraShadersD3D11* shaders =
        mApi.GetExtraShaders(ground.program, ShaderProgramD3D11::GROUND, GfxRenderingAPIDX11::When::Soon);
    const auto mesh = mApi.mStaticMeshes.find(ground.mesh.mesh);
    if (shaders == nullptr || mesh == mApi.mStaticMeshes.end()) {
        return; // They can't be compiled.
    }
    StaticMeshConstants constants = ground.mesh.constants;
    const float scale = 2.0f / mMapWidth;
    for (int i = 0; i < 4; i++) {
        constants.clip[0][i] = constants.world[0][i] * scale;
        constants.clip[1][i] = -constants.world[2][i] * scale;
        constants.clip[2][i] = -constants.world[1][i] / mMapHeight;
        constants.clip[3][i] = i == 3 ? 1.0f : 0.0f;
    }
    constants.clip[0][3] -= mMapMiddle[0] * scale;
    constants.clip[1][3] += mMapMiddle[1] * scale;
    constants.clip[2][3] += mMapTop / mMapHeight;
    if (constants.ambient[3] > 0.5f) {
        std::fill_n(constants.ambient, 3, 255.0f);
        constants.ambient[3] = 1.0f;
    }
    constants.fogParams[0] = constants.fogParams[3] = 0.0f;
    constants.fogParams[1] = 255.0f;
    constants.fogColor[3] = constants.grayscale[3] = 0.0f;
    std::fill_n(constants.sunShadows, 4, 0.0f);

    ID3D11DeviceContext* context = mApi.mContext.Get();
    mApi.UploadBuffer(mApi.mStaticMeshCb.Get(), &constants, sizeof(constants));
    if (mApi.mCurrentFilterMode == FILTER_THREE_POINT) {
        mApi.UploadBuffer(mApi.mPerDrawCb.Get(), &ground.textureSizes, sizeof(PerDrawCB));
    }
    for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
        if (ground.program->usedTextures[i]) {
            context->PSSetShaderResources(i, 1, ground.textures[i].GetAddressOf());
            context->PSSetSamplers(i, 1, ground.samplers[i].GetAddressOf());
        }
    }
    const UINT stride = sizeof(StaticMeshVertex), offset = 0;
    context->IASetInputLayout(mApi.GetStaticInputLayout(ground.program, *shaders));
    context->IASetVertexBuffers(0, 1, mesh->second.vertex_buffer.GetAddressOf(), &stride, &offset);
    context->IASetIndexBuffer(mesh->second.index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
    context->VSSetShader(shaders->vertex.Get(), nullptr, 0);
    context->PSSetShader(shaders->pixel.Get(), nullptr, 0);
    context->DrawIndexed(mesh->second.num_indices, 0, 0);
}

void GrassD3D11::DrawMap() {
    ID3D11DeviceContext* context = mApi.mContext.Get();
    mMapTop = gGrass.highest + 100.0f;
    mMapHeight = mMapTop - (gGrass.lowest - 100.0f);
    FloorConstants constants = { { 1.0f / mMapWidth, mMapMiddle[0], mMapMiddle[1], mMapTop },
                                 { 1.0f / mMapHeight, COVERS[0] / mMapHeight, COVERS[1] / mMapHeight,
                                   GRASS_BELOW / mMapHeight } };
    const D3D11_VIEWPORT whole = { 0.0f, 0.0f, (float)MAP, (float)MAP, 0.0f, 1.0f };
    ID3D11ShaderResourceView* const none[MAPS] = {};
    context->VSSetShaderResources(0, MAPS, none);
    context->RSSetViewports(1, &whole);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (mLayerRasterizer == nullptr || mMapVersion != gGrass.floorVersion) {
        D3D11_RASTERIZER_DESC desc;
        mRasterizer->GetDesc(&desc);
        desc.DepthBias = -(INT)std::ceil(LAYER_BIAS / mMapHeight * 65535.0f);
        ThrowIfFailed(mApi.mDevice->CreateRasterizerState(&desc, mLayerRasterizer.ReleaseAndGetAddressOf()));
    }
    const float half = mMapWidth / 2.0f;
    float lowest, highest;
    mHasBelow = gGrass.cells[1].Find(mMapMiddle[0] - half, mMapMiddle[1] - half, mMapMiddle[0] + half,
                                     mMapMiddle[1] + half, lowest, highest);
    for (int layer = 0; layer < (mHasBelow ? 2 : 1); layer++) {
        DrawLayer(layer, constants);
    }
    for (Ground& ground : mGround) {
        ground.drawn |= ground.picture != mApi.mPicture;
    }
    mGroundChanged = false;
    if (mMapVersion != gGrass.floorVersion) {
        // Grass that was there from the start doesn't grow before one's eyes.
        const double late = gGrass.look.seconds;
        mGrown = late < 0.3 ? 1.0f : 0.0f;
        mGrownSeconds = late;
        mMapVersion = gGrass.floorVersion;
    }
    mHasMap = true;
    mMapPicture = mApi.mPicture;
}

void GrassD3D11::DrawLayer(int index, FloorConstants& constants) {
    MakeLayer(index);
    const Layer& map = mLayers[index];
    ID3D11DeviceContext* context = mApi.mContext.Get();
    context->RSSetState(mRasterizer.Get());
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    DrawFloor(index, constants);

    const float nothing[4] = {};
    context->ClearRenderTargetView(map.colors.target.Get(), nothing);
    context->ClearRenderTargetView(map.normals.target.Get(), nothing);
    context->ClearDepthStencilView(map.depth.target.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11RenderTargetView* const targets[2] = { map.colors.target.Get(), map.normals.target.Get() };
    context->OMSetRenderTargets(2, targets, map.depth.target.Get());
    context->PSSetShaderResources(11, 1, map.floor.view.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, mApi.mPerFrameCb.GetAddressOf());
    context->PSSetConstantBuffers(7, 1, mGroundConstants.GetAddressOf());
    for (const bool layer : { false, true }) {
        const float window[4] = { ABOVE / mMapHeight, BELOW / mMapHeight, layer ? 0.0f : 1.0f };
        mApi.UploadBuffer(mGroundConstants.Get(), window, sizeof(window));
        if (layer) {
            context->OMSetBlendState(mLayerBlend.Get(), nullptr, 0xFFFFFFFF);
            context->OMSetDepthStencilState(mTestDepth.Get(), 0);
            context->RSSetState(mLayerRasterizer.Get());
        }
        for (const Ground& ground : mGround) {
            const GroundMesh& mesh = ground.mesh;
            if (mesh.layer != layer || ground.picture == mApi.mPicture) {
                continue;
            }
            const float half = mMapWidth / 2.0f;
            if (mesh.lo[0] < mMapMiddle[0] + half && mesh.hi[0] > mMapMiddle[0] - half &&
                mesh.lo[2] < mMapMiddle[1] + half && mesh.hi[2] > mMapMiddle[1] - half) {
                DrawGround(ground);
            }
        }
    }

    // Other floors above the grass, and the water
    const float gap = constants.gap[2];
    for (const int32_t kind : { GRASS_FLOOR_OTHER, GRASS_FLOOR_WATER }) {
        if (mCorners[kind] == 0) {
            continue;
        }
        constants.gap[2] = kind == GRASS_FLOOR_WATER ? 2.0f : gap;
        mApi.UploadBuffer(mFloorConstants.Get(), &constants, sizeof(constants));
        const UINT stride = 3 * sizeof(float), offset = 0;
        context->OMSetRenderTargets(1, map.colors.target.GetAddressOf(), nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        context->OMSetDepthStencilState(mNoDepth.Get(), 0);
        context->RSSetState(mRasterizer.Get());
        context->VSSetConstantBuffers(0, 1, mFloorConstants.GetAddressOf());
        context->PSSetConstantBuffers(0, 1, mFloorConstants.GetAddressOf());
        context->PSSetShaderResources(0, 1, map.floor.view.GetAddressOf());
        context->IASetInputLayout(mFloorInput.Get());
        context->IASetVertexBuffers(0, 1, mFloorCorners.GetAddressOf(), &stride, &offset);
        context->VSSetShader(mFloorShader.Get(), nullptr, 0);
        context->PSSetShader(mCover.Get(), nullptr, 0);
        context->Draw(mCorners[kind], mFirstCorner[kind]);
    }
    constants.gap[2] = gap;
    ID3D11ShaderResourceView* const none[1] = {};
    context->PSSetShaderResources(0, 1, none);
    context->PSSetShaderResources(11, 1, none);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->GenerateMips(map.colors.view.Get());
}

// ---- What happens to the grass around Link -------------------------------------------------------------------------

void GrassD3D11::Stir() {
    if (mPicture == mApi.mPicture) {
        return;
    }
    mPicture = mApi.mPicture;
    ID3D11DeviceContext* context = mApi.mContext.Get();
    const GrassLook& look = gGrass.look;
    const int64_t now = (int64_t)std::floor(look.seconds * STEPS_PER_SECOND);
    const double passed = (double)(now - mSteps) / STEPS_PER_SECOND;
    if (!mStirred || passed < 0.0 || passed > PAUSE) {
        const float nothing[4] = {};
        for (int i = 0; i < 2; i++) {
            context->ClearRenderTargetView(mBend[i].target.Get(), nothing);
            context->ClearRenderTargetView(mMark[i].target.Get(), nothing);
        }
        mStirred = true;
        mSteps = now;
        mWas[0] = look.x;
        mWas[1] = look.z;
        mPlaces.clear();
        mBlasts.clear();
    }
    const int steps = (int)std::min<int64_t>(now - mSteps, MOST_STEPS);
    mSteps = now - steps;
    if (steps > 0) {
        const D3D11_VIEWPORT whole = { 0.0f, 0.0f, (float)BEND_MAP, (float)BEND_MAP, 0.0f, 1.0f };
        ID3D11ShaderResourceView* const none[MAPS] = {};
        context->VSSetShaderResources(0, MAPS, none);
        context->RSSetViewports(1, &whole);
        context->RSSetState(mRasterizer.Get());
        context->OMSetDepthStencilState(mNoDepth.Get(), 0);
        context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetInputLayout(nullptr);
        context->VSSetShader(mWhole.Get(), nullptr, 0);
        context->PSSetShader(mStir.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, mStirConstants.GetAddressOf());
    }
    for (int step = 0; step < steps; step++) {
        mSteps++;
        const double seconds = (double)mSteps / STEPS_PER_SECOND;
        const float before = (float)step / (float)steps, after = (float)(step + 1) / (float)steps;
        StirConstants values = {};
        values.here[0] = look.x;
        values.here[1] = look.z;
        std::copy_n(mWas, 2, values.here + 2);
        mWas[0] = look.x;
        mWas[1] = look.z;
        int bodies = 0, cuts = 0;
        for (const GrassBody& body : gGrass.bodies) {
            const auto last = mPlaces.find(body.id);
            Place from = { body.x, body.z };
            if (last != mPlaces.end() && std::hypot(body.x - last->second.x, body.z - last->second.z) < JUMP) {
                from = last->second;
            }
            const float way[2] = { body.x - from.x, body.z - from.z };
            float(&to)[2][4] = values.bodies[bodies++];
            to[0][0] = from.x + way[0] * after;
            to[0][1] = from.z + way[1] * after;
            to[0][2] = from.x + way[0] * before;
            to[0][3] = from.z + way[1] * before;
            to[1][0] = body.radius;
            to[1][1] = body.touch;
        }
        const auto cut = [&values, &cuts, seconds](const GrassCut& c) {
            if (cuts < GRASS_CUTS) {
                float(&to)[2][4] = values.cuts[cuts++];
                std::copy_n(c.from, 2, to[0]);
                std::copy_n(c.to, 2, to[0] + 2);
                to[1][0] = c.radius;
                to[1][1] = (float)(seconds - c.seconds);
                to[1][2] = c.blast;
            }
        };
        std::erase_if(gGrass.cuts, [&](const GrassCut& c) {
            if (c.seconds > seconds) {
                return false;
            }
            if (c.blast > 0.0f) {
                mBlasts.push_back(c);
            } else {
                cut(c);
            }
            return true;
        });
        std::erase_if(mBlasts, [seconds](const GrassCut& c) { return seconds - c.seconds > BLAST; });
        std::for_each(mBlasts.begin(), mBlasts.end(), cut);
        values.step[0] = (float)(1.0 / STEPS_PER_SECOND);
        values.step[1] = (float)bodies;
        values.step[2] = (float)cuts;
        mApi.UploadBuffer(mStirConstants.Get(), &values, sizeof(values));

        ID3D11ShaderResourceView* const none[2] = {};
        ID3D11ShaderResourceView* const from[2] = { mBend[mNow].view.Get(), mMark[mNow].view.Get() };
        mNow = 1 - mNow;
        ID3D11RenderTargetView* const to[2] = { mBend[mNow].target.Get(), mMark[mNow].target.Get() };
        context->PSSetShaderResources(0, 2, none);
        context->OMSetRenderTargets(2, to, nullptr);
        context->PSSetShaderResources(0, 2, from);
        context->Draw(3, 0);
        context->PSSetShaderResources(0, 2, none);
    }
    if (steps > 0 || mPlaces.empty()) {
        mPlaces.clear();
        for (const GrassBody& body : gGrass.bodies) {
            mPlaces[body.id] = { body.x, body.z };
        }
    }
}

// ---- The blades ----------------------------------------------------------------------------------------------------

void GrassD3D11::DrawBlades(const GrassDraw& draw) {
    const GrassLook& look = gGrass.look;
    const StaticMeshConstants& ground = draw.ground;
    GrassView view = {};
    memcpy(view.toPicture, ground.clip, sizeof(view.toPicture));
    std::copy_n(draw.eye, 3, view.eye);
    view.space = SPACE / std::sqrt(std::clamp(look.density, 0.1f, 4.0f));
    view.height = HEIGHT * look.height * HIGHEST;
    for (int i = 0; i < GRASS_LEVELS; i++) {
        view.reach[i] = GRASS_USUAL * look.distance * REACHES[i];
    }
    mGrown = std::min(mGrown + (float)std::clamp(look.seconds - mGrownSeconds, 0.0, 0.1) / GROW_SECONDS, 1.0f);
    mGrownSeconds = look.seconds;

    BladeConstants values = {};
    memcpy(values.toPicture, ground.clip, sizeof(values.toPicture));
    std::copy_n(ground.fogZ, 4, values.fogZ);
    std::copy_n(draw.eye, 3, values.eye);
    const float zoom = std::hypot(ground.clip[1][0], ground.clip[1][1], ground.clip[1][2]);
    values.eye[3] = 2.0f / (std::max(mApi.mViewport.Height, 1.0f) * std::max(zoom, 0.01f));
    values.mapPlace[0] = 1.0f / mMapWidth;
    std::copy_n(mMapMiddle, 2, values.mapPlace + 1);
    values.mapPlace[3] = mMapTop;
    values.mapHigh[0] = mMapHeight;
    values.mapHigh[1] = mGrown * mGrown * (3.0f - 2.0f * mGrown);
    values.look[0] = view.space;
    values.look[1] = HEIGHT * look.height;
    values.look[2] = WIDTH * std::sqrt(look.height);
    std::copy_n(view.reach, GRASS_LEVELS, values.reach);
    values.reach[3] = 1.0f / view.reach[GRASS_LEVELS - 1];
    const float strength = std::hypot(look.wind[0], look.wind[1]);
    values.wind[0] = strength > 0.0f ? look.wind[0] / strength : 1.0f;
    values.wind[1] = strength > 0.0f ? look.wind[1] / strength : 0.0f;
    values.wind[2] = strength * 0.5f;
    values.wind[3] = (float)std::fmod(look.seconds, 3600.0);
    values.link[0] = look.x;
    values.link[1] = look.z;
    std::copy_n(ground.fogParams, 4, values.fog);
    std::copy_n(ground.fogColor, 4, values.fogColor);
    std::copy_n(ground.ambient, 4, values.ambient);
    memcpy(values.lightDir, ground.lightDir, sizeof(values.lightDir));
    memcpy(values.lightColor, ground.lightColor, sizeof(values.lightColor));
    std::copy_n(ground.sunShadows, 4, values.sun);
    std::copy_n(ground.movingShadows, 4, values.lamps);
    if (ground.sunShadows[1] > 0.0f) {
        const float(&way)[4] = ground.lightDir[(int)ground.sunShadows[0]];
        const float length = std::max(std::hypot(way[0], way[1], way[2]), 1e-6f);
        for (int i = 0; i < 3; i++) {
            values.sunWay[i] = way[i] / length;
        }
        values.sunWay[3] = 1.0f;
    }

    ID3D11DeviceContext* context = mApi.mContext.Get();
    const FramebufferDX11& fb = mApi.mFrameBuffers[mApi.mCurrentFramebuffer];
    context->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(), fb.depth_stencil_view.Get());
    context->RSSetViewports(1, &mApi.mViewport);
    context->RSSetState(mRasterizer.Get());
    context->OMSetDepthStencilState(mWriteDepth.Get(), 0);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(mSquareInput.Get());
    const UINT stride = sizeof(GrassSquare), offset = 0;
    context->IASetVertexBuffers(0, 1, mSquareBuffer.GetAddressOf(), &stride, &offset);
    context->IASetIndexBuffer(mBladeIndices.Get(), DXGI_FORMAT_R16_UINT, 0);
    ID3D11SamplerState* const samplers[2] = { mEnds.Get(), mRepeats.Get() };
    ID3D11Buffer* const lights[2] = { mApi.mShadows.receiver_cb.Get(), mApi.mPointLightCb.Get() };
    context->VSSetShader(mBladeCorners.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, mBladeConstants.GetAddressOf());
    context->VSSetConstantBuffers(5, 2, lights);
    context->VSSetSamplers(0, 2, samplers);
    context->PSSetShader(mBlade.Get(), nullptr, 0);
    for (int layer = 0; layer < (mHasBelow ? 2 : 1); layer++) {
        FindGrassSquares(view, gGrass.cells[layer], mSquares);
        if (std::all_of(std::begin(mSquares), std::end(mSquares), [](const auto& level) { return level.empty(); })) {
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        ThrowIfFailed(context->Map(mSquareBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
        for (int level = 0; level < GRASS_LEVELS; level++) {
            mSquares[level].resize(std::min(mSquares[level].size(), (size_t)MOST_SQUARES));
            std::copy(mSquares[level].begin(), mSquares[level].end(),
                      (GrassSquare*)mapped.pData + (size_t)level * MOST_SQUARES);
        }
        context->Unmap(mSquareBuffer.Get(), 0);
        values.mapHigh[2] = (float)layer;
        mApi.UploadBuffer(mBladeConstants.Get(), &values, sizeof(values));
        const Layer& map = mLayers[layer];
        ID3D11ShaderResourceView* const maps[MAPS] = { map.colors.view.Get(),
                                                       map.depth.view.Get(),
                                                       map.normals.view.Get(),
                                                       mBend[mNow].view.Get(),
                                                       mMark[mNow].view.Get(),
                                                       mNoise.Get(),
                                                       mApi.mShadows.maps.Get(),
                                                       mApi.mShadows.moving_maps.Get(),
                                                       mClumps.Get(),
                                                       mLayers[0].floor.view.Get() };
        context->VSSetShaderResources(0, MAPS, maps);
        for (int level = 0; level < GRASS_LEVELS; level++) {
            if (!mSquares[level].empty()) {
                context->DrawIndexedInstanced(mBladeCount[level], (UINT)mSquares[level].size(), mBladeFirst[level], 0,
                                              (UINT)level * MOST_SQUARES);
            }
        }
    }
    ID3D11ShaderResourceView* const none[MAPS] = {};
    context->VSSetShaderResources(0, MAPS, none); // The shadow maps are drawn to again.
}

bool GrassD3D11::Draw(const GrassDraw& draw) {
    CheckPlace();
    if (mShaderState != 1 || mGround.empty()) {
        return false;
    }
    MakeMaps();
    if (NeedsMap(draw)) {
        DrawMap();
    }
    if (mHasMap) {
        Stir();
        DrawBlades(draw);
    }
    return true;
}

} // namespace Fast
#endif
