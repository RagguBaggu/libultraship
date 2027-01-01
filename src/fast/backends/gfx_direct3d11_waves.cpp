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
constexpr float TEXEL = (float)WAVE_REACH / WAVE_MAP;
constexpr double STEPS_PER_SECOND = 60.0;
constexpr float SPEED = 84.0f;       // of the waves, in units of the world per second
constexpr float CALMING = 0.5f;      // The movement gets 2.7 times smaller in 1 / so many seconds.
constexpr float STICKINESS = 9.0f;   // takes away the smallest waves first
constexpr double CALM_AFTER = 9.0;   // seconds until there is nothing left of a wave
constexpr int MOST_STEPS = 6;        // in one picture. If the game is that slow, the waves are, too.
constexpr double PAUSE = 0.6;        // Seconds. After a longer one everything starts from calm water.
constexpr float JUMP = 200.0f;       // A body that is this far from where it was didn't swim there.
constexpr UINT SOURCES = 64;         // in one step
constexpr float BODY_WAVE = 0.38f;   // how high the water rises where a body was, for each unit of its radius
constexpr float LEAST_MOVE = 0.02f;  // Bodies that move less than this in a step make no waves.
constexpr float BANKS_AHEAD = 64.0f; // The banks are drawn again when Link has come this far.
constexpr UINT MOST_DROPS = 1000;
constexpr UINT FLOW_MAP = 128; // texels across. Between them it changes smoothly.
constexpr UINT FLOW_CORNERS = 9000;
constexpr float SMALLEST_DENT = TEXEL * 1.7f;
} // namespace

// WavesCB in shaders/directx/waves.shader.hlsl
struct WavesD3D11::Source {
    float way[4], what[4];
};

struct WavesD3D11::Constants {
    float here[4];
    float speed[4];
    float toPicture[4][4];
    float eye[4];
    float light[4];
    Source source[SOURCES];
};

struct WavesD3D11::DropCorner { // one for each drop
    float middle[4], way[4], left;
};

WavesD3D11::WavesD3D11(GfxRenderingAPIDX11& api) : mApi(api), mValues(std::make_unique<Constants>()) {
    UINT support = 0;
    mApi.mDevice->CheckFormatSupport(DXGI_FORMAT_R32G32_FLOAT, &support);
    mFormat = (support & D3D11_FORMAT_SUPPORT_BLENDABLE) != 0 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R16G16_FLOAT;
    MakeStates();
    CompileShaders();
}

WavesD3D11::~WavesD3D11() = default;

WavesD3D11::Target WavesD3D11::MakeTarget(DXGI_FORMAT format, UINT size, bool mips) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = size;
    desc.MipLevels = mips ? 6 : 1; // The waves on the smallest one are still 100 units apart.
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    Target target;
    ThrowIfFailed(mApi.mDevice->CreateTexture2D(&desc, nullptr, target.texture.GetAddressOf()));
    ThrowIfFailed(mApi.mDevice->CreateRenderTargetView(target.texture.Get(), nullptr, target.target.GetAddressOf()));
    ThrowIfFailed(mApi.mDevice->CreateShaderResourceView(target.texture.Get(), nullptr, target.view.GetAddressOf()));
    return target;
}

ComPtr<ID3D11Buffer> WavesD3D11::MakeBuffer(UINT size, UINT kind) {
    D3D11_BUFFER_DESC desc = {};
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.ByteWidth = size;
    desc.BindFlags = kind;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> buffer;
    ThrowIfFailed(mApi.mDevice->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()));
    return buffer;
}

