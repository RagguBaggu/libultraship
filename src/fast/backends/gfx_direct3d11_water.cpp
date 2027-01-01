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
constexpr UINT FIRST_CORNERS = 6000;       // room in the buffer
constexpr size_t MAX_COUNTS = 48;          // per picture
constexpr float SAME_HEIGHT = 8.0f;        // slopes between two level parts belong to the nearer one
constexpr float APPEAR = 0.35f;            // seconds
constexpr int UNSEEN = 20;                 // after so many pictures without water the mirror image isn't made any more
constexpr float FEW = 0.0003f;             // less than this share of the picture isn't worth a mirror image
constexpr uint64_t SMOOTH_PICTURES = 1800; // smooth textures are kept for so many pictures without them
constexpr float BETTER = 1.3f;             // the mirror image moves to a height with so many times more water
} // namespace

// WaterCB in shaders/directx/water.shader.hlsl
struct WaterD3D11::WaterConstants {
    float toPicture[4][4];
    float toWorld[4][4];
    float eye[4];
    float view[4];
    float size[4];
    float look[4];
    float fog[4];
    float waves[4];
    float light[4];
};

// WaterTexturesCB in shaders/directx/default.shader.hlsl
struct WaterTextureConstants {
    int32_t moved[2][4]; // [0][2]: whether the pattern is hidden, [0][3]: whether there are waves
    float toWorld[4][4];
    float view[4];
    float waves[4];
};

WaterD3D11::WaterD3D11(GfxRenderingAPIDX11& api) : mApi(api), mWaves(api) {
    MakeStates();
    CompileShaders();
}

void WaterD3D11::MakeStates() {
    ID3D11Device* device = mApi.mDevice.Get();
    D3D11_BUFFER_DESC desc = {};
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.ByteWidth = sizeof(WaterConstants);
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ThrowIfFailed(device->CreateBuffer(&desc, nullptr, mConstants.GetAddressOf()));

    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_ANISOTROPIC; // Water is mostly seen at a low angle.
    sampler.MaxAnisotropy = 8;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    ThrowIfFailed(device->CreateSamplerState(&sampler, mRippleSampler.GetAddressOf()));

    D3D11_DEPTH_STENCIL_DESC depth = {};
    depth.DepthEnable = true;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    ThrowIfFailed(device->CreateDepthStencilState(&depth, mDepth.GetAddressOf()));

    // The shader has multiplied the color already: what it adds is more than what it takes away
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
    ThrowIfFailed(device->CreateBlendState(&blend, mBlend.GetAddressOf()));
}

void WaterD3D11::CompileShaders() {
    const std::optional<std::string> source = dx_include_fs("shaders/directx/water.shader.hlsl");
    if (!source.has_value()) {
        SPDLOG_ERROR("No reflections on water: their shader is missing. Does soh.o2r belong to this version of the "
                     "game?");
        mShaderState = -1;
        return;
    }
    mApi.mShaderWorkers.Add(
        [this, source = *source]() {
            try {
                const ComPtr<ID3DBlob> vertex = mApi.CompileShader(source, "VSMain", "vs_5_0");
                const ComPtr<ID3DBlob> pixel = mApi.CompileShader(source, "PSMain", "ps_5_0");
                ID3D11Device* device = mApi.mDevice.Get();
                ThrowIfFailed(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr,
                                                         mVertexShader.GetAddressOf()));
                ThrowIfFailed(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr,
                                                        mPixelShader.GetAddressOf()));
                const auto input = [](const char* name, DXGI_FORMAT format, size_t offset) {
                    return D3D11_INPUT_ELEMENT_DESC{ name, 0, format, 0, (UINT)offset, D3D11_INPUT_PER_VERTEX_DATA, 0 };
                };
                const D3D11_INPUT_ELEMENT_DESC inputs[] = {
                    input("PLACE", DXGI_FORMAT_R32G32B32_FLOAT, offsetof(WaterCorner, world)),
                    input("RIPPLES", DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(WaterCorner, ripples)),
                    input("NORMAL", DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(WaterCorner, normal)), // and strength
                };
                ThrowIfFailed(device->CreateInputLayout(inputs, ARRAYSIZE(inputs), vertex->GetBufferPointer(),
                                                        vertex->GetBufferSize(), mInput.GetAddressOf()));
                mShaderState = 1;
            } catch (const std::exception& e) {
                SPDLOG_ERROR("No reflections on water: {}", e.what());
                mShaderState = -1;
            }
        },
        true);
}

