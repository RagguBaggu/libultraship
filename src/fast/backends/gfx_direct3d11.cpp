#ifdef ENABLE_DX11

#include <cstdio>
#include <vector>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <optional>

#include <map>
#include <unordered_map>

#include <windows.h>
#include <versionhelpers.h>
#include <wrl/client.h>

#include <dxgi1_3.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#ifndef _LANGUAGE_C
#define _LANGUAGE_C
#endif

#include "fast/backends/gfx_window_manager_api.h"
#include "fast/backends/gfx_direct3d_common.h"

#define DECLARE_GFX_DXGI_FUNCTIONS
#include "fast/backends/gfx_dxgi.h"

#include "fast/backends/gfx_screen_config.h"
#include "ship/window/gui/Gui.h"
#include "fast/Fast3dGui.h"
#include "ship/Context.h"
#include "ship/config/ConsoleVariable.h"
#include "ship/window/Window.h"
#include "ship/utils/StrHash64.h"

#include "fast/backends/gfx_rendering_api.h"
#include "fast/interpreter.h"

#include <prism/processor.h>
#include "ship/config/ConsoleVariable.h"
#include <ship/resource/factory/ShaderFactory.h>
#include <ship/resource/ResourceManager.h>
#include "spdlog/spdlog.h"
#include "nlohmann/json.hpp"

#include "fast/Fast3dWindow.h"

#define DEBUG_D3D 0

using namespace Microsoft::WRL; // For ComPtr

namespace Fast {

GfxRenderingAPIDX11::~GfxRenderingAPIDX11() {
}

GfxRenderingAPIDX11::GfxRenderingAPIDX11(GfxWindowBackendDXGI* backend) {
    mWindowBackend = backend;
}

void GfxRenderingAPIDX11::CreateDepthStencilObjects(uint32_t width, uint32_t height, uint32_t msaa_count,
                                                    ID3D11DepthStencilView** view, ID3D11ShaderResourceView** srv) {
    D3D11_TEXTURE2D_DESC texture_desc;
    texture_desc.Width = width;
    texture_desc.Height = height;
    texture_desc.MipLevels = 1;
    texture_desc.ArraySize = 1;
    texture_desc.Format =
        mFeatureLevel >= D3D_FEATURE_LEVEL_10_0 ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R24G8_TYPELESS;
    texture_desc.SampleDesc.Count = msaa_count;
    texture_desc.SampleDesc.Quality = 0;
    texture_desc.Usage = D3D11_USAGE_DEFAULT;
    texture_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | (srv != nullptr ? D3D11_BIND_SHADER_RESOURCE : 0);
    texture_desc.CPUAccessFlags = 0;
    texture_desc.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(mDevice->CreateTexture2D(&texture_desc, nullptr, texture.GetAddressOf()));

    D3D11_DEPTH_STENCIL_VIEW_DESC view_desc;
    view_desc.Format = mFeatureLevel >= D3D_FEATURE_LEVEL_10_0 ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_D24_UNORM_S8_UINT;
    view_desc.Flags = 0;
    if (msaa_count > 1) {
        view_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        view_desc.Texture2DMS.UnusedField_NothingToDefine = 0;
    } else {
        view_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        view_desc.Texture2D.MipSlice = 0;
    }

    ThrowIfFailed(mDevice->CreateDepthStencilView(texture.Get(), &view_desc, view));

    if (srv != nullptr) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
        srv_desc.Format =
            mFeatureLevel >= D3D_FEATURE_LEVEL_10_0 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        srv_desc.ViewDimension = msaa_count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MostDetailedMip = 0;
        srv_desc.Texture2D.MipLevels = -1;

        ThrowIfFailed(mDevice->CreateShaderResourceView(texture.Get(), &srv_desc, srv));
    }
}
static bool CreateDeviceFunc(class GfxRenderingAPIDX11* self, bool SoftwareRenderer) {
#if DEBUG_D3D
    UINT device_creation_flags = D3D11_CREATE_DEVICE_DEBUG;
#else
    UINT device_creation_flags = 0;
#endif
    bool CreationFailed = false;
    const char HardwareText[320] = "\nUsing software renderer. Performance issues are to be expected.\n\n"
                                   "Please check your preferred GPU in Windows graphics or GPU driver settings and "
                                   "make sure you have the correct GPU drivers installed.\n\n"
                                   "You can also try to change the graphic backend of the port in its config file.\n"
                                   "Window->Backend->Id\n"
                                   "0 = DX11, 1 = OpenGL";
    const char SoftwareText[33] = "\nUsing software renderer failed.";

    if (SoftwareRenderer) {
        SPDLOG_INFO("Using software renderer.");
    }

    HRESULT res = self->mDX11CreateDevice(
        NULL, SoftwareRenderer ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, device_creation_flags, NULL,
        NULL, D3D11_SDK_VERSION, self->mDevice.GetAddressOf(), &self->mFeatureLevel, self->mContext.GetAddressOf());

    // Get and log name of adapter
    IDXGIDevice* DXGIDevice = nullptr;
    IDXGIAdapter* Adapter = nullptr;
    DXGI_ADAPTER_DESC adapterDesc;
    std::wstring adapterName;
    char adapterNameCStr[128] = "";
    char error_message[512];
    HRESULT res2;

    res2 = self->mDevice->QueryInterface(__uuidof(IDXGIDevice), (void**)&DXGIDevice);
    if (SUCCEEDED(res2)) {
        res2 = DXGIDevice->GetAdapter(&Adapter);
        if (SUCCEEDED(res2)) {
            res2 = Adapter->GetDesc(&adapterDesc);
            if (SUCCEEDED(res2)) {
                adapterName = adapterDesc.Description;
                wcstombs(adapterNameCStr, adapterName.c_str(), 128);
            }
            Adapter->Release();
        }
        DXGIDevice->Release();
    }
    SPDLOG_INFO("Using D3D adapter: {0}", adapterNameCStr);

    if (FAILED(res)) {
        CreationFailed = true;
        SPDLOG_WARN("Failed to create a D3D device. HRESULT: 0x{0:08x}", res);
        snprintf(error_message, sizeof(error_message), "Failed to create a D3D device on %s\nHRESULT: 0x%08X%s",
                 adapterNameCStr, res, SoftwareRenderer ? SoftwareText : HardwareText);
    }

    else if (self->mFeatureLevel < D3D_FEATURE_LEVEL_10_0) {
        CreationFailed = true;
        SPDLOG_WARN("D3D adapter doesn't support D3D feature level 10_0 or greater.");
        snprintf(error_message, sizeof(error_message), "%s doesn't support D3D feature level 10_0 or greater.%s",
                 adapterNameCStr, SoftwareRenderer ? SoftwareText : HardwareText);
    }

    else if (self->mFeatureLevel < D3D_FEATURE_LEVEL_10_1) {
        SPDLOG_WARN("D3D adapter doesn't support D3D feature level 10_1 or greater. MSAA setting will be ignored.");

    } else {
        // Check for Compute Shader support
        if (self->mDevice != NULL) {
            D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS features;
            self->mDevice->CheckFeatureSupport(D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, &features,
                                               sizeof(D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS));
            if (features.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x == false) {
                CreationFailed = true;
                SPDLOG_WARN("D3D adapter doesn't support compute shaders.");
                snprintf(error_message, sizeof(error_message), "%s doesn't support compute shaders.%s", adapterNameCStr,
                         SoftwareRenderer ? SoftwareText : HardwareText);
            }
        }
    }

    if (CreationFailed) {
        if (self->mContext) {
            self->mContext->Release();
        }
        if (self->mDevice) {
            self->mDevice->Release();
        }
        MessageBoxA(self->mWindowBackend->GetWindowHandle(), error_message, "Warning", MB_OK | MB_ICONWARNING);
        return false;
    }
    return true;
};

void GfxRenderingAPIDX11::Init() {
    // Load d3d11.dll
    mDX11Module = LoadLibraryW(L"d3d11.dll");
    if (mDX11Module == nullptr) {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), mWindowBackend->GetWindowHandle(), "d3d11.dll not found");
    }
    mDX11CreateDevice = (PFN_D3D11_CREATE_DEVICE)GetProcAddress(mDX11Module, "D3D11CreateDevice");

    // Load D3DCompiler_47.dll
    mCompilerModule = LoadLibraryW(L"D3DCompiler_47.dll");
    if (mCompilerModule == nullptr) {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), mWindowBackend->GetWindowHandle(),
                      "D3DCompiler_47.dll not found");
    }
    mD3dCompile = (pD3DCompile)GetProcAddress(mCompilerModule, "D3DCompile");
    mD3dCreateBlob = (decltype(mD3dCreateBlob))GetProcAddress(mCompilerModule, "D3DCreateBlob");
    mCompiledShaders.Open(Ship::Context::GetPathRelativeToAppDirectory("compiled-shaders.bin"));

    // Create D3D11 mDevice

    mWindowBackend->CreateFactoryAndDevice(DEBUG_D3D, 11, this, CreateDeviceFunc);

    // Create the swap chain
    mWindowBackend->CreateSwapChain(mDevice.Get(), [this]() {
        mFrameBuffers[0].render_target_view.Reset();
        mTextures[mFrameBuffers[0].texture_id].texture.Reset();
        mContext->ClearState();
        mContext->Flush();

        mLastShaderProgram = nullptr;
        mLastVertexBufferStride = 0;
        mLastBlendState.Reset();
        for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
            mLastResourceViews[i].Reset();
            mLastSamplerStates[i].Reset();
        }
        mLastDepthTest = -1;
        mLastDepthMask = -1;
        mLastZmodeDecal = -1;
        mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    });

    // Create D3D Debug mDevice if in debug mode

#if DEBUG_D3D
    ThrowIfFailed(mDevice->QueryInterface(__uuidof(ID3D11Debug), (void**)debug.GetAddressOf()),
                  mWindowBackend->GetWindowHandle(), "Failed to get ID3D11Debug device.");
#endif

    // Create the default framebuffer which represents the window
    FramebufferDX11& fb = mFrameBuffers[CreateFramebuffer()];

    // Check the size of the window
    DXGI_SWAP_CHAIN_DESC1 swap_chain_desc;
    ThrowIfFailed(mWindowBackend->GetSwapChain()->GetDesc1(&swap_chain_desc));
    mTextures[fb.texture_id].width = swap_chain_desc.Width;
    mTextures[fb.texture_id].height = swap_chain_desc.Height;
    fb.msaa_level = 1;

    for (uint32_t sample_count = 1; sample_count <= D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT; sample_count++) {
        ThrowIfFailed(mDevice->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, sample_count,
                                                             &mMsaaNumQualityLevels[sample_count - 1]));
    }

    // Create main vertex buffer

    D3D11_BUFFER_DESC vertex_buffer_desc;
    ZeroMemory(&vertex_buffer_desc, sizeof(D3D11_BUFFER_DESC));

    vertex_buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    vertex_buffer_desc.ByteWidth = 256 * 32 * 3 * sizeof(float); // Same as buf_vbo size in gfx_pc
    vertex_buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vertex_buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    vertex_buffer_desc.MiscFlags = 0;

    ThrowIfFailed(mDevice->CreateBuffer(&vertex_buffer_desc, nullptr, mVertexBuffer.GetAddressOf()),
                  mWindowBackend->GetWindowHandle(), "Failed to create vertex buffer.");

    // Create per-frame constant buffer

    D3D11_BUFFER_DESC constant_buffer_desc;
    ZeroMemory(&constant_buffer_desc, sizeof(D3D11_BUFFER_DESC));

    constant_buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    constant_buffer_desc.ByteWidth = sizeof(PerFrameCB);
    constant_buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constant_buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    constant_buffer_desc.MiscFlags = 0;

    ThrowIfFailed(mDevice->CreateBuffer(&constant_buffer_desc, nullptr, mPerFrameCb.GetAddressOf()),
                  mWindowBackend->GetWindowHandle(), "Failed to create per-frame constant buffer.");

    // Create per-draw constant buffer

    constant_buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    constant_buffer_desc.ByteWidth = sizeof(PerDrawCB);
    constant_buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constant_buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    constant_buffer_desc.MiscFlags = 0;

    ThrowIfFailed(mDevice->CreateBuffer(&constant_buffer_desc, nullptr, mPerDrawCb.GetAddressOf()),
                  mWindowBackend->GetWindowHandle(), "Failed to create per-draw constant buffer.");

    // Create per-prim-depth constant buffer (G_ZS_PRIM), uploaded only when mPrimDepthDirty

    constant_buffer_desc.ByteWidth = sizeof(PerPrimDepthCB);
    ThrowIfFailed(mDevice->CreateBuffer(&constant_buffer_desc, nullptr, mPerPrimDepthCb.GetAddressOf()),
                  mWindowBackend->GetWindowHandle(), "Failed to create per-prim-depth constant buffer.");

    constant_buffer_desc.ByteWidth = sizeof(StaticMeshConstants);
    ThrowIfFailed(mDevice->CreateBuffer(&constant_buffer_desc, nullptr, mStaticMeshCb.GetAddressOf()),
                  mWindowBackend->GetWindowHandle(), "Failed to create static mesh constant buffer.");

    // Create compute shader that can be used to retrieve depth buffer values

    const char* shader_source = R"(
sampler my_sampler : register(s0);
Texture2D<float> tex : register(t0);
StructuredBuffer<int2> coord : register(t1);
RWStructuredBuffer<float> output : register(u0);

[numthreads(1, 1, 1)]
void CSMain(uint3 DTid : SV_DispatchThreadID) {
    output[DTid.x] = tex.Load(int3(coord[DTid.x], 0));
}
)";

    const char* shader_source_msaa = R"(
sampler my_sampler : register(s0);
Texture2DMS<float, 2> tex : register(t0);
StructuredBuffer<int2> coord : register(t1);
RWStructuredBuffer<float> output : register(u0);

[numthreads(1, 1, 1)]
void CSMain(uint3 DTid : SV_DispatchThreadID) {
    output[DTid.x] = tex.Load(coord[DTid.x], 0);
}
)";

#if DEBUG_D3D
    UINT compile_flags = D3DCOMPILE_DEBUG;
#else
    UINT compile_flags = D3DCOMPILE_OPTIMIZATION_LEVEL2;
#endif

    ComPtr<ID3DBlob> cs, error_blob;
    HRESULT hr;

    hr = mD3dCompile(shader_source, strlen(shader_source), nullptr, nullptr, nullptr, "CSMain", "cs_4_0", compile_flags,
                     0, cs.GetAddressOf(), error_blob.GetAddressOf());

    if (FAILED(hr)) {
        char* err = (char*)error_blob->GetBufferPointer();
        MessageBoxA(mWindowBackend->GetWindowHandle(), err, "Error", MB_OK | MB_ICONERROR);
        throw Ship::HResultException(hr, "Compute shader compilation failed");
    }

    ThrowIfFailed(mDevice->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr,
                                               mComputeShader.GetAddressOf()));

    hr = mD3dCompile(shader_source_msaa, strlen(shader_source_msaa), nullptr, nullptr, nullptr, "CSMain", "cs_4_1",
                     compile_flags, 0, mComputeShaderMsaaBlob.GetAddressOf(), error_blob.ReleaseAndGetAddressOf());

    if (FAILED(hr)) {
        char* err = (char*)error_blob->GetBufferPointer();
        MessageBoxA(mWindowBackend->GetWindowHandle(), err, "Error", MB_OK | MB_ICONERROR);
        throw Ship::HResultException(hr, "MSAA compute shader compilation failed");
    }

    // Create ImGui

    Fast::GuiWindowInitData window_impl;
    window_impl.Dx11 = { mWindowBackend->GetWindowHandle(), mContext.Get(), mDevice.Get() };
    window_impl.Backend = WindowBackend::FAST3D_DXGI_DX11;
    std::dynamic_pointer_cast<Fast::Fast3dGui>(Ship::Context::GetRawInstance()->GetWindow()->GetGui())
        ->Init(window_impl);
}

