#pragma once

#ifdef ENABLE_DX11

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <wrl/client.h>
#include <d3d11.h>

#include "fast/grass.h"

namespace Fast {

class GfxRenderingAPIDX11;
struct ShaderProgramD3D11;

// Grass, see fast/grass.h
class GrassD3D11 {
  public:
    explicit GrassD3D11(GfxRenderingAPIDX11& api);
    ~GrassD3D11();

    // For the shaders that draw the ground from above: the same source, with VSGround and PSGround added
    static std::string GroundShaders(std::string source);

    // A mesh of the room that may be part of the ground, with the current state of the renderer
    void KeepGround(const GroundMesh& mesh);
    void DropGround(uint32_t mesh); // before it is deleted
    void Forget();                  // before the shader programs are deleted
    // Everything solid is in the picture. The state of the device context is changed if this returns true.
    bool Draw(const GrassDraw& draw);

  private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

    struct Target {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11ShaderResourceView> view;
    };
    struct DepthTarget {
        ComPtr<ID3D11DepthStencilView> target;
        ComPtr<ID3D11ShaderResourceView> view;
    };
    struct Ground;
    struct FloorConstants;
    struct StirConstants;
    struct BladeConstants;

    Target MakeTarget(DXGI_FORMAT format, UINT size, bool mips);
    DepthTarget MakeDepthTarget(UINT size);
    ComPtr<ID3D11Buffer> MakeBuffer(UINT size, UINT kind);
    ComPtr<ID3D11ShaderResourceView> MakePicture(DXGI_FORMAT format, UINT size, const void* pixels, UINT pixelSize);
    void MakeStates();
    void MakeMaps();
    void MakeNoise();
    void MakeClumps();
    void MakeBlades();
    void CompileShaders();

    void CheckPlace();
    bool NeedsMap(const GrassDraw& draw);
    void DrawMap();
    void MakeLayer(int layer);
    void DrawLayer(int layer, FloorConstants& constants);
    void DrawFloor(int layer, const FloorConstants& constants);
    void DrawGround(const Ground& ground);
    void Stir();
    void DrawBlades(const GrassDraw& draw);

    GfxRenderingAPIDX11& mApi;

    std::vector<Ground> mGround;                    // what is painted on it lies behind the ground itself
    std::unordered_map<uint32_t, size_t> mGroundOf; // by mesh
    uint32_t mGroundVersion = 0;                    // of the floor that belongs to them
    bool mGroundChanged = false;

    // The map of the ground. The second layer is grass below grass, and the same as the first where there is none.
    struct Layer {
        Target colors, normals;
        DepthTarget depth, floor;
    };
    Layer mLayers[GRASS_LAYERS];
    bool mHasMap = false, mHasBelow = false;
    float mMapWidth = 0.0f, mMapMiddle[2] = {}, mMapTop = 0.0f, mMapHeight = 1.0f;
    uint32_t mMapVersion = 0;   // of the floor in it
    uint64_t mMapPicture = 0;   // when it was drawn
    float mGrown = 0.0f;        // 0 to 1: how far the grass has come out
    double mGrownSeconds = 0.0; // when that was
    ComPtr<ID3D11Buffer> mFloorCorners;
    uint32_t mFloorVersion = 0;                  // what is in it
    UINT mCorners[3] = {}, mFirstCorner[3] = {}; // of each kind, see GrassFloor

    // The map around Link
    Target mBend[2], mMark[2];
    int mNow = 0;
    float mWas[2] = { 1e9f, 1e9f }; // where Link was at the last step
    int64_t mSteps = 0;             // the time of the maps
    bool mStirred = false;          // there is something in them
    uint64_t mPicture = 0;
    struct Place {
        float x, z;
    };
    std::unordered_map<int32_t, Place> mPlaces; // of the bodies in the last picture
    std::vector<GrassCut> mBlasts;

    std::vector<GrassSquare> mSquares[GRASS_LEVELS];
    std::atomic<int> mShaderState = 0; // 1 = ready, -1 = failed
    ComPtr<ID3D11VertexShader> mFloorShader, mWhole, mBladeCorners;
    ComPtr<ID3D11PixelShader> mBelow, mJoin, mCover, mStir, mBlade;
    ComPtr<ID3D11InputLayout> mFloorInput, mSquareInput;
    ComPtr<ID3D11Buffer> mFloorConstants, mStirConstants, mBladeConstants, mGroundConstants, mSquareBuffer,
        mBladeIndices;
    UINT mBladeFirst[GRASS_LEVELS] = {}, mBladeCount[GRASS_LEVELS] = {};
    ComPtr<ID3D11ShaderResourceView> mNoise, mClumps;
    ComPtr<ID3D11SamplerState> mEnds, mRepeats;
    ComPtr<ID3D11RasterizerState> mRasterizer, mLayerRasterizer;
    ComPtr<ID3D11DepthStencilState> mNoDepth, mWriteDepth, mTestDepth;
    ComPtr<ID3D11BlendState> mLayerBlend;
};

} // namespace Fast
#endif