// The answers for earlier pictures, as far as they are there
void WaterD3D11::ReadCounts() {
    for (int i = 1; i <= (int)ARRAYSIZE(mCounts); i++) { // from the oldest one
        Counts& counts = mCounts[(mCurrentCounts + i) % ARRAYSIZE(mCounts)];
        if (!counts.pending) {
            continue;
        }
        std::vector<Seen> seen;
        for (size_t j = 0; j < counts.used; j++) {
            UINT64 samples = 0;
            // Without waiting. The last one is finished last.
            const Count& count = counts.counts[counts.used - 1 - j];
            const HRESULT result =
                mApi.mContext->GetData(count.query.Get(), &samples, sizeof(samples), D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (result == S_FALSE) {
                return;
            }
            const auto same = std::find_if(seen.begin(), seen.end(), [&](const Seen& other) {
                return std::fabs(other.height - count.height) < SAME_HEIGHT / 4.0f;
            });
            if (result != S_OK) {
                continue; // the graphics card was reset
            } else if (same != seen.end()) {
                same->samples += samples;
            } else {
                seen.push_back({ count.height, samples });
            }
        }
        counts.pending = false;
        ChooseHeight(seen, counts.whole);
    }
}

void WaterD3D11::ChooseHeight(const std::vector<Seen>& seen, float whole) {
    const auto most =
        std::max_element(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.samples < b.samples; });
    if (most == seen.end() || (float)most->samples <= whole * (mHeight.has_value() ? FEW / 2.0f : FEW)) {
        if (++mUnseen >= UNSEEN) {
            mHeight.reset();
        }
        return;
    }
    mUnseen = 0;
    if (mHeight.has_value()) {
        // The same water may have risen or sunk since.
        const auto now = std::min_element(seen.begin(), seen.end(), [this](const Seen& a, const Seen& b) {
            return std::fabs(a.height - *mHeight) < std::fabs(b.height - *mHeight);
        });
        if (std::fabs(now->height - *mHeight) < SAME_HEIGHT && (float)most->samples < BETTER * (float)now->samples) {
            mHeight = now->height;
            return;
        }
    }
    mHeight = most->height;
}

std::optional<float> WaterD3D11::Start(const IceMirrorDraw& view) {
    const auto now = std::chrono::steady_clock::now();
    const float seconds = std::min(std::chrono::duration<float>(now - mLastStart).count(), 0.1f);
    mLastStart = now;
    mView = view;
    mPicture = mApi.mPicture;
    mCornersUsed = 0;
    mNumOpaque = 0;
    ReadCounts();
    if (mCounts[mCurrentCounts].used == 0) {
        ChooseHeight({}, 0.0f); // There was no water at all in the last picture.
    }
    mCurrentCounts = (mCurrentCounts + 1) % ARRAYSIZE(mCounts);
    Counts& counts = mCounts[mCurrentCounts];
    counts.used = 0; // If the graphics card is that far behind, those are given up.
    counts.pending = false;
    if (mShaderState != 1 || !mHeight.has_value()) {
        mShown = 0.0f;
        return std::nullopt;
    }
    mShown = std::min(mShown + seconds / APPEAR, 1.0f);
    return mHeight;
}

// Returns the number of the first one in the buffer.
UINT WaterD3D11::Put(const std::vector<WaterCorner>& corners) {
    const UINT count = (UINT)corners.size();
    if (mCornersUsed + count > mCornersSize) {
        mCornersSize = std::max({ FIRST_CORNERS, mCornersSize * 2, count * 2 });
        mCornersUsed = 0;
        D3D11_BUFFER_DESC desc = {};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = mCornersSize * sizeof(WaterCorner);
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ThrowIfFailed(mApi.mDevice->CreateBuffer(&desc, nullptr, mCorners.ReleaseAndGetAddressOf()));
    }
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    ThrowIfFailed(mApi.mContext->Map(
        mCorners.Get(), 0, mCornersUsed == 0 ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped));
    memcpy((WaterCorner*)mapped.pData + mCornersUsed, corners.data(), count * sizeof(WaterCorner));
    mApi.mContext->Unmap(mCorners.Get(), 0);
    mCornersUsed += count;
    return mCornersUsed - count;
}