int GfxRenderingAPIDX11::GetMaxTextureSize() {
    return D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
}

const char* GfxRenderingAPIDX11::GetName() {
    return "DirectX 11";
}

struct GfxClipParameters GfxRenderingAPIDX11::GetClipParameters() {
    return { true, false };
}

void GfxRenderingAPIDX11::UnloadShader(struct ShaderProgram* old_prg) {
}

void GfxRenderingAPIDX11::LoadShader(struct ShaderProgram* new_prg) {
    mShaderProgram = (struct ShaderProgramD3D11*)new_prg;
}

void GfxRenderingAPIDX11::ClearShaderCache() {
    if (mIceMirror != nullptr) {
        mIceMirror->Forget();
    }
    if (mGrass != nullptr) {
        mGrass->Forget();
    }
    mShaderProgramPool.clear();
}

struct ShaderProgram* GfxRenderingAPIDX11::CreateAndLoadNewShader(uint64_t shader_id0, uint64_t shader_id1) {
    CCFeatures cc_features;
    gfx_cc_get_features(shader_id0, shader_id1, &cc_features);

    size_t numFloats;
    const std::string source = gfx_direct3d_common_build_shader(numFloats, cc_features, false,
                                                                mCurrentFilterMode == FILTER_THREE_POINT, mSrgbMode);

    ComPtr<ID3DBlob> vs, ps;
    try {
        vs = CompileShader(source, "VSMain", "vs_4_0");
        ps = CompileShader(source, "PSMain", "ps_4_0");
    } catch (const std::exception& e) {
        MessageBoxA(mWindowBackend->GetWindowHandle(), e.what(), "Error", MB_OK | MB_ICONERROR);
        throw;
    }

    struct ShaderProgramD3D11* prg = &mShaderProgramPool[std::make_pair(shader_id0, shader_id1)];

    ThrowIfFailed(mDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                              prg->vertex_shader.GetAddressOf()));
    ThrowIfFailed(mDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr,
                                             prg->pixel_shader.GetAddressOf()));

    // Input Layout

    D3D11_INPUT_ELEMENT_DESC ied[16];
    uint8_t ied_index = 0;
    ied[ied_index++] = {
        "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0
    };
    for (UINT i = 0; i < 2; i++) {
        if (cc_features.usedTextures[i]) {
            ied[ied_index++] = {
                "TEXCOORD", i, DXGI_FORMAT_R32G32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0
            };
            if (cc_features.clamp[i][0]) {
                ied[ied_index++] = { "TEXCLAMPS",
                                     i,
                                     DXGI_FORMAT_R32_FLOAT,
                                     0,
                                     D3D11_APPEND_ALIGNED_ELEMENT,
                                     D3D11_INPUT_PER_VERTEX_DATA,
                                     0 };
            }
            if (cc_features.clamp[i][1]) {
                ied[ied_index++] = { "TEXCLAMPT",
                                     i,
                                     DXGI_FORMAT_R32_FLOAT,
                                     0,
                                     D3D11_APPEND_ALIGNED_ELEMENT,
                                     D3D11_INPUT_PER_VERTEX_DATA,
                                     0 };
            }
        }
    }
    if (cc_features.opt_fog) {
        ied[ied_index++] = {
            "FOG", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0
        };
    }
    if (cc_features.opt_grayscale) {
        ied[ied_index++] = { "GRAYSCALE",
                             0,
                             DXGI_FORMAT_R32G32B32A32_FLOAT,
                             0,
                             D3D11_APPEND_ALIGNED_ELEMENT,
                             D3D11_INPUT_PER_VERTEX_DATA,
                             0 };
    }
    for (unsigned int i = 0; i < cc_features.numInputs; i++) {
        DXGI_FORMAT format = cc_features.opt_alpha ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32_FLOAT;
        ied[ied_index++] = { "INPUT", i, format, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    }

    ThrowIfFailed(mDevice->CreateInputLayout(ied, ied_index, vs->GetBufferPointer(), vs->GetBufferSize(),
                                             prg->input_layout.GetAddressOf()));
    prg->inputs.assign(ied, ied + ied_index);

    // Blend state

    D3D11_BLEND_DESC blend_desc;
    ZeroMemory(&blend_desc, sizeof(D3D11_BLEND_DESC));

    if (cc_features.opt_alpha) {
        blend_desc.RenderTarget[0].BlendEnable = true;
        blend_desc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blend_desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blend_desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blend_desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
        blend_desc.RenderTarget[0].DestBlendAlpha =
            D3D11_BLEND_ONE; // We initially clear alpha to 1.0f and want to keep it at 1.0f
        blend_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    } else {
        blend_desc.RenderTarget[0].BlendEnable = false;
        blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    }

    ThrowIfFailed(mDevice->CreateBlendState(&blend_desc, prg->blend_state.GetAddressOf()));

    // Save some values

    prg->shader_id0 = shader_id0;
    prg->shader_id1 = shader_id1;
    prg->numInputs = cc_features.numInputs;
    prg->numFloats = numFloats;
    prg->usedTextures[0] = cc_features.usedTextures[0];
    prg->usedTextures[1] = cc_features.usedTextures[1];
    prg->usedTextures[2] = cc_features.used_masks[0];
    prg->usedTextures[3] = cc_features.used_masks[1];
    prg->usedTextures[4] = cc_features.used_blend[0];
    prg->usedTextures[5] = cc_features.used_blend[1];

    return (struct ShaderProgram*)(mShaderProgram = prg);
}

struct ShaderProgram* GfxRenderingAPIDX11::LookupShader(uint64_t shader_id0, uint64_t shader_id1) {
    auto it = mShaderProgramPool.find(std::make_pair(shader_id0, shader_id1));
    return it == mShaderProgramPool.end() ? nullptr : (struct ShaderProgram*)&it->second;
}

void GfxRenderingAPIDX11::ShaderGetInfo(struct ShaderProgram* prg, uint8_t* numInputs, bool usedTextures[2]) {
    struct ShaderProgramD3D11* p = (struct ShaderProgramD3D11*)prg;

    *numInputs = p->numInputs;
    usedTextures[0] = p->usedTextures[0];
    usedTextures[1] = p->usedTextures[1];
}

uint32_t GfxRenderingAPIDX11::NewTexture() {
    mTextures.resize(mTextures.size() + 1);
    return (uint32_t)(mTextures.size() - 1);
}

void GfxRenderingAPIDX11::DeleteTexture(uint32_t texID) {
    // glDeleteTextures(1, &texID);
}

void GfxRenderingAPIDX11::SelectTexture(int tile, uint32_t texture_id) {
    mCurrentTile = tile;
    mCurrentTextureIds[tile] = texture_id;
}

static D3D11_TEXTURE_ADDRESS_MODE gfx_cm_to_d3d11(uint32_t val) {
    // TODO: handle G_TX_MIRROR | G_TX_CLAMP
    if (val & G_TX_CLAMP) {
        return D3D11_TEXTURE_ADDRESS_CLAMP;
    }
    return (val & G_TX_MIRROR) ? D3D11_TEXTURE_ADDRESS_MIRROR : D3D11_TEXTURE_ADDRESS_WRAP;
}

void GfxRenderingAPIDX11::UploadTexture(const uint8_t* rgba32_buf, uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return;
    }

    // Create texture

    TextureData* texture_data = &mTextures[mCurrentTextureIds[mCurrentTile]];
    texture_data->width = width;
    texture_data->height = height;

    // A shadow map drawn with the texture's old picture has to be drawn again
    const auto forget = [this](DrawnShadowMap& drawn) {
        if (std::any_of(drawn.casters.begin(), drawn.casters.end(), [this](const ShadowCaster& caster) {
                return caster.texture == (int64_t)mCurrentTextureIds[mCurrentTile];
            })) {
            drawn = {};
        }
    };
    std::for_each(std::begin(mShadows.drawn), std::end(mShadows.drawn), forget);
    std::for_each(std::begin(mPointShadows.drawn), std::end(mPointShadows.drawn), forget);

    D3D11_TEXTURE2D_DESC texture_desc;
    ZeroMemory(&texture_desc, sizeof(D3D11_TEXTURE2D_DESC));

    texture_desc.Width = width;
    texture_desc.Height = height;
    texture_desc.Usage = D3D11_USAGE_IMMUTABLE;
    texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.CPUAccessFlags = 0;
    texture_desc.MiscFlags = 0; // D3D11_RESOURCE_MISC_GENERATE_MIPS ?
    texture_desc.ArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.SampleDesc.Quality = 0;

    D3D11_SUBRESOURCE_DATA resource_data;
    resource_data.pSysMem = rgba32_buf;
    resource_data.SysMemPitch = width * 4;
    resource_data.SysMemSlicePitch = resource_data.SysMemPitch * height;

    ThrowIfFailed(
        mDevice->CreateTexture2D(&texture_desc, &resource_data, texture_data->texture.ReleaseAndGetAddressOf()));

    // Create shader resource view from texture

    ThrowIfFailed(mDevice->CreateShaderResourceView(texture_data->texture.Get(), nullptr,
                                                    texture_data->resource_view.ReleaseAndGetAddressOf()));
}

void GfxRenderingAPIDX11::SetSamplerParameters(int tile, bool linear_filter, uint32_t cms, uint32_t cmt) {
    D3D11_SAMPLER_DESC sampler_desc;
    ZeroMemory(&sampler_desc, sizeof(D3D11_SAMPLER_DESC));

    sampler_desc.Filter = linear_filter && mCurrentFilterMode == FILTER_LINEAR ? D3D11_FILTER_MIN_MAG_MIP_LINEAR
                                                                               : D3D11_FILTER_MIN_MAG_MIP_POINT;

    sampler_desc.AddressU = gfx_cm_to_d3d11(cms);
    sampler_desc.AddressV = gfx_cm_to_d3d11(cmt);
    sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampler_desc.MinLOD = 0;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;

    TextureData* texture_data = &mTextures[mCurrentTextureIds[tile]];
    texture_data->linear_filtering = linear_filter;

    // This function is called twice per texture, the first one only to set default values.
    // Maybe that could be skipped? Anyway, make sure to release the first default sampler
    // state before setting the actual one.
    texture_data->sampler_state.Reset();

    ThrowIfFailed(mDevice->CreateSamplerState(&sampler_desc, texture_data->sampler_state.GetAddressOf()));
}

void GfxRenderingAPIDX11::SetDepthTestAndMask(bool depth_test, bool depth_mask) {
    mCurrentDepthTest = depth_test;
    mCurrentDepthMask = depth_mask;
}

void GfxRenderingAPIDX11::SetCurrentPrimDepth(float depth) {
    if (depth != mCurrentPrimDepth) {
        mCurrentPrimDepth = depth;
        mPrimDepthDirty = true;
    }
}

void GfxRenderingAPIDX11::SetZmodeDecal(bool zmode_decal) {
    mCurrentZmodeDecal = zmode_decal;
}

void GfxRenderingAPIDX11::SetViewport(int x, int y, int width, int height) {
    mViewport.TopLeftX = x;
    mViewport.TopLeftY = mRenderTargetHeight - y - height;
    mViewport.Width = width;
    mViewport.Height = height;
    mViewport.MinDepth = 0.0f;
    mViewport.MaxDepth = 1.0f;

    mContext->RSSetViewports(1, &mViewport);
}

void GfxRenderingAPIDX11::SetScissor(int x, int y, int width, int height) {
    mScissor.left = x;
    mScissor.top = mRenderTargetHeight - y - height;
    mScissor.right = x + width;
    mScissor.bottom = mRenderTargetHeight - y;

    mContext->RSSetScissorRects(1, &mScissor);
}

void GfxRenderingAPIDX11::SetUseAlpha(bool use_alpha) {
    // Already part of the pipeline state from shader info
}

float GfxRenderingAPIDX11::DecalDepthBias() const {
    // SSDB = SlopeScaledDepthBias 120 leads to -2 at 240p which is the same as N64 mode which has very little
    // fighting
    const int n64modeFactor = 120;
    const int noVanishFactor = 100;
    switch (Ship::Context::GetRawInstance()->GetConsoleVariables()->GetInteger(CVAR_Z_FIGHTING_MODE, 0)) {
        case 1: // scaled z-fighting (N64 mode like)
            return -1.0f * (float)mRenderTargetHeight / n64modeFactor;
        case 2: // no vanishing paths
            return -1.0f * (float)mRenderTargetHeight / noVanishFactor;
        case 0: // disabled
        default:
            return -2.0f;
    }
}

