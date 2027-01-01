#pragma once

#ifdef ENABLE_DX11

#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>

#include <wrl/client.h>
#include <d3d11.h>

#include "fast/ice_mirror.h"
#include "fast/water.h"
#include "fast/water_waves.h"

namespace Fast {

class GfxRenderingAPIDX11;

// Waves on water and the drops of splashes, see fast/water_waves.h
class WavesD3D11 {
  public:
    explicit WavesD3D11(GfxRenderingAPIDX11& api);
    ~WavesD3D11();

    // Moves the waves on to the time of this picture. The state of the device context is changed if this returns true.
    bool Update();
    // Water that is in the picture. In the next one, its waves go where it flows.
    void AddWater(const WaterCorner* corners, size_t count);
    // The slopes of the water, or nullptr while it is calm, see PSSlopes in shaders/directx/waves.shader.hlsl
    ID3D11ShaderResourceView* Map() const;
    bool IsReady() const;
    // The state is changed if this returns true.
    bool DrawDrops(const IceMirrorDraw& view);

  private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

    struct Target {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11ShaderResourceView> view;
    };
    struct Constants;
    struct Source;
    struct DropCorner;
    struct FlowCorner {
        float place[2], flow[2];
    };

    Target MakeTarget(DXGI_FORMAT format, UINT size, bool mips);
    ComPtr<ID3D11Buffer> MakeBuffer(UINT size, UINT kind);
    void MakeStates();
    void CompileShaders();
    void DrawBanks();
    void DrawFlow();
    void FindSources(double from, double to, float share, float before, std::vector<Source>& sources);
    void Step(const std::vector<Source>& sources);
    void Upload(const std::vector<Source>& sources);
    void DrawWhole(ID3D11PixelShader* shader, const Target& from, const Target& target);
    void Forget();

    GfxRenderingAPIDX11& mApi;
    DXGI_FORMAT mFormat;
    std::unique_ptr<Constants> mValues;

    Target mWaves[2]; // the last step in [mNow], the one before in the other
    int mNow = 0;
    Target mCarried; // the last step, moved to where the water has flowed since
    Target mBanks, mSlopes, mFlow;
    std::vector<FlowCorner> mFlowCorners; // of the triangles that flow
    bool mFlows = false;                  // There are some near Link, and mFlow has them.
    uint32_t mBankVersion = 0;
    float mBanksHere[2]{};
    uint64_t mPicture = 0;

    bool mCalm = true;      // nothing moves on the map
    double mCalmFrom = 0.0; // It will be calm by then, if nothing else happens.
    int64_t mSteps = 0;     // since the time 0 of the game
    double mSeconds = -1.0;
    float mHere[2]{};
    struct Place {
        float x, z, deep;
    };
    std::unordered_map<int32_t, Place> mPlaces; // of the bodies in the last picture

    std::atomic<int> mShaderState = 0; // 1 = ready, -1 = failed
    ComPtr<ID3D11VertexShader> mWhole, mBankCorners, mFlowPlaces, mSourceCorners, mDropCorners;
    ComPtr<ID3D11PixelShader> mBank, mFlowShader, mCarry, mStep, mSource, mMakeSlopes, mDrop;
    ComPtr<ID3D11InputLayout> mBankInput, mFlowInput, mDropInput;
    ComPtr<ID3D11Buffer> mConstants, mBankBuffer, mFlowBuffer, mDropBuffer;
    ComPtr<ID3D11BlendState> mLeast, mAdd, mBlend;
    ComPtr<ID3D11RasterizerState> mRasterizer;
    ComPtr<ID3D11DepthStencilState> mNoDepth, mDepth;
    ComPtr<ID3D11SamplerState> mFlowSampler;
};

} // namespace Fast
#endif