bool WaterD3D11::Draw(const WaterDraw& draw) {
    if (mPicture != mApi.mPicture || mShaderState != 1 || draw.count == 0) {
        return false;
    }
    if (draw.opaque) {
        if (mNumOpaque == mOpaque.size()) {
            mOpaque.emplace_back();
        }
        OpaqueWater& water = mOpaque[mNumOpaque++];
        water.draw = draw;
        water.corners.assign(draw.corners, draw.corners + draw.count);
        water.draw.corners = water.corners.data();
        return false;
    }
    DrawNow(draw);
    return true;
}

bool WaterD3D11::DrawOpaque() {
    if (mPicture != mApi.mPicture || mNumOpaque == 0) {
        return false;
    }
    for (size_t i = 0; i < mNumOpaque; i++) {
        DrawNow(mOpaque[i].draw);
    }
    mNumOpaque = 0;
    return true;
}

void WaterD3D11::DrawNow(const WaterDraw& draw) {
    // Before anything of this is set
    mWaves.Update();
    mWaves.AddWater(draw.corners, draw.count);
    ID3D11ShaderResourceView* const waves = mWaves.Map();

    // What belongs to the same height is counted together.
    mHeights.clear();
    for (std::vector<WaterCorner>& group : mGroups) {
        group.clear();
    }
    for (size_t i = 0; i + 2 < draw.count; i += 3) {
        const WaterCorner* c = draw.corners + i;
        const float height = (c[0].world[1] + c[1].world[1] + c[2].world[1]) / 3.0f;
        const auto nearest = std::min_element(mHeights.begin(), mHeights.end(), [height](float a, float b) {
            return std::fabs(a - height) < std::fabs(b - height);
        });
        size_t group = nearest - mHeights.begin();
        if (nearest == mHeights.end() || std::fabs(*nearest - height) > SAME_HEIGHT) {
            group = mHeights.size();
            mHeights.push_back(height);
            if (mGroups.size() < mHeights.size()) {
                mGroups.emplace_back();
            }
        }
        mGroups[group].insert(mGroups[group].end(), c, c + 3);
    }

    ID3D11DeviceContext* context = mApi.mContext.Get();
    const FramebufferDX11& fb = mApi.mFrameBuffers[mApi.mCurrentFramebuffer];
    IceMirrorD3D11* mirror = mApi.mIceMirror.get();
    const bool image = mShown > 0.0f && mirror != nullptr && mirror->MakeImage();

    const D3D11_VIEWPORT& viewport = mApi.mViewport;
    const auto& in = mView.toPicture;
    WaterConstants constants;
    memcpy(constants.toPicture, in, sizeof(constants.toPicture));
    memcpy(constants.toWorld, mView.toWorld, sizeof(constants.toWorld));
    const float eye[4] = { mView.eye[0], mView.eye[1], mView.eye[2], image ? mirror->mBefore.view.mirror.y : 0.0f };
    const float view[4] = { viewport.TopLeftX, viewport.TopLeftY, 1.0f / viewport.Width, 1.0f / viewport.Height };
    // In the picture z = a * w + b.
    const float a = (in[2][0] * in[3][0] + in[2][1] * in[3][1] + in[2][2] * in[3][2]) /
                    (in[3][0] * in[3][0] + in[3][1] * in[3][1] + in[3][2] * in[3][2]);
    const float b = in[2][3] - a * in[3][3];
    const float size[4] = { image ? 0.5f / (float)mirror->mWidth : 0.0f, image ? 0.5f / (float)mirror->mHeight : 0.0f,
                            a, b };
    const float smooth = mShown * mShown * (3.0f - 2.0f * mShown);
    const float look[4] = { draw.look.strength * smooth, draw.look.ripples, (float)std::fmod(draw.look.seconds, 3600.0),
                            viewport.Height };
    const float fog[4] = { draw.fog[0], draw.fog[1], 0.0f, 0.0f };
    memcpy(constants.eye, eye, sizeof(eye));
    memcpy(constants.view, view, sizeof(view));
    memcpy(constants.size, size, sizeof(size));
    memcpy(constants.look, look, sizeof(look));
    memcpy(constants.fog, fog, sizeof(fog));
    const WaterWaves& moving = gWaterWaves.waves;
    const float place[4] = { waves != nullptr ? 1.0f / WAVE_REACH : 0.0f, moving.x, moving.z, image ? 1.0f : 0.0f };
    memcpy(constants.waves, place, sizeof(place));
    std::copy_n(moving.light, 3, constants.light);
    constants.light[3] = 0.0f;
    mApi.UploadBuffer(mConstants.Get(), &constants, sizeof(constants));

    if (const float bias = mApi.DecalDepthBias(); mRasterizer == nullptr || bias != mBias) {
        mBias = bias;
        D3D11_RASTERIZER_DESC desc = {};
        desc.FillMode = D3D11_FILL_SOLID;
        desc.CullMode = D3D11_CULL_NONE;
        desc.SlopeScaledDepthBias = bias; // so that it covers the water itself
        desc.ScissorEnable = true;
        ThrowIfFailed(mApi.mDevice->CreateRasterizerState(&desc, mRasterizer.ReleaseAndGetAddressOf()));
    }
    // Without an image and without waves nothing is drawn, only counted.
    const bool drawn = image || waves != nullptr;
    context->OMSetRenderTargets(drawn ? 1 : 0, drawn ? fb.render_target_view.GetAddressOf() : nullptr,
                                fb.depth_stencil_view.Get());
    context->RSSetViewports(1, &viewport);
    context->RSSetScissorRects(1, &mApi.mScissor);
    context->RSSetState(mRasterizer.Get());
    context->OMSetDepthStencilState(mDepth.Get(), 0);
    context->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(mInput.Get());
    context->VSSetShader(mVertexShader.Get(), nullptr, 0);
    // The register is free in the other vertex shaders.
    context->VSSetConstantBuffers(7, 1, mConstants.GetAddressOf());
    ID3D11ShaderResourceView* const none[5] = {};
    if (drawn) {
        ID3D11ShaderResourceView* const maps[5] = { image ? mirror->mImageView.Get() : nullptr,
                                                    image ? mirror->mNearView.Get() : nullptr,
                                                    image ? mirror->mNoise.Get() : nullptr,
                                                    image ? mirror->mDepthView.Get() : nullptr, waves };
        ID3D11SamplerState* const samplers[2] = { mRippleSampler.Get(),
                                                  image ? mirror->mSamplers[1].Get() : mRippleSampler.Get() };
        context->OMSetBlendState(mBlend.Get(), nullptr, 0xFFFFFFFF);
        context->PSSetShader(mPixelShader.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, mConstants.GetAddressOf());
        context->PSSetShaderResources(0, 5, maps);
        context->PSSetSamplers(0, 2, samplers);
    } else {
        context->PSSetShader(nullptr, nullptr, 0);
    }

    Counts& counts = mCounts[mCurrentCounts];
    counts.whole = viewport.Width * viewport.Height * (float)std::max(fb.msaa_level, 1u);
    for (size_t i = 0; i < mHeights.size(); i++) {
        const UINT first = Put(mGroups[i]);
        const UINT stride = sizeof(WaterCorner), offset = 0;
        context->IASetVertexBuffers(0, 1, mCorners.GetAddressOf(), &stride, &offset);
        Count* count = nullptr;
        if (counts.used < MAX_COUNTS) {
            if (counts.used == counts.counts.size()) {
                const D3D11_QUERY_DESC desc = { D3D11_QUERY_OCCLUSION, 0 };
                Count added = {};
                ThrowIfFailed(mApi.mDevice->CreateQuery(&desc, added.query.GetAddressOf()));
                counts.counts.push_back(std::move(added));
            }
            count = &counts.counts[counts.used++];
            count->height = mHeights[i];
            counts.pending = true;
            context->Begin(count->query.Get());
        }
        context->Draw((UINT)mGroups[i].size(), first);
        if (count != nullptr) {
            context->End(count->query.Get());
        }
    }
    if (drawn) {
        context->PSSetShaderResources(0, 5, none);
    }
    if (mWaves.IsReady()) {
        gWaterWaves.heights.insert(gWaterWaves.heights.end(), mHeights.begin(), mHeights.end());
    }
}