void GfxRenderingAPIDX11::ApplyDrawState() {

    // The depth function depends on the decal mode too
    if (mLastDepthTest != mCurrentDepthTest || mLastDepthMask != mCurrentDepthMask ||
        mLastZmodeDecal != mCurrentZmodeDecal) {
        mLastDepthTest = mCurrentDepthTest;
        mLastDepthMask = mCurrentDepthMask;

        mDepthStencilState.Reset();

        D3D11_DEPTH_STENCIL_DESC depth_stencil_desc;
        ZeroMemory(&depth_stencil_desc, sizeof(D3D11_DEPTH_STENCIL_DESC));

        depth_stencil_desc.DepthEnable = mCurrentDepthTest || mCurrentDepthMask;
        depth_stencil_desc.DepthWriteMask =
            mCurrentDepthMask ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        depth_stencil_desc.DepthFunc = mCurrentDepthTest
                                           ? (mCurrentZmodeDecal ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_LESS)
                                           : D3D11_COMPARISON_ALWAYS;
        depth_stencil_desc.StencilEnable = false;

        ThrowIfFailed(mDevice->CreateDepthStencilState(&depth_stencil_desc, mDepthStencilState.GetAddressOf()));
        mContext->OMSetDepthStencilState(mDepthStencilState.Get(), 0);
    }

    if (mLastZmodeDecal != mCurrentZmodeDecal) {
        mLastZmodeDecal = mCurrentZmodeDecal;

        mRasterizerState.Reset();
        mCulledRasterizerStates[0].Reset();
        mCulledRasterizerStates[1].Reset();

        D3D11_RASTERIZER_DESC rasterizer_desc;
        ZeroMemory(&rasterizer_desc, sizeof(D3D11_RASTERIZER_DESC));

        rasterizer_desc.FillMode = D3D11_FILL_SOLID;
        rasterizer_desc.CullMode = D3D11_CULL_NONE;
        rasterizer_desc.FrontCounterClockwise = true;
        rasterizer_desc.DepthBias = 0;
        rasterizer_desc.SlopeScaledDepthBias = mCurrentZmodeDecal ? DecalDepthBias() : 0.0f;
        rasterizer_desc.DepthBiasClamp = 0.0f;
        rasterizer_desc.DepthClipEnable = false;
        rasterizer_desc.ScissorEnable = true;
        rasterizer_desc.MultisampleEnable = false;
        rasterizer_desc.AntialiasedLineEnable = false;

        ThrowIfFailed(mDevice->CreateRasterizerState(&rasterizer_desc, mRasterizerState.GetAddressOf()));
        mContext->RSSetState(mRasterizerState.Get());
        mLastCull = StaticMeshCull::None;
    }

    bool textures_changed = false;

    for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
        if (mShaderProgram->usedTextures[i]) {
            // mTextures is append-only (NewTexture just resizes +1, DeleteTexture is a no-op),
            // so this is really just catching stale IDs left over from before we zero-initialized
            // mCurrentTextureIds. No entries are ever removed, so gaps aren't a concern.
            if (mCurrentTextureIds[i] >= mTextures.size()) {
                continue;
            }
            if (mLastResourceViews[i].Get() != mTextures[mCurrentTextureIds[i]].resource_view.Get()) {
                mLastResourceViews[i] = mTextures[mCurrentTextureIds[i]].resource_view.Get();
                mContext->PSSetShaderResources(i, 1, mTextures[mCurrentTextureIds[i]].resource_view.GetAddressOf());

                if (mCurrentFilterMode == FILTER_THREE_POINT) {
                    mPerDrawCbData.mTextures[i].width = mTextures[mCurrentTextureIds[i]].width;
                    mPerDrawCbData.mTextures[i].height = mTextures[mCurrentTextureIds[i]].height;
                    mPerDrawCbData.mTextures[i].linear_filtering = mTextures[mCurrentTextureIds[i]].linear_filtering;
                    textures_changed = true;
                }

                if (mLastSamplerStates[i].Get() != mTextures[mCurrentTextureIds[i]].sampler_state.Get()) {
                    mLastSamplerStates[i] = mTextures[mCurrentTextureIds[i]].sampler_state.Get();
                }
            }
            mContext->PSSetSamplers(i, 1, mTextures[mCurrentTextureIds[i]].sampler_state.GetAddressOf());
        }
    }

    // Set per-draw constant buffer
    if (textures_changed) {
        D3D11_MAPPED_SUBRESOURCE ms;
        ZeroMemory(&ms, sizeof(D3D11_MAPPED_SUBRESOURCE));
        mContext->Map(mPerDrawCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
        memcpy(ms.pData, &mPerDrawCbData, sizeof(PerDrawCB));
        mContext->Unmap(mPerDrawCb.Get(), 0);
    }

    // G_ZS_PRIM: upload prim_depth cbuffer when it changed
    if (mPrimDepthDirty) {
        mPerPrimDepthCbData.prim_depth = mCurrentPrimDepth;
        D3D11_MAPPED_SUBRESOURCE ms;
        ZeroMemory(&ms, sizeof(D3D11_MAPPED_SUBRESOURCE));
        mContext->Map(mPerPrimDepthCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
        memcpy(ms.pData, &mPerPrimDepthCbData, sizeof(PerPrimDepthCB));
        mContext->Unmap(mPerPrimDepthCb.Get(), 0);
        mPrimDepthDirty = false;
    }
}

void GfxRenderingAPIDX11::ApplyBlendState() {
    ID3D11BlendState* state = mShaderProgram->blend_state.Get();
    if (mAddsLight) {
        if (mAddingBlendState == nullptr) {
            D3D11_BLEND_DESC desc = {};
            desc.RenderTarget[0].BlendEnable = true;
            desc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
            desc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
            desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; // It stays 1, as everywhere
            desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
            desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            ThrowIfFailed(mDevice->CreateBlendState(&desc, mAddingBlendState.GetAddressOf()));
        }
        state = mAddingBlendState.Get();
    }
    if (mLastBlendState.Get() != state) {
        mLastBlendState = state;
        mContext->OMSetBlendState(state, 0, 0xFFFFFFFF);
    }
}

void GfxRenderingAPIDX11::DrawTriangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris) {
    ApplyDrawState();
    ApplyBlendState(); // The same shader can cover, or add light

    // Set vertex buffer data

    const auto next = std::exchange(mMirrorNext, {});
    IceMirrorD3D11::Place place = { { mVertexBuffer.Get() }, {} };
    const bool mirrored =
        next.on && mIceMirror->KeepTriangles({ ShaderProgramD3D11::TRIANGLES, mShaderProgram->pixel_shader.Get(),
                                               mShaderProgram->input_layout.Get() },
                                             next.cull, next.sky, buf_vbo, buf_vbo_num_tris, nullptr, place);
    if (!mirrored) {
        UploadBuffer(mVertexBuffer.Get(), buf_vbo, buf_vbo_len * sizeof(float));
    }

    uint32_t stride = mShaderProgram->numFloats * sizeof(float);

    if (mirrored || mLastVertexBufferStride != stride) {
        mLastVertexBufferStride = mirrored ? 0 : stride;
        mContext->IASetVertexBuffers(0, 1, place.buffers, &stride, place.offsets);
    }

    if (mLastShaderProgram != mShaderProgram) {
        mLastShaderProgram = mShaderProgram;
        mContext->IASetInputLayout(mShaderProgram->input_layout.Get());
        mContext->VSSetShader(mShaderProgram->vertex_shader.Get(), 0, 0);
        mContext->PSSetShader(mShaderProgram->pixel_shader.Get(), 0, 0);
    }

    if (mLastPrimitaveTopology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        mContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    SetCull(next.on ? next.cull : StaticMeshCull::None);
    const bool varied = StartVaried(0);
    mContext->Draw(buf_vbo_num_tris * 3, 0);
    if (varied) {
        EndVaried();
    }
}

// For the next draw, until SetCull(StaticMeshCull::None) or ApplyDrawState with another state
void GfxRenderingAPIDX11::SetCull(StaticMeshCull cull) {
    if (cull == mLastCull) {
        return;
    }
    mLastCull = cull;
    if (cull == StaticMeshCull::None) {
        mContext->RSSetState(mRasterizerState.Get());
        return;
    }
    // The current rasterizer state with culling added. Made again after ApplyDrawState has replaced that state.
    auto& state = mCulledRasterizerStates[cull == StaticMeshCull::Back ? 1 : 0];
    if (state == nullptr) {
        D3D11_RASTERIZER_DESC desc;
        mRasterizerState->GetDesc(&desc);
        desc.CullMode = cull == StaticMeshCull::Back ? D3D11_CULL_BACK : D3D11_CULL_FRONT;
        ThrowIfFailed(mDevice->CreateRasterizerState(&desc, state.GetAddressOf()));
    }
    mContext->RSSetState(state.Get());
}

// VSStatic is compiled for shader model 4.0, which needs feature level 10.0.
bool GfxRenderingAPIDX11::SupportsStaticMeshes() {
    return mFeatureLevel >= D3D_FEATURE_LEVEL_10_0;
}

uint32_t GfxRenderingAPIDX11::CreateStaticMesh(const StaticMeshVertex* vertices, size_t numVertices,
                                               const uint32_t* indices, size_t numIndices) {
    StaticMeshD3D11 mesh;
    mesh.num_indices = (UINT)numIndices;

    // Immutable: the contents are given once and never change, which lets the driver keep them in video memory.
    const auto create = [this](const void* data, size_t size, UINT bind_flags, ID3D11Buffer** buffer) {
        D3D11_BUFFER_DESC desc;
        ZeroMemory(&desc, sizeof(D3D11_BUFFER_DESC));
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.ByteWidth = (UINT)size;
        desc.BindFlags = bind_flags;
        D3D11_SUBRESOURCE_DATA contents;
        ZeroMemory(&contents, sizeof(D3D11_SUBRESOURCE_DATA));
        contents.pSysMem = data;
        ThrowIfFailed(mDevice->CreateBuffer(&desc, &contents, buffer));
    };
    create(vertices, numVertices * sizeof(StaticMeshVertex), D3D11_BIND_VERTEX_BUFFER,
           mesh.vertex_buffer.GetAddressOf());
    create(indices, numIndices * sizeof(uint32_t), D3D11_BIND_INDEX_BUFFER, mesh.index_buffer.GetAddressOf());

    for (size_t first = 0; first < numIndices; first += StaticMeshD3D11::CHUNK_INDICES) {
        StaticMeshD3D11::Chunk& chunk = mesh.chunks.emplace_back();
        const uint32_t* begin = indices + first;
        const uint32_t* end = begin + std::min((size_t)StaticMeshD3D11::CHUNK_INDICES, numIndices - first);
        for (int i = 0; i < 3; i++) {
            const auto [lo, hi] = std::minmax_element(
                begin, end, [&](uint32_t a, uint32_t b) { return vertices[a].pos[i] < vertices[b].pos[i]; });
            chunk.center[i] = (vertices[*lo].pos[i] + vertices[*hi].pos[i]) / 2.0f;
            chunk.half[i] = (vertices[*hi].pos[i] - vertices[*lo].pos[i]) / 2.0f;
        }
    }

    const uint32_t id = mNextStaticMesh++;
    mStaticMeshes[id] = mesh;
    return id;
}

void GfxRenderingAPIDX11::DeleteStaticMesh(uint32_t id) {
    if (mGrass != nullptr) {
        mGrass->DropGround(id);
    }
    mStaticMeshes.erase(id);
}

CompiledShaderFile::Key CompiledShaderFile::MakeKey(const std::string& source, const char* entry, const char* target) {
    const std::string all = std::string(DEBUG_D3D ? "debug " : "") + entry + " " + target + " " + source;
    // Two different hashes, so that no two shaders get the same key by accident
    uint64_t fnv = 0xCBF29CE484222325ull;
    for (const char c : all) {
        fnv = (fnv ^ (uint8_t)c) * 0x100000001B3ull;
    }
    return { crc64(all.data(), all.size()), fnv };
}

// Before every shader in the file
struct CompiledShaderHeader {
    CompiledShaderFile::Key key;
    uint64_t check; // hash of the shader
    uint64_t size;
};

void CompiledShaderFile::Open(const std::string& path) {
    constexpr uint64_t MAX_FILE_SIZE = 64 << 20; // those of older versions of the game stay in it as well
    std::error_code error;
    uint64_t good = 0;
    const uint64_t size = std::filesystem::file_size(path, error);
    if (!error && size <= MAX_FILE_SIZE) {
        std::ifstream file(path, std::ios::binary);
        CompiledShaderHeader header;
        while (file.read((char*)&header, sizeof(header)) && header.size <= size - good) {
            std::vector<char> code(header.size);
            if (!file.read(code.data(), code.size()) || crc64(code.data(), code.size()) != header.check) {
                break;
            }
            mShaders[header.key] = std::move(code);
            good += sizeof(header) + header.size;
        }
    }
    if (!error && good < size) {
        std::filesystem::resize_file(path, good, error); // the game was stopped while it wrote the last one
    }
    mFile.open(path, std::ios::binary | std::ios::app);
    SPDLOG_INFO("{} compiled shaders from earlier runs in {}", mShaders.size(), path);
}

std::vector<char> CompiledShaderFile::Find(const Key& key) {
    const std::lock_guard lock(mMutex);
    const auto it = mShaders.find(key);
    return it != mShaders.end() ? it->second : std::vector<char>();
}

void CompiledShaderFile::Add(const Key& key, const void* code, size_t size) {
    const char* begin = (const char*)code;
    const CompiledShaderHeader header = { key, crc64(code, size), size };
    const std::lock_guard lock(mMutex);
    if (mShaders.try_emplace(key, begin, begin + size).second) {
        mFile.write((const char*)&header, sizeof(header));
        mFile.write(begin, size);
        mFile.flush();
    }
}

ComPtr<ID3DBlob> GfxRenderingAPIDX11::CompileShader(const std::string& source, const char* entry, const char* target) {
    ComPtr<ID3DBlob> blob, error_blob;
    const CompiledShaderFile::Key key = CompiledShaderFile::MakeKey(source, entry, target);
    const std::vector<char> compiled = mCompiledShaders.Find(key);
    if (!compiled.empty() && SUCCEEDED(mD3dCreateBlob(compiled.size(), blob.GetAddressOf()))) {
        memcpy(blob->GetBufferPointer(), compiled.data(), compiled.size());
        return blob;
    }
    HRESULT hr = mD3dCompile(source.data(), source.size(), nullptr, nullptr, nullptr, entry, target,
                             DEBUG_D3D ? D3DCOMPILE_DEBUG : D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, blob.GetAddressOf(),
                             error_blob.GetAddressOf());
    if (FAILED(hr)) {
        const char* error = error_blob != nullptr ? (const char*)error_blob->GetBufferPointer() : "";
        throw Ship::HResultException(hr, std::string("Compiling ") + entry + " failed: " + error);
    }
    mCompiledShaders.Add(key, blob->GetBufferPointer(), blob->GetBufferSize());
    return blob;
}

// Any thread may do this, but only one for the same shaders.
void GfxRenderingAPIDX11::CompileExtraShaders(ExtraShadersD3D11& shaders, int kind) {
    auto expected = ExtraShadersD3D11::Waiting;
    if (!shaders.state.compare_exchange_strong(expected, ExtraShadersD3D11::Compiling)) {
        return;
    }
    auto result = ExtraShadersD3D11::Ready;
    // 4.0 only allows 16 values for each corner. Some materials have more, together with those for the light. And it
    // can't compare with one of several shadow maps.
    const bool newer = mFeatureLevel >= D3D_FEATURE_LEVEL_10_1;
    const char* vertex_version = newer ? "vs_4_1" : "vs_4_0";
    const char* pixel_version = newer ? "ps_4_1" : "ps_4_0";
    try {
        if (kind == ShaderProgramD3D11::GROUND) {
            shaders.vertex_code = CompileShader(shaders.source, "VSGround", "vs_4_1");
            ThrowIfFailed(mDevice->CreateVertexShader(shaders.vertex_code->GetBufferPointer(),
                                                      shaders.vertex_code->GetBufferSize(), nullptr,
                                                      shaders.vertex.GetAddressOf()));
            const ComPtr<ID3DBlob> code = CompileShader(shaders.source, "PSGround", "ps_4_0");
            ThrowIfFailed(mDevice->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                     shaders.pixel.GetAddressOf()));
            shaders.state = result;
            shaders.state.notify_all();
            return;
        }
        if ((kind & ShaderProgramD3D11::WATER) != 0) {
            const ComPtr<ID3DBlob> code = CompileShader(shaders.source, "PSMain", pixel_version);
            ThrowIfFailed(mDevice->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                     shaders.pixel.GetAddressOf()));
            shaders.state = result;
            shaders.state.notify_all();
            return;
        }
        const char* entry = (kind & ShaderProgramD3D11::TRIANGLES) != 0 ? "VSMain" : "VSStatic";
        shaders.vertex_code = CompileShader(shaders.source, entry, vertex_version);
        ThrowIfFailed(mDevice->CreateVertexShader(shaders.vertex_code->GetBufferPointer(),
                                                  shaders.vertex_code->GetBufferSize(), nullptr,
                                                  shaders.vertex.GetAddressOf()));
        if (kind != 0 && (kind & ShaderProgramD3D11::MIRROR) == 0) {
            const ComPtr<ID3DBlob> pixel_code = CompileShader(shaders.source, "PSMain", pixel_version);
            ThrowIfFailed(mDevice->CreatePixelShader(pixel_code->GetBufferPointer(), pixel_code->GetBufferSize(),
                                                     nullptr, shaders.pixel.GetAddressOf()));
        }
    } catch (const std::exception& e) {
        SPDLOG_ERROR("Shaders of kind {} can't be used: {}", kind, e.what());
        result = ExtraShadersD3D11::Failed;
    }
    shaders.state = result;
    shaders.state.notify_all();
}

// Returns nullptr while they are being compiled, except with When::Now.
const ExtraShadersD3D11* GfxRenderingAPIDX11::GetExtraShaders(ShaderProgramD3D11* prg, int kind, When when) {
    std::shared_ptr<ExtraShadersD3D11>& shaders = prg->extra_shaders[kind];
    if (shaders != nullptr && shaders->state == ExtraShadersD3D11::Ready) {
        return shaders.get();
    }
    const bool first = shaders == nullptr;
    std::optional<FirstTimeWorkTimer> timer;
    if (first || when == When::Now) {
        timer.emplace(gFirstTimeWorks.shaders);
    }
    if (first) {
        shaders = std::make_shared<ExtraShadersD3D11>();
        const bool ground = kind == ShaderProgramD3D11::GROUND;
        CCFeatures cc_features;
        gfx_cc_get_features(prg->shader_id0, prg->shader_id1, &cc_features);
        size_t numFloats;
        shaders->source = gfx_direct3d_common_build_shader(
            numFloats, cc_features, false, mCurrentFilterMode == FILTER_THREE_POINT, mSrgbMode && !ground,
            (kind & ShaderProgramD3D11::SUN) != 0, (kind & ShaderProgramD3D11::POINTS) != 0,
            (kind & ShaderProgramD3D11::WATER) != 0 && !ground);
        if (ground) {
            shaders->source = GrassD3D11::GroundShaders(std::move(shaders->source));
        } else if ((kind & ShaderProgramD3D11::MIRROR) != 0) {
            shaders->source = IceMirrorD3D11::MirrorVertexShaders(std::move(shaders->source));
        }
    }
    if (when == When::Now) {
        CompileExtraShaders(*shaders, kind);
        shaders->state.wait(ExtraShadersD3D11::Compiling); // another thread may have been faster
    } else if (first || (when == When::Soon && !shaders->urgent)) {
        shaders->urgent = when == When::Soon;
        mShaderWorkers.Add([this, shaders, kind]() { CompileExtraShaders(*shaders, kind); }, shaders->urgent);
    }
    return shaders->state == ExtraShadersD3D11::Ready ? shaders.get() : nullptr;
}

