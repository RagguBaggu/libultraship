#pragma once

#ifdef ENABLE_DX11

#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include <wrl/client.h>
#include <d3d11.h>

#include "fast/ice_mirror.h"
#include "fast/water.h"
#include "gfx_direct3d11_waves.h"

namespace Fast {

class GfxRenderingAPIDX11;

// Reflections on water, see fast/water.h. The mirror image itself is made by IceMirrorD3D11.
class WaterD3D11 {
  public:
    explicit WaterD3D11(GfxRenderingAPIDX11& api);

    // Called once per picture, when the camera is set. Returns the height for the mirror image: the one of which most
    // could be seen. Nothing if no water was in view.
    std::optional<float> Start(const IceMirrorDraw& view);
    // Lays the reflections over water that has just been drawn, or that will be there when everything solid is, for
    // opaque water. The state of the device context is changed afterwards, unless this returns false.
    bool Draw(const WaterDraw& draw);
    // Everything solid has been drawn. The state is changed if this returns true.
    bool DrawOpaque();
    // For a draw whose pixel shader is of the kind WATER: sets its constants, and textures and samplers that are smooth
    // in the distance, too
    void SetTextures(const WaterTextures& textures);
    // The drops of splashes. The state is changed if this returns true.
    bool DrawDrops();

  private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

    // How much of the water at one height can be seen is counted by the graphics card. The answer arrives some
    // pictures later.
    struct Count {
        ComPtr<ID3D11Query> query;
        float height;
    };
    struct Counts {
        std::vector<Count> counts;
        size_t used = 0;
        float whole = 0.0f; // so many samples the picture has
        bool pending = false;
    };
    struct Seen {
        float height;
        uint64_t samples;
    };
    struct WaterConstants;

    void MakeStates();
    void CompileShaders();
    void ReadCounts();
    void ChooseHeight(const std::vector<Seen>& seen, float whole);
    void DrawNow(const WaterDraw& draw);
    UINT Put(const std::vector<WaterCorner>& corners);

    GfxRenderingAPIDX11& mApi;
    WavesD3D11 mWaves;
    IceMirrorDraw mView;
    uint64_t mPicture = 0; // the one that mView belongs to

    // Which height the mirror image is for
    std::optional<float> mHeight;
    int mUnseen = 0; // so many answers in a row said that there is no water to be seen
    Counts mCounts[8];
    int mCurrentCounts = 0;

    float mShown = 0.0f; // 0 to 1: the reflections appear softly
    std::chrono::steady_clock::time_point mLastStart{};

    struct OpaqueWater {
        WaterDraw draw;
        std::vector<WaterCorner> corners;
    };
    std::vector<OpaqueWater> mOpaque; // waits for DrawOpaque
    size_t mNumOpaque = 0;
    std::vector<std::vector<WaterCorner>> mGroups; // by height
    std::vector<float> mHeights;

    std::atomic<int> mShaderState = 0; // 1 = ready, -1 = failed
    ComPtr<ID3D11VertexShader> mVertexShader;
    ComPtr<ID3D11PixelShader> mPixelShader;
    ComPtr<ID3D11InputLayout> mInput;
    ComPtr<ID3D11Buffer> mCorners, mConstants;
    UINT mCornersSize = 0, mCornersUsed = 0;
    ComPtr<ID3D11SamplerState> mRippleSampler;
    ComPtr<ID3D11DepthStencilState> mDepth;
    ComPtr<ID3D11BlendState> mBlend;
    ComPtr<ID3D11RasterizerState> mRasterizer;
    float mBias = 0.0f;

    // Copies of the textures of water in all sizes. The game only has the largest one, which flickers in the distance.
    struct SmoothTexture {
        ComPtr<ID3D11Texture2D> from; // keeps its address from being used again
        ComPtr<ID3D11ShaderResourceView> view;
        uint64_t picture; // the last one that needed it
    };
    std::unordered_map<ID3D11Texture2D*, SmoothTexture> mSmooth;
    ComPtr<ID3D11SamplerState> mSmoothSamplers[2][3][3]; // sharp or soft when close, how it repeats along s and t
    ComPtr<ID3D11Buffer> mTextureConstants;
};

} // namespace Fast
#endif
