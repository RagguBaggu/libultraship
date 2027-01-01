#pragma once

#if defined(ENABLE_DX11) || defined(ENABLE_DX12)

#ifdef __cplusplus
#include "../interpreter.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "gfx_rendering_api.h"
#include "../BackgroundWorkers.h"
#include "gfx_direct3d11_floor_fog.h"
#include "gfx_direct3d11_grass.h"
#include "gfx_direct3d11_ice_mirror.h"
#include "gfx_direct3d11_water.h"
#include "d3d11.h"
#include "d3dcompiler.h"

namespace Fast {

struct PerFrameCB {
    uint32_t noise_frame;
    float noise_scale;
    uint32_t padding[2]; // constant buffers must be multiples of 16 bytes in size
};

struct PerDrawCB {
    struct Texture {
        uint32_t width;
        uint32_t height;
        uint32_t linear_filtering;
        uint32_t padding;
    } mTextures[SHADER_MAX_TEXTURES];
};

struct PerPrimDepthCB {
    float prim_depth;
    float _pad[3]; // 16-byte CB alignment
};

struct Coord {
    int x, y;
};

struct TextureData {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resource_view;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_state;
    uint32_t width;
    uint32_t height;
    bool linear_filtering;
};

struct FramebufferDX11 {
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> render_target_view;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_stencil_view;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depth_stencil_srv;
    uint32_t texture_id;
    bool has_depth_buffer;
    uint32_t msaa_level;
};

// Shaders for a combiner beside those for DrawTriangles. Most are compiled in the background, because that takes much
// longer than a frame. Until then the combiner is drawn without what they add.
struct ExtraShadersD3D11 {
    enum State { Waiting, Compiling, Ready, Failed };
    std::atomic<State> state = Waiting;
    bool urgent = false;
    std::string source;
    Microsoft::WRL::ComPtr<ID3DBlob> vertex_code; // for the input layout
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel; // none for plain static meshes: they use that of DrawTriangles
};

// Keeps compiled shaders in a file for the next time the game runs: compiling one takes several milliseconds. After
// Open, any thread may use it.
class CompiledShaderFile {
  public:
    using Key = std::array<uint64_t, 2>;
    static Key MakeKey(const std::string& source, const char* entry, const char* target);
    void Open(const std::string& path);
    std::vector<char> Find(const Key& key); // empty if it isn't there
    void Add(const Key& key, const void* code, size_t size);

  private:
    std::mutex mMutex;
    std::map<Key, std::vector<char>> mShaders;
    std::ofstream mFile;
};

struct ShaderProgramD3D11 {
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> input_layout;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_state;
    // Made when first needed. Static meshes, which are kept on the graphics card: [0] plain, +SUN with shadows of the
    // sun, +POINTS with point lights. +TRIANGLES is for DrawShadowedTriangles. +MIRROR has only a vertex shader, for
    // the mirror image on a floor, together with the pixel shader of the same kind without it. TRIANGLES + MIRROR
    // belongs to the shaders of DrawTriangles. +WATER has only a pixel shader, for the same kind of static mesh or
    // triangles without it, see VaryNextDraw. GROUND draws a static mesh from above, see GrassD3D11, and goes with no
    // other.
    enum { SUN = 1, POINTS = 2, TRIANGLES = 4, MIRROR = 8, WATER = 16, GROUND = 20, NUM_EXTRA_SHADERS = 21 };
    std::shared_ptr<ExtraShadersD3D11> extra_shaders[NUM_EXTRA_SHADERS];
    Microsoft::WRL::ComPtr<ID3D11InputLayout> static_input_layout;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> triangle_input_layouts[4]; // by SUN and POINTS