// The same for all static meshes that are drawn with this program. shaders: any of its shaders for them
ID3D11InputLayout* GfxRenderingAPIDX11::GetStaticInputLayout(ShaderProgramD3D11* prg,
                                                             const ExtraShadersD3D11& shaders) {
    if (prg->static_input_layout == nullptr) {
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(StaticMeshVertex, pos),
              D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(StaticMeshVertex, uv), D3D11_INPUT_PER_VERTEX_DATA,
              0 },
            { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(StaticMeshVertex, color), D3D11_INPUT_PER_VERTEX_DATA,
              0 },
            { "NORMAL", 0, DXGI_FORMAT_R8G8B8A8_SNORM, 0, offsetof(StaticMeshVertex, normal),
              D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        ThrowIfFailed(mDevice->CreateInputLayout(layout, ARRAYSIZE(layout), shaders.vertex_code->GetBufferPointer(),
                                                 shaders.vertex_code->GetBufferSize(),
                                                 prg->static_input_layout.GetAddressOf()));
    }
    return prg->static_input_layout.Get();
}

// Those for the kind that is asked for, or for a simpler one until they are ready
const ExtraShadersD3D11* GfxRenderingAPIDX11::GetStaticShaders(ShaderProgramD3D11* prg, int kind) {
    const ExtraShadersD3D11* shaders = nullptr;
    if (kind != 0) {
        shaders = GetExtraShaders(prg, kind, When::Soon);
        for (const int part : { ShaderProgramD3D11::SUN, ShaderProgramD3D11::POINTS }) {
            const auto& simpler = prg->extra_shaders[kind & part];
            if (shaders == nullptr && simpler != nullptr && simpler->state == ExtraShadersD3D11::Ready) {
                shaders = simpler.get();
            }
        }
    }
    if (shaders == nullptr) {
        shaders = GetExtraShaders(prg, 0, When::Now);
        if (shaders == nullptr) {
            throw std::runtime_error("No shaders for a static mesh");
        }
    }
    // Navi or a torch may come close at any time.
    if (prg->extra_shaders[kind | ShaderProgramD3D11::POINTS] == nullptr) {
        GetExtraShaders(prg, kind | ShaderProgramD3D11::POINTS, When::Later);
    }
    GetStaticInputLayout(prg, *shaders);
    return shaders;
}

void GfxRenderingAPIDX11::PrepareStaticMeshShaders(bool sun) {
    const int kind = sun ? ShaderProgramD3D11::SUN : 0;
    for (const int k : { 0, kind, kind | ShaderProgramD3D11::POINTS }) {
        if (mShaderProgram->extra_shaders[k] == nullptr) {
            GetExtraShaders(mShaderProgram, k, When::Later);
        }
    }
}

// Those that are asked for, or simpler ones until they are ready, or nullptr
const ExtraShadersD3D11* GfxRenderingAPIDX11::GetTriangleShaders(ShaderProgramD3D11* prg, bool sun, bool points,
                                                                 ID3D11InputLayout** input_layout) {
    int kind = (sun ? ShaderProgramD3D11::SUN : 0) | (points ? ShaderProgramD3D11::POINTS : 0);
    const ExtraShadersD3D11* shaders = GetExtraShaders(prg, kind | ShaderProgramD3D11::TRIANGLES, When::Soon);
    if (shaders == nullptr && kind == (ShaderProgramD3D11::SUN | ShaderProgramD3D11::POINTS)) {
        kind = ShaderProgramD3D11::SUN;
        shaders = GetExtraShaders(prg, kind | ShaderProgramD3D11::TRIANGLES, When::Soon);
    }
    // It may come close to a torch or Navi at any time.
    if (prg->extra_shaders[kind | ShaderProgramD3D11::POINTS | ShaderProgramD3D11::TRIANGLES] == nullptr) {
        GetExtraShaders(prg, kind | ShaderProgramD3D11::POINTS | ShaderProgramD3D11::TRIANGLES, When::Later);
    }
    if (shaders == nullptr) {
        return nullptr;
    }
    ComPtr<ID3D11InputLayout>& input = prg->triangle_input_layouts[kind];
    if (input == nullptr) {
        std::vector<D3D11_INPUT_ELEMENT_DESC> layout = prg->inputs;
        const auto add = [&layout](const char* name, UINT number) {
            layout.push_back({ name, 0, DXGI_FORMAT_R32G32B32_FLOAT, 1, number * 3 * (UINT)sizeof(float),
                               D3D11_INPUT_PER_VERTEX_DATA, 0 });
        };
        add("WORLDPOS", 0);
        add("SUNLIGHT", 1);
        if ((kind & ShaderProgramD3D11::POINTS) != 0) {
            add("SHADE", 2);
            add("LAMPS", 3);
            add("FACING", 4);
        }
        ThrowIfFailed(mDevice->CreateInputLayout(layout.data(), (UINT)layout.size(),
                                                 shaders->vertex_code->GetBufferPointer(),
                                                 shaders->vertex_code->GetBufferSize(), input.GetAddressOf()));
    }
    *input_layout = input.Get();
    return shaders;
}

static int KindOf(const ShaderProgramD3D11& program, const ExtraShadersD3D11* shaders) {
    int kind = 0;
    while (program.extra_shaders[kind].get() != shaders) {
        kind++;
    }
    return kind;
}

// The body of a character is made of flat triangles, and it has moved since the shadow maps were drawn. So parts of it
// that are close to each other cast no shadows on each other.
constexpr float ACTOR_SHADOW_DISTANCE = 8.0f;
// Navi flies through characters. Her light would jump from one side to the other if its direction were exact so close.
constexpr float ACTOR_LIGHT_DISTANCE = 20.0f;
// The pictures of rooms are dark, so light makes them up to twice as bright. Those of characters are made to be shown
// as they are, and Navi is always near Link.
constexpr float ACTOR_LESS_BRIGHT = 0.8f;

StaticMeshConstants GfxRenderingAPIDX11::ShadowedTriangleConstants(uint8_t shade_inputs, uint32_t lights) {
    StaticMeshConstants constants{};
    for (int i = 0; i < 7; i++) {
        std::fill_n(constants.inputShade[i], 3, shade_inputs >> i & 1 ? 1.0f : 0.0f);
    }
    constants.sunShadows[2] = (float)(lights & 0xFFFF);
    constants.sunShadows[3] = (float)(lights >> 16);
    constants.movingShadows[0] = ACTOR_SHADOW_DISTANCE;
    constants.movingShadows[1] = ACTOR_LIGHT_DISTANCE;
    constants.movingShadows[2] = ACTOR_LESS_BRIGHT;
    return constants;
}

void GfxRenderingAPIDX11::DrawShadowedTriangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris,
                                                const ShadowedTriangles& triangles) {
    ID3D11InputLayout* input_layout = nullptr;
    const ExtraShadersD3D11* shaders =
        GetTriangleShaders(mShaderProgram, triangles.sun, triangles.lights != 0, &input_layout);
    if (shaders == nullptr) {
        DrawTriangles(buf_vbo, buf_vbo_len, buf_vbo_num_tris); // without shadows for now
        return;
    }
    if (mShadowedVertexBuffer == nullptr) {
        D3D11_BUFFER_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = 256 * 3 * ShadowedTriangles::LIT_FLOATS * sizeof(float); // as many as in mVertexBuffer
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ThrowIfFailed(mDevice->CreateBuffer(&desc, nullptr, mShadowedVertexBuffer.GetAddressOf()));
    }

    ApplyDrawState();
    ApplyBlendState();
    const auto next = std::exchange(mMirrorNext, {});
    IceMirrorD3D11::Place place = { { mVertexBuffer.Get(), mShadowedVertexBuffer.Get() }, {} };
    if (!next.on || !mIceMirror->KeepTriangles({ KindOf(*mShaderProgram, shaders), shaders->pixel.Get(), input_layout },
                                               next.cull, next.sky, buf_vbo, buf_vbo_num_tris, &triangles, place)) {
        UploadBuffer(mVertexBuffer.Get(), buf_vbo, buf_vbo_len * sizeof(float));
        UploadBuffer(mShadowedVertexBuffer.Get(), triangles.values,
                     buf_vbo_num_tris * 3 * triangles.floats * sizeof(float));
    }
    const StaticMeshConstants constants = ShadowedTriangleConstants(triangles.shadeInputs, triangles.lights);
    UploadBuffer(mStaticMeshCb.Get(), &constants, sizeof(constants));

    const UINT strides[2] = { mShaderProgram->numFloats * (UINT)sizeof(float),
                              (UINT)(triangles.floats * sizeof(float)) };
    mContext->IASetVertexBuffers(0, 2, place.buffers, strides, place.offsets);
    mContext->IASetInputLayout(input_layout);
    mContext->VSSetShader(shaders->vertex.Get(), 0, 0);
    mContext->PSSetShader(shaders->pixel.Get(), 0, 0);
    if (mLastPrimitaveTopology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        mContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }
    SetCull(next.on ? next.cull : StaticMeshCull::None);
    const bool varied = StartVaried(KindOf(*mShaderProgram, shaders));
    mContext->Draw((UINT)buf_vbo_num_tris * 3, 0);
    if (varied) {
        EndVaried();
    }

    // DrawTriangles has to set its own shaders again.
    mLastShaderProgram = nullptr;
    mLastVertexBufferStride = 0;
}

bool GfxRenderingAPIDX11::SupportsSunShadows() {
    return SupportsStaticMeshes() && mFeatureLevel >= D3D_FEATURE_LEVEL_10_1; // see CompileExtraShaders
}

bool GfxRenderingAPIDX11::SupportsPointLights() {
    return SupportsStaticMeshes();
}

void GfxRenderingAPIDX11::SetPointLights(const PointLightConstants& constants) {
    mPointLightValues = constants;
    if (mPointLightCb == nullptr) {
        D3D11_BUFFER_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = sizeof(PointLightConstants);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ThrowIfFailed(mDevice->CreateBuffer(&desc, nullptr, mPointLightCb.GetAddressOf()));
    }
    D3D11_MAPPED_SUBRESOURCE ms;
    ZeroMemory(&ms, sizeof(D3D11_MAPPED_SUBRESOURCE));
    ThrowIfFailed(mContext->Map(mPointLightCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms));
    memcpy(ms.pData, &constants, sizeof(constants));
    mContext->Unmap(mPointLightCb.Get(), 0);
    mContext->PSSetConstantBuffers(6, 1, mPointLightCb.GetAddressOf());
}

struct ShadowCasterCB {
    float world[3][4];
    float to_clip[4][4];
    float uv[4];
    float texClamp[4];
};

void GfxRenderingAPIDX11::CreateShadowMaps(DXGI_FORMAT texture_format, DXGI_FORMAT depth_format,
                                           DXGI_FORMAT view_format, UINT size, UINT count,
                                           ComPtr<ID3D11DepthStencilView>* targets,
                                           ComPtr<ID3D11ShaderResourceView>& maps) {
    D3D11_TEXTURE2D_DESC texture_desc;
    ZeroMemory(&texture_desc, sizeof(texture_desc));
    texture_desc.Width = texture_desc.Height = size;
    texture_desc.MipLevels = 1;
    texture_desc.ArraySize = count;
    texture_desc.Format = texture_format;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    ThrowIfFailed(mDevice->CreateTexture2D(&texture_desc, nullptr, texture.GetAddressOf()));

    for (UINT i = 0; i < count; i++) {
        D3D11_DEPTH_STENCIL_VIEW_DESC view_desc;
        ZeroMemory(&view_desc, sizeof(view_desc));
        view_desc.Format = depth_format;
        view_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        view_desc.Texture2DArray.FirstArraySlice = i;
        view_desc.Texture2DArray.ArraySize = 1;
        ThrowIfFailed(mDevice->CreateDepthStencilView(texture.Get(), &view_desc, targets[i].GetAddressOf()));
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
    ZeroMemory(&srv_desc, sizeof(srv_desc));
    srv_desc.Format = view_format;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srv_desc.Texture2DArray.MipLevels = 1;
    srv_desc.Texture2DArray.ArraySize = count;
    ThrowIfFailed(mDevice->CreateShaderResourceView(texture.Get(), &srv_desc, maps.GetAddressOf()));
}

void GfxRenderingAPIDX11::CreateShadowResources() {
    D3D11_RASTERIZER_DESC rasterizer_desc;
    ZeroMemory(&rasterizer_desc, sizeof(rasterizer_desc));
    rasterizer_desc.FillMode = D3D11_FILL_SOLID;
    rasterizer_desc.CullMode = D3D11_CULL_NONE;
    rasterizer_desc.SlopeScaledDepthBias = 1.5f;
    rasterizer_desc.DepthClipEnable = false; // what stands between the light and the map still casts its shadow
    ThrowIfFailed(mDevice->CreateRasterizerState(&rasterizer_desc, mShadows.rasterizer.GetAddressOf()));
    rasterizer_desc.SlopeScaledDepthBias = 0.0f;
    rasterizer_desc.DepthClipEnable = true; // what is behind the light has nothing to do with this side
    ThrowIfFailed(mDevice->CreateRasterizerState(&rasterizer_desc, mPointShadows.rasterizer.GetAddressOf()));

    D3D11_DEPTH_STENCIL_DESC depth_desc;
    ZeroMemory(&depth_desc, sizeof(depth_desc));
    depth_desc.DepthEnable = true;
    depth_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    depth_desc.DepthFunc = D3D11_COMPARISON_LESS;
    ThrowIfFailed(mDevice->CreateDepthStencilState(&depth_desc, mShadows.depth.GetAddressOf()));
    depth_desc.DepthFunc = D3D11_COMPARISON_GREATER;
    ThrowIfFailed(mDevice->CreateDepthStencilState(&depth_desc, mPointShadows.depth.GetAddressOf()));

    D3D11_SAMPLER_DESC sampler_desc;
    ZeroMemory(&sampler_desc, sizeof(sampler_desc));
    sampler_desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    ThrowIfFailed(mDevice->CreateSamplerState(&sampler_desc, mShadows.sampler.GetAddressOf()));

    D3D11_BUFFER_DESC buffer_desc;
    ZeroMemory(&buffer_desc, sizeof(buffer_desc));
    buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    buffer_desc.ByteWidth = sizeof(ShadowConstants);
    ThrowIfFailed(mDevice->CreateBuffer(&buffer_desc, nullptr, mShadows.receiver_cb.GetAddressOf()));
    buffer_desc.ByteWidth = sizeof(ShadowCasterCB);
    ThrowIfFailed(mDevice->CreateBuffer(&buffer_desc, nullptr, mShadows.caster_cb.GetAddressOf()));

    const std::string source = R"(
cbuffer Caster : register(b0) {
    float4 world[3];
    float4 to_clip[4];
    float4 uv;
    float4 tex_clamp;
}
Texture2D tex : register(t0);
SamplerState tex_sampler : register(s0);

struct Corner {
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

Corner VSMain(float3 pos : POSITION, float2 tc : TEXCOORD0) {
    float4 p = float4(pos, 1.0);
    p = float4(dot(p, world[0]), dot(p, world[1]), dot(p, world[2]), 1.0);
    Corner result;
    result.position = float4(dot(p, to_clip[0]), dot(p, to_clip[1]), dot(p, to_clip[2]), dot(p, to_clip[3]));
    result.uv = tc * uv.xy + uv.zw;
    return result;
}

float Alpha(float2 tc) {
    return tex.Sample(tex_sampler, lerp(tc, clamp(tc, 0.0, tex_clamp.xy), tex_clamp.zw)).a;
}

// Blends the four nearest texels, whatever the sampler does: the shadow of a small texture would show its squares.
// At this limit a single texel keeps its size.
void PSCutout(Corner corner) {
    float2 size;
    tex.GetDimensions(size.x, size.y);
    float2 texel = corner.uv * size - 0.5;
    float2 f = frac(texel);
    float2 lo = (floor(texel) + 0.5) / size, hi = lo + 1.0 / size;
    float alpha = lerp(lerp(Alpha(lo), Alpha(float2(hi.x, lo.y)), f.x), lerp(Alpha(float2(lo.x, hi.y)), Alpha(hi), f.x), f.y);
    clip(alpha - 0.38);
}
)";
    const ComPtr<ID3DBlob> vs = CompileShader(source, "VSMain", "vs_4_0");
    const ComPtr<ID3DBlob> ps = CompileShader(source, "PSCutout", "ps_4_0");
    ThrowIfFailed(mDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                              mShadows.vertex_shader.GetAddressOf()));
    ThrowIfFailed(mDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr,
                                             mShadows.cutout_shader.GetAddressOf()));
    D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(StaticMeshVertex, pos), D3D11_INPUT_PER_VERTEX_DATA,
          0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(StaticMeshVertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ThrowIfFailed(mDevice->CreateInputLayout(layout, ARRAYSIZE(layout), vs->GetBufferPointer(), vs->GetBufferSize(),
                                             mShadows.mesh_layout.GetAddressOf()));
    layout[1].AlignedByteOffset = 3 * sizeof(float); // see MovingShadowCasters
    ThrowIfFailed(mDevice->CreateInputLayout(layout, ARRAYSIZE(layout), vs->GetBufferPointer(), vs->GetBufferSize(),
                                             mShadows.triangle_layout.GetAddressOf()));
}