void WavesD3D11::MakeStates() {
    ID3D11Device* device = mApi.mDevice.Get();
    mConstants = MakeBuffer(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
    mBankBuffer = MakeBuffer(WAVE_BANKS * sizeof(WaveBank), D3D11_BIND_VERTEX_BUFFER);
    mFlowBuffer = MakeBuffer(FLOW_CORNERS * sizeof(FlowCorner), D3D11_BIND_VERTEX_BUFFER);
    mDropBuffer = MakeBuffer(MOST_DROPS * sizeof(DropCorner), D3D11_BIND_VERTEX_BUFFER);

    const auto blend = [device](D3D11_BLEND from, D3D11_BLEND to, D3D11_BLEND_OP how, ComPtr<ID3D11BlendState>& state) {
        D3D11_BLEND_DESC desc = {};
        D3D11_RENDER_TARGET_BLEND_DESC& target = desc.RenderTarget[0];
        target.BlendEnable = true;
        target.SrcBlend = from;
        target.DestBlend = to;
        target.BlendOp = how;
        target.SrcBlendAlpha = D3D11_BLEND_ZERO; // The alpha of the picture stays 1, as everywhere.
        target.DestBlendAlpha = D3D11_BLEND_ONE;
        target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ThrowIfFailed(device->CreateBlendState(&desc, state.GetAddressOf()));
    };
    blend(D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MIN, mLeast);
    blend(D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, mAdd);
    blend(D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, mBlend);

    D3D11_RASTERIZER_DESC rasterizer = {};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = true;
    ThrowIfFailed(device->CreateRasterizerState(&rasterizer, mRasterizer.GetAddressOf()));
    D3D11_DEPTH_STENCIL_DESC depth = {};
    ThrowIfFailed(device->CreateDepthStencilState(&depth, mNoDepth.GetAddressOf()));
    depth.DepthEnable = true;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    ThrowIfFailed(device->CreateDepthStencilState(&depth, mDepth.GetAddressOf()));
    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    ThrowIfFailed(device->CreateSamplerState(&sampler, mFlowSampler.GetAddressOf()));
}

void WavesD3D11::CompileShaders() {
    const std::optional<std::string> file = dx_include_fs("shaders/directx/waves.shader.hlsl");
    if (!file.has_value()) {
        SPDLOG_ERROR("No waves on water: their shader is missing. Does soh.o2r belong to this version of the game?");
        mShaderState = -1;
        return;
    }
    const std::string source = "#define MAP " + std::to_string(WAVE_MAP) + ".0\n#define REACH " +
                               std::to_string(WAVE_REACH) + ".0\n#define SOURCES " + std::to_string(SOURCES) + "\n" +
                               *file;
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
                // The numbers of an input stay the same for so many copies of a shape.
                const auto input = [](const char* name, DXGI_FORMAT format, size_t offset, UINT copies) {
                    return D3D11_INPUT_ELEMENT_DESC{ name,  0, format, 0, (UINT)offset, D3D11_INPUT_PER_INSTANCE_DATA,
                                                     copies };
                };
                vertex("VSWhole", mWhole);
                vertex("VSSource", mSourceCorners);
                const ComPtr<ID3DBlob> bank = vertex("VSBank", mBankCorners), drop = vertex("VSDrop", mDropCorners);
                const ComPtr<ID3DBlob> flow = vertex("VSFlow", mFlowPlaces);
                const D3D11_INPUT_ELEMENT_DESC flow_inputs[] = {
                    { "PLACE", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(FlowCorner, place) },
                    { "FLOW", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(FlowCorner, flow) },
                };
                ThrowIfFailed(device->CreateInputLayout(flow_inputs, ARRAYSIZE(flow_inputs), flow->GetBufferPointer(),
                                                        flow->GetBufferSize(), mFlowInput.GetAddressOf()));
                const D3D11_INPUT_ELEMENT_DESC bank_inputs[] = {
                    input("ENDS", DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(WaveBank, from), 4),
                    input("STEEP", DXGI_FORMAT_R32_FLOAT, offsetof(WaveBank, steep), 4),
                };
                ThrowIfFailed(device->CreateInputLayout(bank_inputs, ARRAYSIZE(bank_inputs), bank->GetBufferPointer(),
                                                        bank->GetBufferSize(), mBankInput.GetAddressOf()));
                const D3D11_INPUT_ELEMENT_DESC drop_inputs[] = {
                    input("MIDDLE", DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(DropCorner, middle), 1),
                    input("WAY", DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(DropCorner, way), 1),
                    input("LEFT", DXGI_FORMAT_R32_FLOAT, offsetof(DropCorner, left), 1),
                };
                ThrowIfFailed(device->CreateInputLayout(drop_inputs, ARRAYSIZE(drop_inputs), drop->GetBufferPointer(),
                                                        drop->GetBufferSize(), mDropInput.GetAddressOf()));
                pixel("PSBank", mBank);
                pixel("PSFlow", mFlowShader);
                pixel("PSCarry", mCarry);
                pixel("PSStep", mStep);
                pixel("PSSource", mSource);
                pixel("PSSlopes", mMakeSlopes);
                pixel("PSDrop", mDrop);
                mShaderState = 1;
            } catch (const std::exception& e) {
                SPDLOG_ERROR("No waves on water: {}", e.what());
                mShaderState = -1;
            }
        },
        true);
}