    uint64_t shader_id0;
    uint64_t shader_id1;
    uint8_t numInputs;
    uint8_t numFloats;
    bool usedTextures[SHADER_MAX_TEXTURES];
    std::vector<D3D11_INPUT_ELEMENT_DESC> inputs;
};

// The buffers of one static mesh.
struct StaticMeshD3D11 {
    Microsoft::WRL::ComPtr<ID3D11Buffer> vertex_buffer;
    Microsoft::WRL::ComPtr<ID3D11Buffer> index_buffer;
    UINT num_indices;
    // Bounds of every CHUNK_INDICES indices, so that a shadow map only has to draw what lies in it
    static constexpr UINT CHUNK_INDICES = 3 * 64;
    struct Chunk {
        float center[3], half[3];
    };
    std::vector<Chunk> chunks;
};

// What a shadow map holds at the moment
struct DrawnShadowMap {
    float to_clip[4][4];
    float reach;
    std::vector<ShadowCaster> casters;
};

class GfxWindowBackendDXGI;

class GfxRenderingAPIDX11 final : public GfxRenderingAPI {
  public:
    GfxRenderingAPIDX11() = default;
    ~GfxRenderingAPIDX11() override;
    GfxRenderingAPIDX11(GfxWindowBackendDXGI* backend);
    const char* GetName() override;
    int GetMaxTextureSize() override;
    GfxClipParameters GetClipParameters() override;
    void UnloadShader(struct ShaderProgram* oldPrg) override;
    void LoadShader(struct ShaderProgram* newPrg) override;
    struct ShaderProgram* CreateAndLoadNewShader(uint64_t shaderId0, uint64_t shaderId1) override;
    struct ShaderProgram* LookupShader(uint64_t shaderId0, uint64_t shaderId1) override;
    void ShaderGetInfo(struct ShaderProgram* prg, uint8_t* numInputs, bool usedTextures[2]) override;
    void ClearShaderCache() override;
    uint32_t NewTexture() override;
    void SelectTexture(int tile, uint32_t textureId) override;
    void UploadTexture(const uint8_t* rgba32Buf, uint32_t width, uint32_t height) override;
    void SetSamplerParameters(int sampler, bool linear_filter, uint32_t cms, uint32_t cmt) override;
    void SetDepthTestAndMask(bool depth_test, bool z_upd) override;
    void SetCurrentPrimDepth(float depth) override;
    void SetZmodeDecal(bool decal) override;
    void SetViewport(int x, int y, int width, int height) override;
    void SetScissor(int x, int y, int width, int height) override;
    void SetUseAlpha(bool useAlpha) override;
    void DrawTriangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris) override;
    bool SupportsStaticMeshes() override;
    uint32_t CreateStaticMesh(const StaticMeshVertex* vertices, size_t numVertices, const uint32_t* indices,
                              size_t numIndices) override;
    void DeleteStaticMesh(uint32_t id) override;
    void DrawStaticMesh(uint32_t id, const StaticMeshConstants& constants, StaticMeshCull cull) override;
    void PrepareStaticMeshShaders(bool sun) override;
    bool SupportsSunShadows() override;
    bool SupportsPointLights() override;
    void SetPointLights(const PointLightConstants& constants) override;
    bool SupportsFloorFog() override;
    void DrawFloorFog(const FloorFogDraw& draw) override;
    bool StartIceMirror(const IceMirrorDraw& draw) override;
    void MirrorNextDraw(StaticMeshCull cull, bool sky, bool only_mirrored) override;
    void LayIceMirror() override;
    std::optional<float> StartWater(const IceMirrorDraw& view) override;
    void DrawWater(const WaterDraw& draw) override;
    void VaryNextDraw(const WaterTextures& textures) override;
    void DrawOpaqueWater() override;
    void DrawWaterDrops() override;
    bool SupportsGrass() override;
    void KeepGround(const GroundMesh& mesh) override;
    void DrawGrass(const GrassDraw& draw) override;
    void GetGpuTimes(GpuTimes& times) override;
    void DrawShadowMaps(const ShadowConstants& constants,
                        const std::vector<const ShadowCaster*> (&perCascade)[SHADOW_CASCADES],
                        const MovingShadowCasters& moving) override;
    void DrawShadowedTriangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris,
                               const ShadowedTriangles& triangles) override;
    void DrawPointShadowMaps(const std::vector<PointShadowMap>& maps, const MovingShadowCasters& moving) override;
    void Init() override;
    void OnResize() override;
    void StartFrame() override;
    void EndFrame() override;
    void FinishRender() override;
    int CreateFramebuffer() override;
    void UpdateFramebufferParameters(int fb_id, uint32_t width, uint32_t height, uint32_t msaa_level,
                                     bool opengl_invertY, bool render_target, bool has_depth_buffer,
                                     bool can_extract_depth) override;
    void StartDrawToFramebuffer(int fbId, float noiseScale) override;
    void CopyFramebuffer(int fbDstId, int fbSrcId, int srcX0, int srcY0, int srcX1, int srcY1, int dstX0, int dstY0,
                         int dstX1, int dstY1) override;
    void ClearFramebuffer(bool color, bool depth) override;
    void ReadFramebufferToCPU(int fbId, uint32_t width, uint32_t height, uint16_t* rgba16Buf) override;
    void ResolveMSAAColorBuffer(int fbIdTarger, int fbIdSrc) override;
    std::unordered_map<std::pair<float, float>, uint16_t, hash_pair_ff>
    GetPixelDepth(int fb_id, const std::set<std::pair<float, float>>& coordinates) override;
    void* GetFramebufferTextureId(int fbId) override;
    void SelectTextureFb(int fbId) override;
    void DeleteTexture(uint32_t texId) override;
    void SetTextureFilter(FilteringMode mode) override;
    FilteringMode GetTextureFilter() override;
    void SetSrgbMode() override;
    ImTextureID GetTextureById(int id) override;

    PFN_D3D11_CREATE_DEVICE mDX11CreateDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> mContext;
    Microsoft::WRL::ComPtr<ID3D11Device> mDevice;
    GfxWindowBackendDXGI* mWindowBackend = nullptr;
    D3D_FEATURE_LEVEL mFeatureLevel;

  private:
    friend class IceMirrorD3D11;
    friend class WaterD3D11;
    friend class WavesD3D11;
    friend class GrassD3D11;
    void CreateDepthStencilObjects(uint32_t width, uint32_t height, uint32_t msaa_count, ID3D11DepthStencilView** view,
                                   ID3D11ShaderResourceView** srv);
    float DecalDepthBias() const;
    // Parts of DrawTriangles that static meshes need too: depth, rasterizer, textures, samplers and constants, and
    // blending.
    void ApplyDrawState();
    void ApplyBlendState();
    enum class When { Now, Soon, Later };
    const ExtraShadersD3D11* GetExtraShaders(ShaderProgramD3D11* prg, int kind, When when);
    void CompileExtraShaders(ExtraShadersD3D11& shaders, int kind);
    const ExtraShadersD3D11* GetStaticShaders(ShaderProgramD3D11* prg, int kind);
    ID3D11InputLayout* GetStaticInputLayout(ShaderProgramD3D11* prg, const ExtraShadersD3D11& shaders);
    const ExtraShadersD3D11* GetTriangleShaders(ShaderProgramD3D11* prg, bool sun, bool points,
                                                ID3D11InputLayout** input_layout);
    Microsoft::WRL::ComPtr<ID3DBlob> CompileShader(const std::string& source, const char* entry, const char* target);
    void CreateShadowResources();
    static StaticMeshConstants ShadowedTriangleConstants(uint8_t shade_inputs, uint32_t lights);
    void SetCull(StaticMeshCull cull);
    void ForgetDrawState();
    template <class Draw> void TimeMirror(const Draw& draw);

    HMODULE mDX11Module;

    HMODULE mCompilerModule;
    pD3DCompile mD3dCompile;
    HRESULT(WINAPI* mD3dCreateBlob)(SIZE_T, ID3DBlob**);
    CompiledShaderFile mCompiledShaders;

    uint32_t mMsaaNumQualityLevels[D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT];

    Microsoft::WRL::ComPtr<ID3D11RasterizerState> mRasterizerState;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> mCulledRasterizerStates[2]; // the same, leaving out front or back
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> mDepthStencilState;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mVertexBuffer;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mPerFrameCb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mPerDrawCb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mPerPrimDepthCb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mStaticMeshCb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mPointLightCb;         // made when first needed
    PointLightConstants mPointLightValues;                      // what is in it
    Microsoft::WRL::ComPtr<ID3D11Buffer> mShadowedVertexBuffer; // the second one of DrawShadowedTriangles, as well

    // Shadows of the sun or moon, made when first needed
    struct {
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> targets[SHADOW_CASCADES];
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> maps;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> moving_targets[MOVING_SHADOW_CASCADES];
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> moving_maps;
        DrawnShadowMap drawn[SHADOW_CASCADES];
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler; // compares with the maps
        Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> cutout_shader;
        Microsoft::WRL::ComPtr<ID3D11InputLayout> mesh_layout;
        Microsoft::WRL::ComPtr<ID3D11InputLayout> triangle_layout;
        Microsoft::WRL::ComPtr<ID3D11Buffer> receiver_cb; // ShadowConstants
        Microsoft::WRL::ComPtr<ID3D11Buffer> caster_cb;
        Microsoft::WRL::ComPtr<ID3D11Buffer> triangles;
        UINT triangles_size = 0;
        D3D11_VIEWPORT old_viewport;
        D3D11_RECT old_scissor;
    } mShadows;
    // Shadows of point lights, made when first needed. They share the shaders and buffers above.
    struct {
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> targets[POINT_SHADOW_MAPS];
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> maps;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> moving_targets[POINT_SHADOW_MAPS];
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> moving_maps;
        DrawnShadowMap drawn[POINT_SHADOW_MAPS];
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth;
    } mPointShadows;
    void CreateShadowMaps(DXGI_FORMAT texture_format, DXGI_FORMAT depth_format, DXGI_FORMAT view_format, UINT size,
                          UINT count, Microsoft::WRL::ComPtr<ID3D11DepthStencilView>* targets,
                          Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& maps);
    void UploadBuffer(ID3D11Buffer* buffer, const void* data, size_t size);
    void StartShadowMaps(UINT size, ID3D11RasterizerState* rasterizer, ID3D11DepthStencilState* depth);
    bool SetCasterTexture(int64_t number);
    void DrawChunksInMap(const StaticMeshD3D11& mesh, const float (&world)[3][4], const float (&to_clip)[4][4],
                         float reach);
    void DrawStaticShadows(DrawnShadowMap& drawn, ID3D11DepthStencilView* target, float farthest, float reach,
                           const float (&to_clip)[4][4], const std::vector<const ShadowCaster*>& casters);
    void UploadMovingShadows(const MovingShadowCasters& moving);
    void DrawMovingShadows(ID3D11DepthStencilView* target, float farthest, const float (&to_clip)[4][4],
                           const MovingShadowCasters& moving, size_t first, size_t count);
    void EndShadowMaps();

    // Measures how long the graphics card needs. The answers arrive some frames later.
    struct {
        struct {
            Microsoft::WRL::ComPtr<ID3D11Query> clock, start, end, shadows_start, shadows_end, fog_start, fog_end,
                mirror_start, mirror_end, grass_start, grass_end;
            bool pending = false, shadows = false, fog = false, mirror = false, grass = false;
        } frames[4];
        int current = 0;
        bool running = false;
        GpuTimes times; // smoothed
    } mGpuTimer;
    void StartGpuTimer();
    void StopGpuTimer();
    void StartShadowTimer();
    void StopShadowTimer();
    Microsoft::WRL::ComPtr<ID3D11Buffer> mCoordBuffer;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mCoordBufferSrv;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mDepthValueOutputBuffer;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mDepthValueOutputBufferCopy;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> mDepthValueOutputUav;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> mComputeShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> mComputeShaderMsaa;
    Microsoft::WRL::ComPtr<ID3DBlob> mComputeShaderMsaaBlob;
    size_t mCoordBufferSize;