bool WaterD3D11::DrawDrops() {
    return mPicture == mApi.mPicture && mWaves.DrawDrops(mView);
}

// ---- The textures of the water itself -----------------------------------------------------------------------------

void WaterD3D11::SetTextures(const WaterTextures& textures) {
    ID3D11Device* device = mApi.mDevice.Get();
    ID3D11DeviceContext* context = mApi.mContext.Get();
    WaterTextureConstants constants = {};
    for (int t = 0; t < 2; t++) {
        std::copy_n(textures.moved[t], 2, constants.moved[t]);
    }
    // The first water of a picture shows the waves of the one before, which nobody can see.
    ID3D11ShaderResourceView* const waves = mPicture == mApi.mPicture ? mWaves.Map() : nullptr;
    if (waves != nullptr) {
        const D3D11_VIEWPORT& viewport = mApi.mViewport;
        constants.moved[0][3] = 1;
        memcpy(constants.toWorld, mView.toWorld, sizeof(constants.toWorld));
        const float view[4] = { viewport.TopLeftX, viewport.TopLeftY, 1.0f / viewport.Width, 1.0f / viewport.Height };
        const float place[4] = { 1.0f / WAVE_REACH, gWaterWaves.waves.x, gWaterWaves.waves.z, 0.0f };
        memcpy(constants.view, view, sizeof(view));
        memcpy(constants.waves, place, sizeof(place));
        context->PSSetShaderResources(10, 1, &waves);
        context->PSSetSamplers(10, 1, mRippleSampler.GetAddressOf());
    }
    if (mTextureConstants == nullptr) {
        D3D11_BUFFER_DESC desc = {};
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = sizeof(constants);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ThrowIfFailed(device->CreateBuffer(&desc, nullptr, mTextureConstants.GetAddressOf()));
    }
    mApi.UploadBuffer(mTextureConstants.Get(), &constants, sizeof(constants));
    context->PSSetConstantBuffers(7, 1, mTextureConstants.GetAddressOf());

    std::erase_if(mSmooth,
                  [this](const auto& smooth) { return smooth.second.picture + SMOOTH_PICTURES < mApi.mPicture; });
    for (UINT t = 0; t < 2; t++) {
        if (!mApi.mShaderProgram->usedTextures[t] || mApi.mCurrentTextureIds[t] >= mApi.mTextures.size()) {
            continue;
        }
        const TextureData& data = mApi.mTextures[mApi.mCurrentTextureIds[t]];
        if (data.texture == nullptr || data.sampler_state == nullptr) {
            continue;
        }
        SmoothTexture& smooth = mSmooth[data.texture.Get()];
        smooth.picture = mApi.mPicture;
        if (smooth.view == nullptr) {
            D3D11_TEXTURE2D_DESC desc;
            data.texture->GetDesc(&desc);
            desc.MipLevels = 0; // all of them
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            ComPtr<ID3D11Texture2D> texture;
            ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
            context->CopySubresourceRegion(texture.Get(), 0, 0, 0, 0, data.texture.Get(), 0, nullptr);
            ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), nullptr, smooth.view.GetAddressOf()));
            context->GenerateMips(smooth.view.Get());
            smooth.from = data.texture;
        }
        D3D11_SAMPLER_DESC desc;
        data.sampler_state->GetDesc(&desc);
        const bool soft = data.linear_filtering;
        const auto address = [](D3D11_TEXTURE_ADDRESS_MODE mode) {
            return mode == D3D11_TEXTURE_ADDRESS_WRAP ? 0 : mode == D3D11_TEXTURE_ADDRESS_MIRROR ? 1 : 2;
        };
        auto& sampler = mSmoothSamplers[soft ? 1 : 0][address(desc.AddressU)][address(desc.AddressV)];
        if (sampler == nullptr) {
            desc.Filter = soft ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR;
            desc.MaxAnisotropy = 8;
            ThrowIfFailed(device->CreateSamplerState(&desc, sampler.GetAddressOf()));
        }
        context->PSSetShaderResources(t, 1, smooth.view.GetAddressOf());
        context->PSSetSamplers(t, 1, sampler.GetAddressOf());
    }
}

} // namespace Fast
#endif