bool WavesD3D11::IsReady() const {
    return mShaderState == 1;
}

ID3D11ShaderResourceView* WavesD3D11::Map() const {
    return mCalm ? nullptr : mSlopes.view.Get();
}

// What the maps hold belongs to another place or time.
void WavesD3D11::Forget() {
    mCalm = true;
    mPlaces.clear();
}

void WavesD3D11::Upload(const std::vector<Source>& sources) {
    std::copy(sources.begin(), sources.end(), mValues->source);
    mApi.UploadBuffer(mConstants.Get(), mValues.get(), sizeof(Constants));
}

void WavesD3D11::DrawWhole(ID3D11PixelShader* shader, const Target& from, const Target& target) {
    ID3D11DeviceContext* context = mApi.mContext.Get();
    const Target& before = mWaves[1 - mNow];
    ID3D11ShaderResourceView* const maps[3] = { from.view.Get(),
                                                target.view.Get() == before.view.Get() ? nullptr : before.view.Get(),
                                                mBanks.view.Get() };
    ID3D11ShaderResourceView* const none[3] = {};
    context->PSSetShaderResources(0, 3, none);
    context->OMSetRenderTargets(1, target.target.GetAddressOf(), nullptr);
    context->PSSetShaderResources(0, 3, maps);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context->IASetInputLayout(nullptr);
    context->VSSetShader(mWhole.Get(), nullptr, 0);
    context->PSSetShader(shader, nullptr, 0);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 3, none);
}