#if DEBUG_D3D
    Microsoft::WRL::ComPtr<ID3D11Debug> debug;
#endif

    PerFrameCB mPerFrameCbData;
    PerDrawCB mPerDrawCbData;
    PerPrimDepthCB mPerPrimDepthCbData;

    std::map<std::pair<uint64_t, uint32_t>, struct ShaderProgramD3D11> mShaderProgramPool;

    std::unordered_map<uint32_t, StaticMeshD3D11> mStaticMeshes;
    uint32_t mNextStaticMesh = 1;

    std::vector<struct TextureData> mTextures;
    int mCurrentTile;
    uint32_t mCurrentTextureIds[SHADER_MAX_TEXTURES] = {};

    std::vector<FramebufferDX11> mFrameBuffers;

    // Current state

    struct ShaderProgramD3D11* mShaderProgram;

    int32_t mRenderTargetHeight;
    int mCurrentFramebuffer;
    D3D11_VIEWPORT mViewport = {};
    D3D11_RECT mScissor = {};
    uint64_t mPicture = 0; // goes up with every one
    FilteringMode mCurrentFilterMode = FILTER_NONE;

    // Previous states (to prevent setting states needlessly)

    struct ShaderProgramD3D11* mLastShaderProgram = nullptr;
    uint32_t mLastVertexBufferStride = 0;
    Microsoft::WRL::ComPtr<ID3D11BlendState> mLastBlendState = nullptr;
    Microsoft::WRL::ComPtr<ID3D11BlendState> mAddingBlendState = nullptr; // see SetAddsLight
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mLastResourceViews[SHADER_MAX_TEXTURES] = { nullptr, nullptr };
    Microsoft::WRL::ComPtr<ID3D11SamplerState> mLastSamplerStates[SHADER_MAX_TEXTURES] = { nullptr, nullptr };

    D3D_PRIMITIVE_TOPOLOGY mLastPrimitaveTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    StaticMeshCull mLastCull = StaticMeshCull::None; // one of the rasterizer states is set, see SetCull

    // Cached staging texture for ReadFramebufferToCPU — avoids CreateTexture2D/Release per frame
    Microsoft::WRL::ComPtr<ID3D11Texture2D> mReadbackStaging;
    uint32_t mReadbackStagingW = 0;
    uint32_t mReadbackStagingH = 0;

    std::unique_ptr<FloorFogD3D11> mFloorFog; // made when first needed

    std::unique_ptr<IceMirrorD3D11> mIceMirror; // the same
    std::unique_ptr<WaterD3D11> mWater;
    std::unique_ptr<GrassD3D11> mGrass;
    struct {
        bool on = false; // the next draw is kept for the mirror image
        StaticMeshCull cull;
        bool sky, only_mirrored;
    } mMirrorNext;
    WaterTextures mVaryNext; // the same for VaryNextDraw
    bool StartVaried(int kind);
    void EndVaried();

    // The last member, so that they stop before anything they use is gone
    BackgroundWorkers mShaderWorkers{ 4,
                                      []() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); } };
};

// Another file with shaders. None if it is missing
std::optional<std::string> dx_include_fs(const std::string& path);

std::string gfx_direct3d_common_build_shader(size_t& numFloats, const CCFeatures& cc_features,
                                             bool include_root_signature, bool three_point_filtering, bool use_srgb,
                                             bool sun_shadows = false, bool point_lights = false, bool water = false);
} // namespace Fast
#endif
#endif