static bool SameCaster(const ShadowCaster& a, const ShadowCaster& b) {
    return a.mesh == b.mesh && a.texture == b.texture && memcmp(a.world, b.world, sizeof(a.world)) == 0 &&
           memcmp(a.uv, b.uv, sizeof(a.uv)) == 0 && memcmp(a.texClamp, b.texClamp, sizeof(a.texClamp)) == 0;
}

void GfxRenderingAPIDX11::UploadBuffer(ID3D11Buffer* buffer, const void* data, size_t size) {
    D3D11_MAPPED_SUBRESOURCE ms;
    ZeroMemory(&ms, sizeof(D3D11_MAPPED_SUBRESOURCE));
    ThrowIfFailed(mContext->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms));
    memcpy(ms.pData, data, size);
    mContext->Unmap(buffer, 0);
}

void GfxRenderingAPIDX11::StartShadowMaps(UINT size, ID3D11RasterizerState* rasterizer,
                                          ID3D11DepthStencilState* depth) {
    UINT num_viewports = 1, num_scissors = 1;
    mContext->RSGetViewports(&num_viewports, &mShadows.old_viewport);
    mContext->RSGetScissorRects(&num_scissors, &mShadows.old_scissor);

    ID3D11ShaderResourceView* no_maps[4] = {};
    mContext->PSSetShaderResources(6, 4, no_maps);
    const D3D11_VIEWPORT viewport = { 0.0f, 0.0f, (float)size, (float)size, 0.0f, 1.0f };
    mContext->RSSetViewports(1, &viewport);
    mContext->RSSetState(rasterizer);
    mContext->OMSetDepthStencilState(depth, 0);
    mContext->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    mContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    mContext->VSSetShader(mShadows.vertex_shader.Get(), 0, 0);
    mContext->VSSetConstantBuffers(0, 1, mShadows.caster_cb.GetAddressOf());
    mContext->PSSetConstantBuffers(0, 1, mShadows.caster_cb.GetAddressOf());
}

// The texture that cuts holes in the next shape for a shadow map. Returns false if the shape is solid.
bool GfxRenderingAPIDX11::SetCasterTexture(int64_t number) {
    const bool cutout = number >= 0 && (size_t)number < mTextures.size();
    mContext->PSSetShader(cutout ? mShadows.cutout_shader.Get() : nullptr, 0, 0);
    if (cutout) {
        const TextureData& texture = mTextures[(size_t)number];
        mContext->PSSetShaderResources(0, 1, texture.resource_view.GetAddressOf());
        mContext->PSSetSamplers(0, 1, texture.sampler_state.GetAddressOf());
    }
    return cutout;
}

// Draws the parts of a mesh that lie in a shadow map and not further from the light than reach.
void GfxRenderingAPIDX11::DrawChunksInMap(const StaticMeshD3D11& mesh, const float (&world)[3][4],
                                          const float (&to_clip)[4][4], float reach) {
    float clip[4][4]; // from the mesh to the map
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            clip[i][j] = to_clip[i][0] * world[0][j] + to_clip[i][1] * world[1][j] + to_clip[i][2] * world[2][j] +
                         (j == 3 ? to_clip[i][3] : 0.0f);
        }
    }
    // A point p is on the inner side if dot(plane, float4(p, 1)) > 0. In front of the light, near enough, and between
    // the four edges of the map
    float planes[6][4];
    for (int j = 0; j < 4; j++) {
        planes[0][j] = clip[3][j];
        planes[1][j] = (j == 3 ? reach : 0.0f) - clip[3][j];
        for (int i = 0; i < 2; i++) {
            planes[2 + i][j] = clip[3][j] + clip[i][j];
            planes[4 + i][j] = clip[3][j] - clip[i][j];
        }
    }
    const auto in_map = [&planes](const StaticMeshD3D11::Chunk& chunk) {
        return std::all_of(std::begin(planes), std::end(planes), [&chunk](const float(&plane)[4]) {
            float largest = plane[3];
            for (int i = 0; i < 3; i++) {
                largest += plane[i] * chunk.center[i] + std::abs(plane[i]) * chunk.half[i];
            }
            return largest > 0.0f;
        });
    };

    const auto draw = [this, &mesh](size_t first, size_t end) {
        const UINT first_index = (UINT)first * StaticMeshD3D11::CHUNK_INDICES;
        mContext->DrawIndexed(std::min((UINT)end * StaticMeshD3D11::CHUNK_INDICES, mesh.num_indices) - first_index,
                              first_index, 0);
    };
    // A draw costs more than a few triangles, so small gaps are drawn too.
    constexpr size_t GAP = 3;
    size_t first = 0, end = 0;
    for (size_t i = 0; i < mesh.chunks.size(); i++) {
        if (!in_map(mesh.chunks[i])) {
            continue;
        }
        if (i > end + GAP || end == 0) {
            if (end != 0) {
                draw(first, end);
            }
            first = i;
        }
        end = i + 1;
    }
    if (end != 0) {
        draw(first, end);
    }
}

// Draws what doesn't move, unless the map already shows just that.
void GfxRenderingAPIDX11::DrawStaticShadows(DrawnShadowMap& drawn, ID3D11DepthStencilView* target, float farthest,
                                            float reach, const float (&to_clip)[4][4],
                                            const std::vector<const ShadowCaster*>& casters) {
    if (memcmp(drawn.to_clip, to_clip, sizeof(to_clip)) == 0 && drawn.reach == reach &&
        std::equal(casters.begin(), casters.end(), drawn.casters.begin(), drawn.casters.end(),
                   [](const ShadowCaster* a, const ShadowCaster& b) { return SameCaster(*a, b); })) {
        return;
    }
    memcpy(drawn.to_clip, to_clip, sizeof(to_clip));
    drawn.reach = reach;
    drawn.casters.clear();

    mContext->OMSetRenderTargets(0, nullptr, target);
    mContext->ClearDepthStencilView(target, D3D11_CLEAR_DEPTH, farthest, 0);
    mContext->IASetInputLayout(mShadows.mesh_layout.Get());
    ShadowCasterCB cb;
    ZeroMemory(&cb, sizeof(cb));
    memcpy(cb.to_clip, to_clip, sizeof(cb.to_clip));
    const UINT stride = sizeof(StaticMeshVertex), offset = 0;
    for (const ShadowCaster* caster : casters) {
        const auto it = mStaticMeshes.find(caster->mesh);
        if (it == mStaticMeshes.end()) {
            continue; // deleted since
        }
        drawn.casters.push_back(*caster);
        memcpy(cb.world, caster->world, sizeof(cb.world));
        memcpy(cb.uv, caster->uv, sizeof(cb.uv));
        memcpy(cb.texClamp, caster->texClamp, sizeof(cb.texClamp));
        UploadBuffer(mShadows.caster_cb.Get(), &cb, sizeof(cb));

        SetCasterTexture(caster->texture);
        mContext->IASetVertexBuffers(0, 1, it->second.vertex_buffer.GetAddressOf(), &stride, &offset);
        mContext->IASetIndexBuffer(it->second.index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
        DrawChunksInMap(it->second, caster->world, to_clip, reach);
    }
}

void GfxRenderingAPIDX11::UploadMovingShadows(const MovingShadowCasters& moving) {
    const UINT size = (UINT)(moving.corners.size() * sizeof(float));
    if (size == 0) {
        return;
    }
    if (size > mShadows.triangles_size) {
        mShadows.triangles_size = size * 3 / 2;
        mShadows.triangles.Reset();
        D3D11_BUFFER_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.ByteWidth = mShadows.triangles_size;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ThrowIfFailed(mDevice->CreateBuffer(&desc, nullptr, mShadows.triangles.GetAddressOf()));
    }
    UploadBuffer(mShadows.triangles.Get(), moving.corners.data(), size);
    const UINT stride = MovingShadowCasters::FLOATS * sizeof(float), offset = 0;
    mContext->IASetInputLayout(mShadows.triangle_layout.Get());
    mContext->IASetVertexBuffers(0, 1, mShadows.triangles.GetAddressOf(), &stride, &offset);
}

// Draws count corners from the first one on. Call UploadMovingShadows first.
void GfxRenderingAPIDX11::DrawMovingShadows(ID3D11DepthStencilView* target, float farthest,
                                            const float (&to_clip)[4][4], const MovingShadowCasters& moving,
                                            size_t first, size_t count) {
    mContext->OMSetRenderTargets(0, nullptr, target);
    mContext->ClearDepthStencilView(target, D3D11_CLEAR_DEPTH, farthest, 0);
    ShadowCasterCB cb;
    ZeroMemory(&cb, sizeof(cb));
    memcpy(cb.to_clip, to_clip, sizeof(cb.to_clip));
    cb.world[0][0] = cb.world[1][1] = cb.world[2][2] = 1.0f;
    cb.uv[0] = cb.uv[1] = 1.0f;
    UploadBuffer(mShadows.caster_cb.Get(), &cb, sizeof(cb));
    for (const MovingShadowCasters::Part& part : moving.parts) {
        const size_t begin = std::max(part.first, first), end = std::min(part.first + part.count, first + count);
        if (begin >= end) {
            continue;
        }
        if (SetCasterTexture(part.texture) && memcmp(cb.texClamp, part.texClamp, sizeof(cb.texClamp)) != 0) {
            memcpy(cb.texClamp, part.texClamp, sizeof(cb.texClamp));
            UploadBuffer(mShadows.caster_cb.Get(), &cb, sizeof(cb));
        }
        mContext->Draw((UINT)(end - begin), (UINT)begin);
    }
}

// Back to the picture
void GfxRenderingAPIDX11::EndShadowMaps() {
    FramebufferDX11& fb = mFrameBuffers[mCurrentFramebuffer];
    mContext->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(),
                                 fb.has_depth_buffer ? fb.depth_stencil_view.Get() : nullptr);
    mContext->RSSetViewports(1, &mShadows.old_viewport);
    mContext->RSSetScissorRects(1, &mShadows.old_scissor);
    mContext->RSSetState(mRasterizerState.Get());
    mLastCull = StaticMeshCull::None;
    mContext->OMSetDepthStencilState(mDepthStencilState.Get(), 0);
    mContext->PSSetConstantBuffers(0, 1, mPerFrameCb.GetAddressOf());
    mContext->PSSetConstantBuffers(5, 1, mShadows.receiver_cb.GetAddressOf());
    ID3D11ShaderResourceView* maps[4] = { mShadows.maps.Get(), mShadows.moving_maps.Get(), mPointShadows.maps.Get(),
                                          mPointShadows.moving_maps.Get() };
    mContext->PSSetShaderResources(6, 4, maps);
    mContext->PSSetSamplers(6, 1, mShadows.sampler.GetAddressOf());
    mLastShaderProgram = nullptr;
    mLastVertexBufferStride = 0;
    mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    // The next draw sets these again, even if they are the ones it had
    mContext->OMSetBlendState(mLastBlendState.Get(), 0, 0xFFFFFFFF);
    mLastResourceViews[0] = nullptr;
}

void GfxRenderingAPIDX11::DrawShadowMaps(const ShadowConstants& constants,
                                         const std::vector<const ShadowCaster*> (&perCascade)[SHADOW_CASCADES],
                                         const MovingShadowCasters& moving) {
    StartShadowTimer();
    if (mShadows.vertex_shader == nullptr) {
        CreateShadowResources();
    }
    if (mShadows.maps == nullptr) {
        CreateShadowMaps(DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT, SHADOW_MAP_SIZE,
                         SHADOW_CASCADES, mShadows.targets, mShadows.maps);
        CreateShadowMaps(DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, SHADOW_MAP_SIZE,
                         MOVING_SHADOW_CASCADES, mShadows.moving_targets, mShadows.moving_maps);
    }
    UploadBuffer(mShadows.receiver_cb.Get(), &constants, sizeof(constants));

    StartShadowMaps(SHADOW_MAP_SIZE, mShadows.rasterizer.Get(), mShadows.depth.Get());
    float to_clip[SHADOW_CASCADES][4][4] = {};
    for (int cascade = 0; cascade < SHADOW_CASCADES; cascade++) {
        for (int i = 0; i < 4; i++) {
            to_clip[cascade][0][i] = constants.toMap[cascade][0][i] * 2.0f - (i == 3 ? 1.0f : 0.0f);
            to_clip[cascade][1][i] = (i == 3 ? 1.0f : 0.0f) - constants.toMap[cascade][1][i] * 2.0f;
            to_clip[cascade][2][i] = constants.toMap[cascade][2][i];
        }
        to_clip[cascade][3][3] = 1.0f;
        DrawStaticShadows(mShadows.drawn[cascade], mShadows.targets[cascade].Get(), 1.0f, FLT_MAX, to_clip[cascade],
                          perCascade[cascade]);
    }
    // What moves, in every frame. A map that no such thing reaches is not looked at.
    UploadMovingShadows(moving);
    for (int cascade = 0; cascade < MOVING_SHADOW_CASCADES; cascade++) {
        const float* part = constants.moving[cascade];
        if (!moving.parts.empty() && part[0] < part[2] && part[1] < part[3]) {
            DrawMovingShadows(mShadows.moving_targets[cascade].Get(), 1.0f, to_clip[cascade], moving, 0,
                              moving.NumCorners());
        }
    }
    EndShadowMaps();
    StopShadowTimer();
}