// The banks around Link, when he has moved or the water has risen
void WavesD3D11::DrawBanks() {
    const std::vector<WaveBank>& banks = gWaterWaves.banks;
    if (mBankVersion == gWaterWaves.bankVersion &&
        std::max(std::fabs(mHere[0] - mBanksHere[0]), std::fabs(mHere[1] - mBanksHere[1])) < BANKS_AHEAD) {
        return;
    }
    mBankVersion = gWaterWaves.bankVersion;
    std::copy_n(mHere, 2, mBanksHere);
    ID3D11DeviceContext* context = mApi.mContext.Get();
    const float water[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    context->ClearRenderTargetView(mBanks.target.Get(), water);
    // What lies further away would end up on the wrong side of the map.
    const auto near_ = [this](const float(&a)[2], const float(&b)[2]) {
        for (int i = 0; i < 2; i++) {
            if (std::fabs((a[i] + b[i]) / 2.0f - mHere[i]) > WAVE_REACH / 2.0f) {
                return false;
            }
        }
        return true;
    };
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    ThrowIfFailed(context->Map(mBankBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
    UINT count = 0;
    for (const WaveBank& bank : banks) {
        if (count < WAVE_BANKS && near_(bank.from, bank.to)) {
            ((WaveBank*)mapped.pData)[count++] = bank;
        }
    }
    context->Unmap(mBankBuffer.Get(), 0);
    if (count == 0) {
        return;
    }
    const UINT stride = sizeof(WaveBank), offset = 0;
    context->OMSetRenderTargets(1, mBanks.target.GetAddressOf(), nullptr);
    context->OMSetBlendState(mLeast.Get(), nullptr, 0xFFFFFFFF);
    context->IASetInputLayout(mBankInput.Get());
    context->IASetVertexBuffers(0, 1, mBankBuffer.GetAddressOf(), &stride, &offset);
    context->VSSetShader(mBankCorners.Get(), nullptr, 0);
    context->PSSetShader(mBank.Get(), nullptr, 0);
    context->DrawInstanced(6, count * 4, 0, 0);
}

// The water of the last picture, as far as it is on the map and flows
void WavesD3D11::DrawFlow() {
    const UINT count = (UINT)std::min(mFlowCorners.size(), (size_t)FLOW_CORNERS);
    mFlows = count > 0;
    if (!mFlows) {
        return;
    }
    ID3D11DeviceContext* context = mApi.mContext.Get();
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    ThrowIfFailed(context->Map(mFlowBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
    memcpy(mapped.pData, mFlowCorners.data(), count * sizeof(FlowCorner));
    context->Unmap(mFlowBuffer.Get(), 0);
    Upload({}); // where the middle is
    const D3D11_VIEWPORT small_ = { 0.0f, 0.0f, (float)FLOW_MAP, (float)FLOW_MAP, 0.0f, 1.0f };
    const D3D11_VIEWPORT whole = { 0.0f, 0.0f, (float)WAVE_MAP, (float)WAVE_MAP, 0.0f, 1.0f };
    const float none[4] = {};
    const UINT stride = sizeof(FlowCorner), offset = 0;
    context->ClearRenderTargetView(mFlow.target.Get(), none);
    context->OMSetRenderTargets(1, mFlow.target.GetAddressOf(), nullptr);
    context->OMSetBlendState(mAdd.Get(), nullptr, 0xFFFFFFFF);
    context->RSSetViewports(1, &small_);
    context->IASetInputLayout(mFlowInput.Get());
    context->IASetVertexBuffers(0, 1, mFlowBuffer.GetAddressOf(), &stride, &offset);
    context->VSSetShader(mFlowPlaces.Get(), nullptr, 0);
    context->PSSetShader(mFlowShader.Get(), nullptr, 0);
    context->Draw(count, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->RSSetViewports(1, &whole);
}

void WavesD3D11::AddWater(const WaterCorner* corners, size_t count) {
    const float reach = WAVE_REACH / 2.0f;
    for (size_t i = 0; i + 2 < count; i += 3) {
        const WaterCorner* const c = corners + i;
        if (c->flow[0] == 0.0f && c->flow[1] == 0.0f) { // the same for all three
            continue;
        }
        bool near_ = true;
        for (int j = 0; j < 3; j += 2) {
            const auto [least, most] = std::minmax({ c[0].world[j], c[1].world[j], c[2].world[j] });
            near_ &= least < mHere[j / 2] + reach && most > mHere[j / 2] - reach;
        }
        for (int j = 0; j < 3 && near_; j++) {
            mFlowCorners.push_back({ { c[j].world[0], c[j].world[2] }, { c->flow[0], c->flow[1] } });
        }
    }
}

// Everything that disturbs the water between two times. share and before: how far the picture's time has come at the
// end and at the start of this step, 0 to 1 since the last picture.
void WavesD3D11::FindSources(double from, double to, float share, float before, std::vector<Source>& sources) {
    sources.clear();
    const auto add = [&sources](const float(&way)[4], const float(&what)[4]) {
        if (sources.size() < SOURCES) {
            Source& source = sources.emplace_back();
            std::copy_n(way, 4, source.way);
            std::copy_n(what, 4, source.what);
        }
    };
    const float reach = WAVE_REACH * 0.45f;
    for (const WaveBody& body : gWaterWaves.bodies) {
        const auto last = mPlaces.find(body.id);
        if (last == mPlaces.end() || (body.deep <= 0.0f && last->second.deep <= 0.0f) ||
            std::max(std::fabs(body.x - mHere[0]), std::fabs(body.z - mHere[1])) > reach) {
            continue;
        }
        const Place& old = last->second;
        const auto at = [&](float t) {
            return Place{ old.x + (body.x - old.x) * t, old.z + (body.z - old.z) * t,
                          old.deep + (body.deep - old.deep) * t };
        };
        const Place a = at(before), b = at(share);
        const float height = BODY_WAVE * body.radius;
        // Who stands still in flowing water moves through it, too.
        if (mFlows || std::hypot(b.x - a.x, b.z - a.z) + std::fabs(b.deep - a.deep) * body.radius >= LEAST_MOVE) {
            add({ a.x, a.z, b.x, b.z },
                { std::max(body.radius, SMALLEST_DENT), -height * a.deep, -height * b.deep, 0 });
        }
    }
    std::erase_if(gWaterWaves.hits, [&](const WaterHit& hit) {
        if (hit.seconds > to) {
            return false;
        }
        if (hit.seconds > from - PAUSE && std::max(std::fabs(hit.x - mHere[0]), std::fabs(hit.z - mHere[1])) < reach) {
            add({ hit.x, hit.z, hit.x, hit.z }, { std::max(hit.radius, SMALLEST_DENT), 0.0f, -hit.depth, 1.0f });
        }
        return true;
    });
}

void WavesD3D11::Step(const std::vector<Source>& sources) {
    if (mCalm && sources.empty()) {
        return;
    }
    ID3D11DeviceContext* context = mApi.mContext.Get();
    if (mCalm) {
        const float nothing[4] = {};
        for (const Target& waves : mWaves) {
            context->ClearRenderTargetView(waves.target.Get(), nothing);
        }
        mCalm = false;
    }
    DrawBanks();
    Upload(sources);
    if (mFlows) {
        DrawWhole(mCarry.Get(), mWaves[mNow], mCarried);
    }
    DrawWhole(mStep.Get(), mFlows ? mCarried : mWaves[mNow], mWaves[1 - mNow]);
    mNow = 1 - mNow;
    if (!sources.empty()) {
        mCalmFrom = (double)mSteps / STEPS_PER_SECOND + CALM_AFTER;
        // It is still the target of the step.
        context->OMSetBlendState(mAdd.Get(), nullptr, 0xFFFFFFFF);
        context->VSSetShader(mSourceCorners.Get(), nullptr, 0);
        context->PSSetShader(mSource.Get(), nullptr, 0);
        context->DrawInstanced(6, (UINT)sources.size() * 4, 0, 0);
    }
}

bool WavesD3D11::Update() {
    if (mPicture == mApi.mPicture || mShaderState != 1) {
        return false;
    }
    mPicture = mApi.mPicture;
    const WaterWaves& waves = gWaterWaves.waves;
    const double seconds = waves.seconds, passed = seconds - mSeconds;
    const bool afresh = passed < 0.0 || passed > PAUSE || !gWaterWaves.on ||
                        std::max(std::fabs(waves.x - mHere[0]), std::fabs(waves.z - mHere[1])) > WAVE_REACH / 4.0f;
    mSeconds = seconds;
    mHere[0] = waves.x;
    mHere[1] = waves.z;
    const int64_t steps_now = (int64_t)std::floor(seconds * STEPS_PER_SECOND);
    if (afresh) {
        Forget();
        mSteps = steps_now;
    }
    if (!gWaterWaves.on) {
        return false;
    }
    if (mWaves[0].view == nullptr) {
        mWaves[0] = MakeTarget(mFormat, WAVE_MAP, false);
        mWaves[1] = MakeTarget(mFormat, WAVE_MAP, false);
        mCarried = MakeTarget(mFormat, WAVE_MAP, false);
        mBanks = MakeTarget(DXGI_FORMAT_R8_UNORM, WAVE_MAP, false);
        mSlopes = MakeTarget(DXGI_FORMAT_R16G16B16A16_FLOAT, WAVE_MAP, true);
        mFlow = MakeTarget(DXGI_FORMAT_R16G16B16A16_FLOAT, FLOW_MAP, false);
    }

    Constants& values = *mValues;
    values.here[0] = mHere[0];
    values.here[1] = mHere[1];
    values.here[2] = (float)(seconds * STEPS_PER_SECOND - (double)steps_now);
    values.here[3] = waves.strength;
    const float step = (float)(1.0 / STEPS_PER_SECOND);
    values.speed[0] = SPEED * SPEED * step * step / (TEXEL * TEXEL);
    values.speed[1] = step;
    values.speed[2] = std::exp(-step * CALMING);
    values.speed[3] = STICKINESS * step / (TEXEL * TEXEL);

    ID3D11DeviceContext* context = mApi.mContext.Get();
    const D3D11_VIEWPORT whole = { 0.0f, 0.0f, (float)WAVE_MAP, (float)WAVE_MAP, 0.0f, 1.0f };
    context->RSSetViewports(1, &whole);
    context->RSSetState(mRasterizer.Get());
    context->OMSetDepthStencilState(mNoDepth.Get(), 0);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetConstantBuffers(0, 1, mConstants.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, mConstants.GetAddressOf());

    const int steps = (int)std::min<int64_t>(steps_now - mSteps, MOST_STEPS);
    mSteps = steps_now - steps;
    mFlows = false;
    if (steps > 0 && (!mCalm || !gWaterWaves.bodies.empty() || !gWaterWaves.hits.empty())) {
        DrawFlow();
        ID3D11ShaderResourceView* const flow = mFlows ? mFlow.view.Get() : nullptr;
        context->VSSetShaderResources(3, 1, &flow);
        context->PSSetShaderResources(3, 1, &flow);
        context->VSSetSamplers(0, 1, mFlowSampler.GetAddressOf());
        context->PSSetSamplers(0, 1, mFlowSampler.GetAddressOf());
    }
    std::vector<Source> sources;
    for (int i = 0; i < steps; i++) {
        const double from = (double)mSteps / STEPS_PER_SECOND;
        mSteps++;
        values.light[3] = (float)std::fmod((double)mSteps / STEPS_PER_SECOND, 1000.0);
        FindSources(from, (double)mSteps / STEPS_PER_SECOND, (float)(i + 1) / (float)steps, (float)i / (float)steps,
                    sources);
        Step(sources);
    }
    if (mFlows) {
        ID3D11ShaderResourceView* const none = nullptr;
        context->VSSetShaderResources(3, 1, &none);
        context->PSSetShaderResources(3, 1, &none);
    }
    mFlowCorners.clear(); // This picture brings its own.
    if (steps > 0 || afresh) {
        mPlaces.clear();
        for (const WaveBody& body : gWaterWaves.bodies) {
            mPlaces[body.id] = { body.x, body.z, body.deep };
        }
    }
    mCalm = mCalm || seconds > mCalmFrom;
    if (!mCalm) {
        Upload({});
        DrawWhole(mMakeSlopes.Get(), mWaves[mNow], mSlopes);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->GenerateMips(mSlopes.view.Get());
    }
    return true;
}

bool WavesD3D11::DrawDrops(const IceMirrorDraw& view) {
    const std::vector<WaterDrop>& drops = gWaterWaves.drops;
    if (mShaderState != 1 || drops.empty()) {
        return false;
    }
    const double now = gWaterWaves.waves.seconds;
    ID3D11DeviceContext* context = mApi.mContext.Get();
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    ThrowIfFailed(context->Map(mDropBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
    UINT count = 0;
    for (const WaterDrop& drop : drops) {
        const float t = (float)(now - drop.born), left = (float)(drop.gone - now);
        if (t < 0.0f || left <= 0.0f || count == MOST_DROPS) {
            continue;
        }
        DropCorner& corner = ((DropCorner*)mapped.pData)[count++];
        const float whole = (float)(drop.gone - drop.born);
        corner = { { drop.at[0] + drop.speed[0] * t, drop.at[1] + (drop.speed[1] - DROP_GRAVITY * t / 2.0f) * t,
                     drop.at[2] + drop.speed[2] * t, drop.size },
                   { drop.speed[0], drop.speed[1] - DROP_GRAVITY * t, drop.speed[2], drop.cloud ? 1.0f : 0.0f },
                   left / whole };
    }
    context->Unmap(mDropBuffer.Get(), 0);
    if (count == 0) {
        return false;
    }
    Constants& values = *mValues;
    memcpy(values.toPicture, view.toPicture, sizeof(values.toPicture));
    std::copy_n(view.eye, 3, values.eye);
    values.eye[3] = mApi.mViewport.Height;
    std::copy_n(gWaterWaves.waves.light, 3, values.light);
    Upload({});

    const FramebufferDX11& fb = mApi.mFrameBuffers[mApi.mCurrentFramebuffer];
    context->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(), fb.depth_stencil_view.Get());
    context->RSSetViewports(1, &mApi.mViewport);
    context->RSSetState(mRasterizer.Get());
    context->OMSetDepthStencilState(mDepth.Get(), 0);
    context->OMSetBlendState(mBlend.Get(), nullptr, 0xFFFFFFFF);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(mDropInput.Get());
    const UINT stride = sizeof(DropCorner), offset = 0;
    context->IASetVertexBuffers(0, 1, mDropBuffer.GetAddressOf(), &stride, &offset);
    context->VSSetShader(mDropCorners.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, mConstants.GetAddressOf());
    context->PSSetShader(mDrop.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, mConstants.GetAddressOf());
    context->DrawInstanced(6, count, 0, 0);
    return true;
}

} // namespace Fast
#endif
