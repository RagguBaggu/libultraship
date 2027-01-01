#pragma once

#ifdef ENABLE_DX11

#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

#include <wrl/client.h>
#include <d3d11.h>

#include "fast/backends/gfx_rendering_api.h"
#include "fast/ice_mirror.h"

namespace Fast {

class GfxRenderingAPIDX11;
struct ShaderProgramD3D11;

// The mirror image on a level floor. While the game's picture is drawn, this keeps what a mirror could show: the
// corners, already in the picture's coordinates, and the state that goes with them. A mirror only turns those upside
// down, so the processor doesn't have to work out anything twice.
class IceMirrorD3D11 {
  public:
    // For the vertex shaders of the mirror image: the same source, but what they put out is turned upside down.
    static std::string MirrorVertexShaders(std::string source);

    explicit IceMirrorD3D11(GfxRenderingAPIDX11& api);

    // Called once per picture, before anything is kept. False: there will be no mirror image in this picture.
    bool Start(const IceMirrorDraw& draw);
    // Lays the image of what was kept so far onto the floor. The state of the device context is changed afterwards.
    void Lay();

    // The shaders for what is drawn
    struct Shaders {
        int kind; // for ShaderProgramD3D11::extra_shaders, without MIRROR
        ID3D11PixelShader* pixel;
        ID3D11InputLayout* input;
    };
    // Where corners were put
    struct Place {
        ID3D11Buffer* buffers[2];
        UINT offsets[2];
    };
    // Keeps triangles. Their corners are put where they can be drawn from right away. False: there is no room for them.
    bool KeepTriangles(const Shaders& shaders, StaticMeshCull cull, bool sky, const float* corners, size_t triangles,
                       const ShadowedTriangles* shadowed, Place& place);
    void KeepMesh(const Shaders& shaders, StaticMeshCull cull, bool sky, uint32_t mesh,
                  const StaticMeshConstants& constants);
    // Before the shader programs are deleted
    void Forget();

  private:
    friend class WaterD3D11; // It shows the same image.
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

    struct Kept {
        ShaderProgramD3D11* program;
        Shaders shaders;
        ID3D11BlendState* blend;
        uint8_t depth; // 1 = is tested, 2 = is written, 4 = decal
        StaticMeshCull cull;
        bool sky;
        uint8_t shadeInputs; // these two only for triangles with shadows or lights, see ShadowedTriangles
        uint32_t lights;
        uint32_t mesh;      // 0 = triangles
        uint32_t constants; // where those of the mesh are
        UINT offsets[2], strides[2];
        UINT corners;
        size_t textureSizes; // where those for the three point filter are
        D3D11_VIEWPORT viewport;
        D3D11_RECT scissor;
        ComPtr<ID3D11ShaderResourceView> textures[SHADER_MAX_TEXTURES];
        ComPtr<ID3D11SamplerState> samplers[SHADER_MAX_TEXTURES];
    };
    struct Corners {
        ComPtr<ID3D11Buffer> buffer;
        UINT size = 0, used = 0;
        bool full = false; // the next one has to be larger
    };
    // What was kept in a part of the picture
    struct Part {
        std::vector<Kept> kept;
        std::vector<StaticMeshConstants> constants;
        std::vector<uint8_t> textureSizes;
        Corners corners[2];
        IceMirrorDraw view;
        uint64_t picture = 0; // in which it was kept
        void Clear();
    };
    struct LayShaders {
        std::atomic<int> state = 0; // 1 = ready, -1 = failed
        ComPtr<ID3D11VertexShader> vertex;
        ComPtr<ID3D11PixelShader> nearness, lay;
    };
    struct TurnConstants;
    struct LayConstants;

    LayShaders& GetLayShaders(uint32_t samples);
    void MakeTargets(uint32_t width, uint32_t height);
    void MakeNoise();
    void MakeStates();
    void Prepare(Part& part);
    UINT Put(Corners& corners, const void* data, UINT size);
    Kept& Add(const Shaders& shaders, StaticMeshCull cull, bool sky);
    void DrawPart(const Part& part);
    void DrawImage();
    bool MakeImage();
    void UploadLayConstants();
    ID3D11DepthStencilState* DepthState(uint8_t depth);
    ID3D11RasterizerState* Rasterizer(bool decal, StaticMeshCull cull);

    GfxRenderingAPIDX11& mApi;
    std::string mSource;

    Part mBefore;          // this picture until the image is made
    Part mAfter[2];        // and after it, for the next one
    int mCurrentAfter = 0; // which of them is being filled
    bool mMade = false, mLaid = false;

    // What is set while the image is drawn
    ID3D11ShaderResourceView* mTextures[SHADER_MAX_TEXTURES] = {};
    ID3D11SamplerState* mTextureSamplers[SHADER_MAX_TEXTURES] = {};

    // The image
    uint32_t mWidth = 0, mHeight = 0;
    ComPtr<ID3D11Texture2D> mDrawn, mImage; // with several samples, and without but with smaller versions
    ComPtr<ID3D11RenderTargetView> mTarget, mNearTarget;
    ComPtr<ID3D11ShaderResourceView> mImageView, mDepthView, mNearView;
    ComPtr<ID3D11DepthStencilView> mDepth;

    std::unordered_map<uint32_t, LayShaders> mLayShaders; // by the samples of the picture
    ComPtr<ID3D11ShaderResourceView> mNoise;
    ComPtr<ID3D11Buffer> mTurnConstants, mPointLights, mLayConstants;
    ComPtr<ID3D11SamplerState> mSamplers[2];
    ComPtr<ID3D11BlendState> mBlend;
    ComPtr<ID3D11DepthStencilState> mDepthStates[8];
    ComPtr<ID3D11RasterizerState> mRasterizers[2][3]; // [1] for decals
    float mDecalBias = 0.0f;
};

} // namespace Fast
#endif