void GfxRenderingAPIDX11::DrawPointShadowMaps(const std::vector<PointShadowMap>& maps,
                                              const MovingShadowCasters& moving) {
    StartShadowTimer();
    if (mShadows.vertex_shader == nullptr) {
        CreateShadowResources();
    }
    if (mPointShadows.maps == nullptr) {
        CreateShadowMaps(DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT, POINT_SHADOW_MAP_SIZE,
                         POINT_SHADOW_MAPS, mPointShadows.targets, mPointShadows.maps);
        CreateShadowMaps(DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT, POINT_SHADOW_MAP_SIZE,
                         POINT_SHADOW_MAPS, mPointShadows.moving_targets, mPointShadows.moving_maps);
    }
    StartShadowMaps(POINT_SHADOW_MAP_SIZE, mPointShadows.rasterizer.Get(), mPointShadows.depth.Get());
    for (const PointShadowMap& map : maps) {
        DrawStaticShadows(mPointShadows.drawn[map.map], mPointShadows.targets[map.map].Get(), 0.0f, map.reach,
                          map.toClip, map.casters);
    }
    UploadMovingShadows(moving);
    for (const PointShadowMap& map : maps) {
        if (map.numMoving != 0) {
            DrawMovingShadows(mPointShadows.moving_targets[map.map].Get(), 0.0f, map.toClip, moving, map.firstMoving,
                              map.numMoving);
        }
    }
    EndShadowMaps();
    StopShadowTimer();
}

// Both kinds of shadow maps are drawn right after each other. The time is that of both together.
void GfxRenderingAPIDX11::StartShadowTimer() {
    auto& frame = mGpuTimer.frames[mGpuTimer.current];
    if (mGpuTimer.running && !frame.shadows) {
        mContext->End(frame.shadows_start.Get());
    }
}

void GfxRenderingAPIDX11::StopShadowTimer() {
    auto& frame = mGpuTimer.frames[mGpuTimer.current];
    if (mGpuTimer.running) {
        mContext->End(frame.shadows_end.Get());
        frame.shadows = true;
    }
}

void GfxRenderingAPIDX11::StartGpuTimer() {
    auto& frame = mGpuTimer.frames[mGpuTimer.current];
    if (mGpuTimer.running) {
        return;
    }
    if (frame.clock == nullptr) {
        const D3D11_QUERY_DESC clock = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, time = { D3D11_QUERY_TIMESTAMP, 0 };
        if (FAILED(mDevice->CreateQuery(&time, frame.start.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.end.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.shadows_start.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.shadows_end.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.fog_start.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.fog_end.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.mirror_start.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.mirror_end.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.grass_start.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&time, frame.grass_end.GetAddressOf())) ||
            FAILED(mDevice->CreateQuery(&clock, frame.clock.GetAddressOf()))) {
            return;
        }
    }
    if (frame.pending) {
        const auto read = [this](ID3D11Query* query, void* data, UINT size) {
            return mContext->GetData(query, data, size, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
        };
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock;
        UINT64 start, end;
        if (!read(frame.clock.Get(), &clock, sizeof(clock)) || !read(frame.start.Get(), &start, sizeof(start)) ||
            !read(frame.end.Get(), &end, sizeof(end))) {
            return; // not known yet, so this frame isn't measured
        }
        // Not in every frame. None of the parts can be unknown when the end of the frame is known.
        const auto part = [&read](bool there, ID3D11Query* first, ID3D11Query* last) {
            UINT64 from = 0, to = 0;
            return there && read(first, &from, sizeof(from)) && read(last, &to, sizeof(to)) ? to - from : 0;
        };
        const UINT64 shadows = part(frame.shadows, frame.shadows_start.Get(), frame.shadows_end.Get());
        const UINT64 fog = part(frame.fog, frame.fog_start.Get(), frame.fog_end.Get());
        const UINT64 mirror = part(frame.mirror, frame.mirror_start.Get(), frame.mirror_end.Get());
        const UINT64 grass = part(frame.grass, frame.grass_start.Get(), frame.grass_end.Get());
        frame.pending = false;
        if (!clock.Disjoint && clock.Frequency != 0) {
            const auto smooth = [&clock](float& ms, UINT64 ticks) {
                ms += ((float)ticks * 1000.0f / (float)clock.Frequency - ms) * 0.03f;
            };
            smooth(mGpuTimer.times.frame, end - start);
            smooth(mGpuTimer.times.shadowMaps, shadows);
            smooth(mGpuTimer.times.floorFog, fog);
            smooth(mGpuTimer.times.iceMirror, mirror);
            smooth(mGpuTimer.times.grass, grass);
        }
    }
    mContext->Begin(frame.clock.Get());
    mContext->End(frame.start.Get());
    frame.shadows = frame.fog = frame.mirror = frame.grass = false;
    mGpuTimer.running = true;
}

void GfxRenderingAPIDX11::StopGpuTimer() {
    if (!mGpuTimer.running) {
        return;
    }
    auto& frame = mGpuTimer.frames[mGpuTimer.current];
    mContext->End(frame.end.Get());
    mContext->End(frame.clock.Get());
    frame.pending = true;
    mGpuTimer.current = (mGpuTimer.current + 1) % ARRAYSIZE(mGpuTimer.frames);
    mGpuTimer.running = false;
}

void GfxRenderingAPIDX11::GetGpuTimes(GpuTimes& times) {
    times = mGpuTimer.times;
}

bool GfxRenderingAPIDX11::SupportsFloorFog() {
    return mFeatureLevel >= D3D_FEATURE_LEVEL_11_0;
}

void GfxRenderingAPIDX11::DrawFloorFog(const FloorFogDraw& draw) {
    const FramebufferDX11& fb = mFrameBuffers[mCurrentFramebuffer];
    if (fb.depth_stencil_srv == nullptr || mRasterizerState == nullptr) {
        return;
    }
    if (mFloorFog == nullptr) {
        const std::optional<std::string> source = dx_include_fs("shaders/directx/floor_fog.shader.hlsl");
        if (!source.has_value()) {
            SPDLOG_ERROR("No fog on floors: its shader is missing. Does soh.o2r belong to this version of the game?");
        }
        mFloorFog = std::make_unique<FloorFogD3D11>(
            mDevice.Get(), mContext.Get(), source.value_or(""),
            [this](const std::string& source, const char* entry, const char* target) {
                return CompileShader(source, entry, target);
            },
            mShaderWorkers);
    }

    auto& timer = mGpuTimer.frames[mGpuTimer.current];
    const bool timed = mGpuTimer.running;
    if (timed && !timer.fog) { // from the first one to the last one
        mContext->End(timer.fog_start.Get());
    }
    const TextureData& texture = mTextures[fb.texture_id];
    mFloorFog->Draw(draw, { fb.render_target_view.Get(), fb.depth_stencil_srv.Get(), texture.width, texture.height,
                            fb.msaa_level, mViewport, mRasterizerState.Get() });

    ForgetDrawState();
    if (timed) {
        mContext->End(timer.fog_end.Get());
        timer.fog = true;
    }
}

// Back to the picture, after something else has set its own state
void GfxRenderingAPIDX11::ForgetDrawState() {
    const FramebufferDX11& fb = mFrameBuffers[mCurrentFramebuffer];
    mContext->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(),
                                 fb.has_depth_buffer ? fb.depth_stencil_view.Get() : nullptr);
    mContext->RSSetViewports(1, &mViewport);
    mContext->RSSetScissorRects(1, &mScissor);
    mContext->RSSetState(mRasterizerState.Get());
    mLastCull = StaticMeshCull::None;
    mContext->OMSetDepthStencilState(mDepthStencilState.Get(), 0);
    mContext->OMSetBlendState(mLastBlendState.Get(), 0, 0xFFFFFFFF);
    mContext->PSSetConstantBuffers(0, 1, mPerFrameCb.GetAddressOf());
    // The next draw sets these again, even if they are the ones it had
    mLastShaderProgram = nullptr;
    mLastVertexBufferStride = 0;
    mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
        mLastResourceViews[i] = nullptr;
        mLastSamplerStates[i] = nullptr;
    }
}

bool GfxRenderingAPIDX11::StartIceMirror(const IceMirrorDraw& draw) {
    if (mFeatureLevel < D3D_FEATURE_LEVEL_11_0) {
        return false;
    }
    if (mIceMirror == nullptr) {
        mIceMirror = std::make_unique<IceMirrorD3D11>(*this);
    }
    return mIceMirror->Start(draw);
}

void GfxRenderingAPIDX11::MirrorNextDraw(StaticMeshCull cull, bool sky, bool only_mirrored) {
    mMirrorNext = { true, cull, sky, only_mirrored };
}

// The time that the mirror image and everything that shows it needs. draw returns whether it has changed the state.
template <class Draw> void GfxRenderingAPIDX11::TimeMirror(const Draw& draw) {
    if (mRasterizerState == nullptr) {
        return; // nothing was drawn
    }
    auto& timer = mGpuTimer.frames[mGpuTimer.current];
    if (mGpuTimer.running && !timer.mirror) {
        mContext->End(timer.mirror_start.Get());
    }
    if (!draw()) {
        return;
    }
    ForgetDrawState();
    if (mGpuTimer.running && !timer.mirror) {
        mContext->End(timer.mirror_end.Get());
        timer.mirror = true;
    }
}

void GfxRenderingAPIDX11::LayIceMirror() {
    TimeMirror([this]() {
        mIceMirror->Lay();
        return true;
    });
}

std::optional<float> GfxRenderingAPIDX11::StartWater(const IceMirrorDraw& view) {
    if (mFeatureLevel < D3D_FEATURE_LEVEL_11_0) {
        return std::nullopt;
    }
    if (mWater == nullptr) {
        mWater = std::make_unique<WaterD3D11>(*this);
    }
    return mWater->Start(view);
}

void GfxRenderingAPIDX11::DrawWater(const WaterDraw& draw) {
    if (mWater != nullptr) {
        TimeMirror([&]() { return mWater->Draw(draw); });
    }
}

void GfxRenderingAPIDX11::VaryNextDraw(const WaterTextures& textures) {
    mVaryNext = textures;
}

// Right before a draw, when everything is set for it. Changes the pixel shader for one that doesn't show how the
// textures of water repeat, if that is asked for. kind: of the shaders that are set
bool GfxRenderingAPIDX11::StartVaried(int kind) {
    const WaterTextures textures = std::exchange(mVaryNext, {});
    // Without a filter one sees the pixels of the textures, and those of the pieces wouldn't fit together.
    if (!textures.on || mFeatureLevel < D3D_FEATURE_LEVEL_11_0 || mCurrentFilterMode == FILTER_NONE) {
        return false;
    }
    const ExtraShadersD3D11* shaders = GetExtraShaders(
        mShaderProgram, (kind & (ShaderProgramD3D11::SUN | ShaderProgramD3D11::POINTS)) | ShaderProgramD3D11::WATER,
        When::Soon);
    if (shaders == nullptr) {
        return false;
    }
    if (mWater == nullptr) {
        mWater = std::make_unique<WaterD3D11>(*this);
    }
    mWater->SetTextures(textures);
    mContext->PSSetShader(shaders->pixel.Get(), nullptr, 0);
    return true;
}

// The next draw sets its own again.
void GfxRenderingAPIDX11::EndVaried() {
    mLastShaderProgram = nullptr;
    for (int i = 0; i < SHADER_MAX_TEXTURES; i++) {
        mLastResourceViews[i] = nullptr;
        mLastSamplerStates[i] = nullptr;
    }
}

void GfxRenderingAPIDX11::DrawOpaqueWater() {
    if (mWater != nullptr) {
        TimeMirror([this]() { return mWater->DrawOpaque(); });
    }
}

void GfxRenderingAPIDX11::DrawWaterDrops() {
    if (mWater != nullptr) {
        TimeMirror([this]() { return mWater->DrawDrops(); });
    }
}

bool GfxRenderingAPIDX11::SupportsGrass() {
    return mFeatureLevel >= D3D_FEATURE_LEVEL_11_0;
}

void GfxRenderingAPIDX11::KeepGround(const GroundMesh& mesh) {
    if (mGrass == nullptr) {
        mGrass = std::make_unique<GrassD3D11>(*this);
    }
    mGrass->KeepGround(mesh);
}

void GfxRenderingAPIDX11::DrawGrass(const GrassDraw& draw) {
    if (mGrass == nullptr || mRasterizerState == nullptr) {
        return; // nothing was drawn
    }
    auto& timer = mGpuTimer.frames[mGpuTimer.current];
    const bool timed = mGpuTimer.running && !timer.grass;
    if (timed) {
        mContext->End(timer.grass_start.Get());
    }
    if (!mGrass->Draw(draw)) {
        return;
    }
    ForgetDrawState();
    if (timed) {
        mContext->End(timer.grass_end.Get());
        timer.grass = true;
    }
}

void GfxRenderingAPIDX11::DrawStaticMesh(uint32_t id, const StaticMeshConstants& constants, StaticMeshCull cull) {
    const StaticMeshD3D11& mesh = mStaticMeshes.at(id);
    const ExtraShadersD3D11* shaders = GetStaticShaders(
        mShaderProgram,
        (constants.sunShadows[1] > 0.0f ? ShaderProgramD3D11::SUN : 0) |
            (constants.sunShadows[2] + constants.sunShadows[3] > 0.0f ? ShaderProgramD3D11::POINTS : 0));

    ID3D11PixelShader* pixel_shader = (shaders->pixel != nullptr ? shaders->pixel : mShaderProgram->pixel_shader).Get();

    ApplyDrawState();
    ApplyBlendState();
    const auto next = std::exchange(mMirrorNext, {});
    if (next.on) {
        mIceMirror->KeepMesh(
            { KindOf(*mShaderProgram, shaders), pixel_shader, mShaderProgram->static_input_layout.Get() }, cull,
            next.sky, id, constants);
        if (next.only_mirrored) {
            mVaryNext = {};
            return;
        }
    }
    SetCull(cull);

    D3D11_MAPPED_SUBRESOURCE ms;
    ZeroMemory(&ms, sizeof(D3D11_MAPPED_SUBRESOURCE));
    ThrowIfFailed(mContext->Map(mStaticMeshCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms));
    memcpy(ms.pData, &constants, sizeof(constants));
    mContext->Unmap(mStaticMeshCb.Get(), 0);

    const UINT stride = sizeof(StaticMeshVertex), offset = 0;
    mContext->IASetVertexBuffers(0, 1, mesh.vertex_buffer.GetAddressOf(), &stride, &offset);
    mContext->IASetIndexBuffer(mesh.index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
    mContext->IASetInputLayout(mShaderProgram->static_input_layout.Get());
    mContext->VSSetShader(shaders->vertex.Get(), 0, 0);
    mContext->PSSetShader(pixel_shader, 0, 0);
    if (mLastPrimitaveTopology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        mContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    const bool varied = StartVaried(KindOf(*mShaderProgram, shaders));
    mContext->DrawIndexed(mesh.num_indices, 0, 0);
    if (varied) {
        EndVaried();
    }

    // DrawTriangles has to set its own vertex buffer and shaders again.
    mLastShaderProgram = nullptr;
    mLastVertexBufferStride = 0;
}

void GfxRenderingAPIDX11::OnResize() {
    // create_render_target_views(true);
}

void GfxRenderingAPIDX11::StartFrame() {
    mPicture++;
    StartGpuTimer();
    // Set per-frame constant buffer
    ID3D11Buffer* buffers[3] = { mPerFrameCb.Get(), mPerDrawCb.Get(), mPerPrimDepthCb.Get() };
    mContext->PSSetConstantBuffers(0, 3, buffers);
    mContext->VSSetConstantBuffers(4, 1, mStaticMeshCb.GetAddressOf());
    mContext->PSSetConstantBuffers(4, 1, mStaticMeshCb.GetAddressOf());

    mPerFrameCbData.noise_frame++;
    if (mPerFrameCbData.noise_frame > 150) {
        // No high values, as noise starts to look ugly
        mPerFrameCbData.noise_frame = 0;
    }
}

void GfxRenderingAPIDX11::EndFrame() {
    StopGpuTimer();
    mContext->Flush();
}

void GfxRenderingAPIDX11::FinishRender() {
}

int GfxRenderingAPIDX11::CreateFramebuffer() {
    uint32_t texture_id = NewTexture();
    TextureData& t = mTextures[texture_id];

    size_t index = mFrameBuffers.size();
    mFrameBuffers.resize(mFrameBuffers.size() + 1);
    FramebufferDX11& data = mFrameBuffers.back();
    data.texture_id = texture_id;

    uint32_t tile = 0;
    uint32_t saved = mCurrentTextureIds[tile];
    mCurrentTextureIds[tile] = texture_id;
    SetSamplerParameters(0, true, G_TX_WRAP, G_TX_WRAP);
    mCurrentTextureIds[tile] = saved;

    return (int)index;
}

void GfxRenderingAPIDX11::UpdateFramebufferParameters(int fb_id, uint32_t width, uint32_t height, uint32_t msaa_level,
                                                      bool opengl_invertY, bool render_target, bool has_depth_buffer,
                                                      bool can_extract_depth) {
    FramebufferDX11& fb = mFrameBuffers[fb_id];
    TextureData& tex = mTextures[fb.texture_id];

    width = ((width) > (1U) ? (width) : (1U));
    height = ((height) > (1U) ? (height) : (1U));
    // We can't use MSAA the way we are using it on feature level 10_0 hardware, so disable it altogether.
    msaa_level = mFeatureLevel < D3D_FEATURE_LEVEL_10_1 ? 1 : msaa_level;
    while (msaa_level > 1 && mMsaaNumQualityLevels[msaa_level - 1] == 0) {
        --msaa_level;
    }

    bool diff = tex.width != width || tex.height != height || fb.msaa_level != msaa_level;

    if (diff || (fb.render_target_view.Get() != nullptr) != render_target) {
        if (fb_id != 0) {
            D3D11_TEXTURE2D_DESC texture_desc;
            texture_desc.Width = width;
            texture_desc.Height = height;
            texture_desc.Usage = D3D11_USAGE_DEFAULT;
            texture_desc.BindFlags =
                (msaa_level <= 1 ? D3D11_BIND_SHADER_RESOURCE : 0) | (render_target ? D3D11_BIND_RENDER_TARGET : 0);
            texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            texture_desc.CPUAccessFlags = 0;
            texture_desc.MiscFlags = 0;
            texture_desc.ArraySize = 1;
            texture_desc.MipLevels = 1;
            texture_desc.SampleDesc.Count = msaa_level;
            texture_desc.SampleDesc.Quality = 0;

            ThrowIfFailed(mDevice->CreateTexture2D(&texture_desc, nullptr, tex.texture.ReleaseAndGetAddressOf()));

            if (msaa_level <= 1) {
                ThrowIfFailed(mDevice->CreateShaderResourceView(tex.texture.Get(), nullptr,
                                                                tex.resource_view.ReleaseAndGetAddressOf()));
            }
        } else if (diff || (render_target && tex.texture.Get() == nullptr)) {
            DXGI_SWAP_CHAIN_DESC1 desc1;
            IDXGISwapChain1* swap_chain = mWindowBackend->GetSwapChain();
            ThrowIfFailed(swap_chain->GetDesc1(&desc1));
            if (desc1.Width != width || desc1.Height != height) {
                fb.render_target_view.Reset();
                tex.texture.Reset();
                ThrowIfFailed(swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, desc1.Flags));
            }
            ThrowIfFailed(
                swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (LPVOID*)tex.texture.ReleaseAndGetAddressOf()));
        }
        if (render_target) {
            ThrowIfFailed(mDevice->CreateRenderTargetView(tex.texture.Get(), nullptr,
                                                          fb.render_target_view.ReleaseAndGetAddressOf()));
        }

        tex.width = width;
        tex.height = height;
    }

    if (has_depth_buffer &&
        (diff || !fb.has_depth_buffer || (fb.depth_stencil_srv.Get() != nullptr) != can_extract_depth)) {
        fb.depth_stencil_srv.Reset();
        CreateDepthStencilObjects(width, height, msaa_level, fb.depth_stencil_view.ReleaseAndGetAddressOf(),
                                  can_extract_depth ? fb.depth_stencil_srv.GetAddressOf() : nullptr);
    }
    if (!has_depth_buffer) {
        fb.depth_stencil_view.Reset();
        fb.depth_stencil_srv.Reset();
    }

    fb.has_depth_buffer = has_depth_buffer;
    fb.msaa_level = msaa_level;
}

void GfxRenderingAPIDX11::StartDrawToFramebuffer(int fb_id, float noise_scale) {
    FramebufferDX11& fb = mFrameBuffers[fb_id];
    mRenderTargetHeight = mTextures[fb.texture_id].height;

    mContext->OMSetRenderTargets(1, fb.render_target_view.GetAddressOf(),
                                 fb.has_depth_buffer ? fb.depth_stencil_view.Get() : nullptr);

    mCurrentFramebuffer = fb_id;

    if (noise_scale != 0.0f) {
        mPerFrameCbData.noise_scale = 1.0f / noise_scale;
    }

    D3D11_MAPPED_SUBRESOURCE ms;
    ZeroMemory(&ms, sizeof(D3D11_MAPPED_SUBRESOURCE));
    mContext->Map(mPerFrameCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms);
    memcpy(ms.pData, &mPerFrameCbData, sizeof(PerFrameCB));
    mContext->Unmap(mPerFrameCb.Get(), 0);
}

void GfxRenderingAPIDX11::ClearFramebuffer(bool color, bool depth) {
    FramebufferDX11& fb = mFrameBuffers[mCurrentFramebuffer];
    if (color) {
        const float clearColor[] = { 0.0f, 0.0f, 0.0f, 1.0f };
        mContext->ClearRenderTargetView(fb.render_target_view.Get(), clearColor);
    }
    if (depth && fb.has_depth_buffer) {
        mContext->ClearDepthStencilView(fb.depth_stencil_view.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    }
}

void GfxRenderingAPIDX11::ResolveMSAAColorBuffer(int fb_id_target, int fb_id_source) {
    FramebufferDX11& fb_dst = mFrameBuffers[fb_id_target];
    FramebufferDX11& fb_src = mFrameBuffers[fb_id_source];

    mContext->ResolveSubresource(mTextures[fb_dst.texture_id].texture.Get(), 0,
                                 mTextures[fb_src.texture_id].texture.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
}

void* GfxRenderingAPIDX11::GetFramebufferTextureId(int fb_id) {
    return (void*)mTextures[mFrameBuffers[fb_id].texture_id].resource_view.Get();
}

void GfxRenderingAPIDX11::SelectTextureFb(int fbID) {
    int tile = 0;
    SelectTexture(tile, mFrameBuffers[fbID].texture_id);
}

void GfxRenderingAPIDX11::CopyFramebuffer(int fb_dst_id, int fb_src_id, int srcX0, int srcY0, int srcX1, int srcY1,
                                          int dstX0, int dstY0, int dstX1, int dstY1) {
    if (fb_src_id >= (int)mFrameBuffers.size() || fb_dst_id >= (int)mFrameBuffers.size()) {
        return;
    }

    FramebufferDX11& fb_dst = mFrameBuffers[fb_dst_id];
    FramebufferDX11& fb_src = mFrameBuffers[fb_src_id];

    TextureData& td_dst = mTextures[fb_dst.texture_id];
    TextureData& td_src = mTextures[fb_src.texture_id];

    // Textures are the same size so we can do a direct copy or resolve
    if (td_src.height == td_dst.height && td_src.width == td_dst.width) {
        if (fb_src.msaa_level <= 1) {
            mContext->CopyResource(td_dst.texture.Get(), td_src.texture.Get());
        } else {
            mContext->ResolveSubresource(td_dst.texture.Get(), 0, td_src.texture.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        }
        return;
    }

    if (srcY1 > (int)td_src.height || srcX1 > (int)td_src.width || srcX0 < 0 || srcY0 < 0 ||
        dstY1 > (int)td_dst.height || dstX1 > (int)td_dst.width || dstX0 < 0 || dstY0 < 0) {
        // Using a source region larger than the source resource or copy outside of the destination resource is
        // considered undefined behavior and could lead to removal of the rendering mDevice
        return;
    }

    D3D11_BOX region;
    region.left = srcX0;
    region.right = srcX1;
    region.top = srcY0;
    region.bottom = srcY1;
    region.front = 0;
    region.back = 1;

    // We can't region copy a multi-sample texture to a single sample texture
    if (fb_src.msaa_level <= 1) {
        mContext->CopySubresourceRegion(td_dst.texture.Get(), dstX0, dstY0, 0, 0, td_src.texture.Get(), 0, &region);
    } else {
        // Setup a temporary texture
        TextureData td_resolved;
        td_resolved.width = td_src.width;
        td_resolved.height = td_src.height;

        D3D11_TEXTURE2D_DESC texture_desc;
        texture_desc.Width = td_src.width;
        texture_desc.Height = td_src.height;
        texture_desc.Usage = D3D11_USAGE_DEFAULT;
        texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texture_desc.CPUAccessFlags = 0;
        texture_desc.MiscFlags = 0;
        texture_desc.ArraySize = 1;
        texture_desc.MipLevels = 1;
        texture_desc.SampleDesc.Count = 1;
        texture_desc.SampleDesc.Quality = 0;

        ThrowIfFailed(mDevice->CreateTexture2D(&texture_desc, nullptr, td_resolved.texture.GetAddressOf()));

        // Resolve multi-sample to temporary
        mContext->ResolveSubresource(td_resolved.texture.Get(), 0, td_src.texture.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        // Then copy the region to the destination
        mContext->CopySubresourceRegion(td_dst.texture.Get(), dstX0, dstY0, 0, 0, td_resolved.texture.Get(), 0,
                                        &region);
    }
}

void GfxRenderingAPIDX11::ReadFramebufferToCPU(int fb_id, uint32_t width, uint32_t height, uint16_t* rgba16_buf) {
    if (fb_id >= (int)mFrameBuffers.size()) {
        return;
    }

    FramebufferDX11& fb = mFrameBuffers[fb_id];
    TextureData& td = mTextures[fb.texture_id];

    // Query actual texture dimensions — CopyResource requires matching sizes
    D3D11_TEXTURE2D_DESC srcDesc;
    td.texture->GetDesc(&srcDesc);

    // Reuse cached staging texture when dimensions match — avoids per-frame CreateTexture2D
    if (!mReadbackStaging || mReadbackStagingW != srcDesc.Width || mReadbackStagingH != srcDesc.Height) {
        mReadbackStaging.Reset();

        D3D11_TEXTURE2D_DESC texture_desc;
        texture_desc.Width = srcDesc.Width;
        texture_desc.Height = srcDesc.Height;
        texture_desc.Usage = D3D11_USAGE_STAGING;
        texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texture_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        texture_desc.BindFlags = 0;
        texture_desc.MiscFlags = 0;
        texture_desc.ArraySize = 1;
        texture_desc.MipLevels = 1;
        texture_desc.SampleDesc.Count = 1;
        texture_desc.SampleDesc.Quality = 0;

        ThrowIfFailed(mDevice->CreateTexture2D(&texture_desc, nullptr, mReadbackStaging.GetAddressOf()));
        mReadbackStagingW = srcDesc.Width;
        mReadbackStagingH = srcDesc.Height;
    }

    // Copy the framebuffer texture to the staging texture
    mContext->CopyResource(mReadbackStaging.Get(), td.texture.Get());

    // Map the staging texture to a resource that we can read
    D3D11_MAPPED_SUBRESOURCE resource = {};
    ThrowIfFailed(mContext->Map(mReadbackStaging.Get(), 0, D3D11_MAP_READ, 0, &resource));

    if (!resource.pData) {
        mContext->Unmap(mReadbackStaging.Get(), 0);
        return;
    }

    // Convert RGBA32 → RGBA16 with nearest-neighbor scaling from actual texture
    // dimensions to requested output dimensions, respecting RowPitch for row stride
    for (uint32_t j = 0; j < height; j++) {
        uint32_t srcY = j * srcDesc.Height / height;
        uint8_t* srcRow = (uint8_t*)resource.pData + srcY * resource.RowPitch;
        for (uint32_t i = 0; i < width; i++) {
            uint32_t srcX = i * srcDesc.Width / width;
            uint32_t pixel = ((uint32_t*)srcRow)[srcX];
            uint8_t r = (((pixel & 0xFF) + 4) * 0x1F) / 0xFF;
            uint8_t g = ((((pixel >> 8) & 0xFF) + 4) * 0x1F) / 0xFF;
            uint8_t b = ((((pixel >> 16) & 0xFF) + 4) * 0x1F) / 0xFF;
            uint8_t a = ((pixel >> 24) & 0xFF) ? 1 : 0;

            rgba16_buf[i + (j * width)] = (r << 11) | (g << 6) | (b << 1) | a;
        }
    }

    mContext->Unmap(mReadbackStaging.Get(), 0);
}

void GfxRenderingAPIDX11::SetTextureFilter(FilteringMode mode) {
    mCurrentFilterMode = mode;
    gfx_texture_cache_clear();
}

FilteringMode GfxRenderingAPIDX11::GetTextureFilter() {
    return mCurrentFilterMode;
}

std::unordered_map<std::pair<float, float>, uint16_t, hash_pair_ff>
GfxRenderingAPIDX11::GetPixelDepth(int fb_id, const std::set<std::pair<float, float>>& coordinates) {
    FramebufferDX11& fb = mFrameBuffers[fb_id];
    TextureData& td = mTextures[fb.texture_id];

    if (coordinates.size() > mCoordBufferSize) {
        mCoordBuffer.Reset();
        mCoordBufferSrv.Reset();
        mDepthValueOutputBuffer.Reset();
        mDepthValueOutputUav.Reset();
        mDepthValueOutputBufferCopy.Reset();

        D3D11_BUFFER_DESC coord_buf_desc;
        coord_buf_desc.Usage = D3D11_USAGE_DYNAMIC;
        coord_buf_desc.ByteWidth = sizeof(Coord) * coordinates.size();
        coord_buf_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        coord_buf_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        coord_buf_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        coord_buf_desc.StructureByteStride = sizeof(Coord);

        ThrowIfFailed(mDevice->CreateBuffer(&coord_buf_desc, nullptr, mCoordBuffer.GetAddressOf()));

        D3D11_SHADER_RESOURCE_VIEW_DESC coord_buf_srv_desc;
        coord_buf_srv_desc.Format = DXGI_FORMAT_UNKNOWN;
        coord_buf_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        coord_buf_srv_desc.Buffer.FirstElement = 0;
        coord_buf_srv_desc.Buffer.NumElements = coordinates.size();

        ThrowIfFailed(
            mDevice->CreateShaderResourceView(mCoordBuffer.Get(), &coord_buf_srv_desc, mCoordBufferSrv.GetAddressOf()));

        D3D11_BUFFER_DESC output_buffer_desc;
        output_buffer_desc.Usage = D3D11_USAGE_DEFAULT;
        output_buffer_desc.ByteWidth = sizeof(float) * coordinates.size();
        output_buffer_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        output_buffer_desc.CPUAccessFlags = 0;
        output_buffer_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        output_buffer_desc.StructureByteStride = sizeof(float);
        ThrowIfFailed(mDevice->CreateBuffer(&output_buffer_desc, nullptr, mDepthValueOutputBuffer.GetAddressOf()));

        D3D11_UNORDERED_ACCESS_VIEW_DESC output_buffer_uav_desc;
        output_buffer_uav_desc.Format = DXGI_FORMAT_UNKNOWN;
        output_buffer_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        output_buffer_uav_desc.Buffer.FirstElement = 0;
        output_buffer_uav_desc.Buffer.NumElements = coordinates.size();
        output_buffer_uav_desc.Buffer.Flags = 0;
        ThrowIfFailed(mDevice->CreateUnorderedAccessView(mDepthValueOutputBuffer.Get(), &output_buffer_uav_desc,
                                                         mDepthValueOutputUav.GetAddressOf()));

        output_buffer_desc.Usage = D3D11_USAGE_STAGING;
        output_buffer_desc.BindFlags = 0;
        output_buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ThrowIfFailed(mDevice->CreateBuffer(&output_buffer_desc, nullptr, mDepthValueOutputBufferCopy.GetAddressOf()));

        mCoordBufferSize = coordinates.size();
    }

    D3D11_MAPPED_SUBRESOURCE ms;

    if (fb.msaa_level > 1 && mComputeShaderMsaa.Get() == nullptr) {
        ThrowIfFailed(mDevice->CreateComputeShader(mComputeShaderMsaaBlob->GetBufferPointer(),
                                                   mComputeShaderMsaaBlob->GetBufferSize(), nullptr,
                                                   mComputeShaderMsaa.GetAddressOf()));
    }

    // ImGui overwrites these values, so we cannot set them once at init
    mContext->CSSetShader(fb.msaa_level > 1 ? mComputeShaderMsaa.Get() : mComputeShader.Get(), nullptr, 0);
    mContext->CSSetUnorderedAccessViews(0, 1, mDepthValueOutputUav.GetAddressOf(), nullptr);

    ThrowIfFailed(mContext->Map(mCoordBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms));
    Coord* coord_cb = (Coord*)ms.pData;
    {
        size_t i = 0;
        for (const auto& coord : coordinates) {
            coord_cb[i].x = coord.first;
            // We invert y because the gfx_pc assumes OpenGL coordinates (bottom-left corner is origin), while DX's
            // origin is top-left corner
            coord_cb[i].y = td.height - 1 - coord.second;
            ++i;
        }
    }
    mContext->Unmap(mCoordBuffer.Get(), 0);

    // The depth stencil texture can only have one mapping at a time, so unbind from the OM
    ID3D11RenderTargetView* null_arr1[1] = { nullptr };
    mContext->OMSetRenderTargets(1, null_arr1, nullptr);

    ID3D11ShaderResourceView* srvs[2] = { fb.depth_stencil_srv.Get(), mCoordBufferSrv.Get() };
    mContext->CSSetShaderResources(0, 2, srvs);

    mContext->Dispatch(coordinates.size(), 1, 1);

    mContext->CopyResource(mDepthValueOutputBufferCopy.Get(), mDepthValueOutputBuffer.Get());
    ThrowIfFailed(mContext->Map(mDepthValueOutputBufferCopy.Get(), 0, D3D11_MAP_READ, 0, &ms));
    std::unordered_map<std::pair<float, float>, uint16_t, hash_pair_ff> res;
    {
        size_t i = 0;
        for (const auto& coord : coordinates) {
            res.emplace(coord, ((float*)ms.pData)[i++] * 65532.0f);
        }
    }
    mContext->Unmap(mDepthValueOutputBufferCopy.Get(), 0);

    ID3D11ShaderResourceView* null_arr[2] = { nullptr, nullptr };
    mContext->CSSetShaderResources(0, 2, null_arr);

    return res;
}

ImTextureID GfxRenderingAPIDX11::GetTextureById(int id) {
    return mTextures[id].resource_view.Get();
}

void GfxRenderingAPIDX11::SetSrgbMode() {
    mSrgbMode = true;
}

#define RAND_NOISE "((random(float3(floor(screenSpace.xy * noise_scale), noise_frame)) + 1.0) / 2.0)"

static const char* prism_shader_item_to_str(uint32_t item, bool with_alpha, bool only_alpha, bool inputs_have_alpha,
                                            bool first_cycle, bool hint_single_element) {
    if (!only_alpha) {
        switch (item) {
            default:
            case SHADER_0:
                return with_alpha ? "float4(0.0, 0.0, 0.0, 0.0)" : "float3(0.0, 0.0, 0.0)";
            case SHADER_1:
                return with_alpha ? "float4(1.0, 1.0, 1.0, 1.0)" : "float3(1.0, 1.0, 1.0)";
            case SHADER_INPUT_1:
                return with_alpha || !inputs_have_alpha ? "input.input1" : "input.input1.rgb";
            case SHADER_INPUT_2:
                return with_alpha || !inputs_have_alpha ? "input.input2" : "input.input2.rgb";
            case SHADER_INPUT_3:
                return with_alpha || !inputs_have_alpha ? "input.input3" : "input.input3.rgb";
            case SHADER_INPUT_4:
                return with_alpha || !inputs_have_alpha ? "input.input4" : "input.input4.rgb";
            case SHADER_TEXEL0:
                return first_cycle ? (with_alpha ? "texVal0" : "texVal0.rgb")
                                   : (with_alpha ? "texVal1" : "texVal1.rgb");
            case SHADER_TEXEL0A:
                return first_cycle
                           ? (hint_single_element ? "texVal0.a"
                                                  : (with_alpha ? "float4(texVal0.a, texVal0.a, texVal0.a, texVal0.a)"
                                                                : "float3(texVal0.a, texVal0.a, texVal0.a)"))
                           : (hint_single_element ? "texVal1.a"
                                                  : (with_alpha ? "float4(texVal1.a, texVal1.a, texVal1.a, texVal1.a)"
                                                                : "float3(texVal1.a, texVal1.a, texVal1.a)"));
            case SHADER_TEXEL1A:
                return first_cycle
                           ? (hint_single_element ? "texVal1.a"
                                                  : (with_alpha ? "float4(texVal1.a, texVal1.a, texVal1.a, texVal1.a)"
                                                                : "float3(texVal1.a, texVal1.a, texVal1.a)"))
                           : (hint_single_element ? "texVal0.a"
                                                  : (with_alpha ? "float4(texVal0.a, texVal0.a, texVal0.a, texVal0.a)"
                                                                : "float3(texVal0.a, texVal0.a, texVal0.a)"));
            case SHADER_TEXEL1:
                return first_cycle ? (with_alpha ? "texVal1" : "texVal1.rgb")
                                   : (with_alpha ? "texVal0" : "texVal0.rgb");
            case SHADER_COMBINED:
                return with_alpha ? "texel" : "texel.rgb";
            case SHADER_NOISE:
                return with_alpha ? "float4(" RAND_NOISE ", " RAND_NOISE ", " RAND_NOISE ", " RAND_NOISE ")"
                                  : "float3(" RAND_NOISE ", " RAND_NOISE ", " RAND_NOISE ")";
        }
    } else {
        switch (item) {
            default:
            case SHADER_0:
                return "0.0";
            case SHADER_1:
                return "1.0";
            case SHADER_INPUT_1:
                return "input.input1.a";
            case SHADER_INPUT_2:
                return "input.input2.a";
            case SHADER_INPUT_3:
                return "input.input3.a";
            case SHADER_INPUT_4:
                return "input.input4.a";
            case SHADER_TEXEL0:
                return first_cycle ? "texVal0.a" : "texVal1.a";
            case SHADER_TEXEL0A:
                return first_cycle ? "texVal0.a" : "texVal1.a";
            case SHADER_TEXEL1A:
                return first_cycle ? "texVal1.a" : "texVal0.a";
            case SHADER_TEXEL1:
                return first_cycle ? "texVal1.a" : "texVal0.a";
            case SHADER_COMBINED:
                return "texel.a";
            case SHADER_NOISE:
                return RAND_NOISE;
        }
    }
}

bool prism_get_bool(prism::ContextTypes* value) {
    if (std::holds_alternative<int>(*value)) {
        return std::get<int>(*value) == 1;
    }
    return false;
}

#undef RAND_NOISE

prism::ContextTypes* prism_append_formula(prism::ContextTypes* _, prism::ContextTypes* a_arg,
                                          prism::ContextTypes* a_single, prism::ContextTypes* a_mult,
                                          prism::ContextTypes* a_mix, prism::ContextTypes* a_with_alpha,
                                          prism::ContextTypes* a_only_alpha, prism::ContextTypes* a_alpha,
                                          prism::ContextTypes* a_first_cycle) {
    auto c = std::get<prism::MTDArray<int>>(*a_arg);
    bool do_single = prism_get_bool(a_single);
    bool do_multiply = prism_get_bool(a_mult);
    bool do_mix = prism_get_bool(a_mix);
    bool with_alpha = prism_get_bool(a_with_alpha);
    bool only_alpha = prism_get_bool(a_only_alpha);
    bool opt_alpha = prism_get_bool(a_alpha);
    bool first_cycle = prism_get_bool(a_first_cycle);
    std::string out = "";
    if (do_single) {
        out += prism_shader_item_to_str(c.at(only_alpha, 3), with_alpha, only_alpha, opt_alpha, first_cycle, false);
    } else if (do_multiply) {
        out += prism_shader_item_to_str(c.at(only_alpha, 0), with_alpha, only_alpha, opt_alpha, first_cycle, false);
        out += " * ";
        out += prism_shader_item_to_str(c.at(only_alpha, 2), with_alpha, only_alpha, opt_alpha, first_cycle, true);
    } else if (do_mix) {
        out += "lerp(";
        out += prism_shader_item_to_str(c.at(only_alpha, 1), with_alpha, only_alpha, opt_alpha, first_cycle, false);
        out += ", ";
        out += prism_shader_item_to_str(c.at(only_alpha, 0), with_alpha, only_alpha, opt_alpha, first_cycle, false);
        out += ", ";
        out += prism_shader_item_to_str(c.at(only_alpha, 2), with_alpha, only_alpha, opt_alpha, first_cycle, true);
        out += ")";
    } else {
        out += "(";
        out += prism_shader_item_to_str(c.at(only_alpha, 0), with_alpha, only_alpha, opt_alpha, first_cycle, false);
        out += " - ";
        out += prism_shader_item_to_str(c.at(only_alpha, 1), with_alpha, only_alpha, opt_alpha, first_cycle, false);
        out += ") * ";
        out += prism_shader_item_to_str(c.at(only_alpha, 2), with_alpha, only_alpha, opt_alpha, first_cycle, true);
        out += " + ";
        out += prism_shader_item_to_str(c.at(only_alpha, 3), with_alpha, only_alpha, opt_alpha, first_cycle, false);
    }
    return new prism::ContextTypes{ out };
}

static size_t raw_numFloats = 0;

prism::ContextTypes* update_raw_floats(prism::ContextTypes* _, prism::ContextTypes* num) {
    raw_numFloats += std::get<int>(*num);
    return nullptr;
}

std::optional<std::string> dx_include_fs(const std::string& path) {
    auto init = std::make_shared<Ship::ResourceInitData>();
    init->Type = (uint32_t)Ship::ResourceType::Shader;
    init->ByteOrder = Ship::Endianness::Native;
    init->Format = RESOURCE_FORMAT_BINARY;
    auto res = static_pointer_cast<Ship::Shader>(
        Ship::Context::GetRawInstance()->GetResourceManager()->LoadResource(path, true, init));
    if (res == nullptr) {
        return std::nullopt;
    }

    auto inc = static_cast<std::string*>(res->GetRawPointer());
    return *inc;
}

std::string gfx_direct3d_common_build_shader(size_t& numFloats, const CCFeatures& cc_features,
                                             bool include_root_signature, bool three_point_filtering, bool use_srgb,
                                             bool sun_shadows, bool point_lights, bool water) {
    raw_numFloats = 4;

    prism::Processor processor;
    prism::ContextItems mContext = {
        { "SHADER_0", SHADER_0 },
        { "SHADER_INPUT_1", SHADER_INPUT_1 },
        { "SHADER_INPUT_2", SHADER_INPUT_2 },
        { "SHADER_INPUT_3", SHADER_INPUT_3 },
        { "SHADER_INPUT_4", SHADER_INPUT_4 },
        { "SHADER_INPUT_5", SHADER_INPUT_5 },
        { "SHADER_INPUT_6", SHADER_INPUT_6 },
        { "SHADER_INPUT_7", SHADER_INPUT_7 },
        { "SHADER_TEXEL0", SHADER_TEXEL0 },
        { "SHADER_TEXEL0A", SHADER_TEXEL0A },
        { "SHADER_TEXEL1", SHADER_TEXEL1 },
        { "SHADER_TEXEL1A", SHADER_TEXEL1A },
        { "SHADER_1", SHADER_1 },
        { "SHADER_COMBINED", SHADER_COMBINED },
        { "SHADER_NOISE", SHADER_NOISE },
        { "o_c", M_ARRAY(cc_features.c, int, 2, 2, 4) },
        { "o_alpha", cc_features.opt_alpha },
        { "o_fog", cc_features.opt_fog },
        { "o_texture_edge", cc_features.opt_texture_edge },
        { "o_noise", cc_features.opt_noise },
        { "o_2cyc", cc_features.opt_2cyc },
        { "o_alpha_threshold", cc_features.opt_alpha_threshold },
        { "o_invisible", cc_features.opt_invisible },
        { "o_grayscale", cc_features.opt_grayscale },
        { "o_prim_depth", cc_features.opt_prim_depth },
        { "o_textures", M_ARRAY(cc_features.usedTextures, bool, 2) },
        { "o_masks", M_ARRAY(cc_features.used_masks, bool, 2) },
        { "o_blend", M_ARRAY(cc_features.used_blend, bool, 2) },
        { "o_clamp", M_ARRAY(cc_features.clamp, bool, 2, 2) },
        { "o_inputs", cc_features.numInputs },
        { "o_do_mix", M_ARRAY(cc_features.do_mix, bool, 2, 2) },
        { "o_do_single", M_ARRAY(cc_features.do_single, bool, 2, 2) },
        { "o_do_multiply", M_ARRAY(cc_features.do_multiply, bool, 2, 2) },
        { "o_color_alpha_same", M_ARRAY(cc_features.color_alpha_same, bool, 2) },
        { "o_root_signature", include_root_signature },
        { "o_three_point_filtering", three_point_filtering },
        { "srgb_mode", use_srgb },
        { "o_sun_shadows", sun_shadows },
        { "o_point_lights", point_lights },
        { "o_water", water },
        { "append_formula", (InvokeFunc)prism_append_formula },
        { "update_floats", (InvokeFunc)update_raw_floats },
    };
    processor.populate(mContext);
    auto init = std::make_shared<Ship::ResourceInitData>();
    init->Type = (uint32_t)Ship::ResourceType::Shader;
    init->ByteOrder = Ship::Endianness::Native;
    init->Format = RESOURCE_FORMAT_BINARY;
    const char* shaderName = Fast::gfx_get_shader(cc_features.shader_id);
    std::string path = "shaders/directx/default.shader.hlsl";

    if (nullptr != shaderName) {
        path = std::string(shaderName) + ".hlsl";
    }

    auto res = static_pointer_cast<Ship::Shader>(Ship::Context::GetRawInstance()->GetResourceManager()->LoadResource(
        "shaders/directx/default.shader.hlsl", true, init));

    if (res == nullptr) {
        SPDLOG_ERROR("Failed to load default directx shader, missing f3d.o2r?");
        abort();
    }

    auto shader = static_cast<std::string*>(res->GetRawPointer());
    processor.load(*shader);
    processor.bind_include_loader(dx_include_fs);
    auto result = processor.process();
    numFloats = raw_numFloats;
    // SPDLOG_INFO("=========== DX11 SHADER ============");
    // SPDLOG_INFO(result);
    // SPDLOG_INFO("====================================");
    return result;
}
} // namespace Fast
#endif
