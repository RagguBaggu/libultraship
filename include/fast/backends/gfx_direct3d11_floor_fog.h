#pragma once

#ifdef ENABLE_DX11

#include <atomic>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include <wrl/client.h>
#include <d3d11.h>

#include "fast/BackgroundWorkers.h"
#include "fast/floor_fog.h"

namespace Fast {

// Draws the fog on the floor, see shaders/directx/floor_fog.shader.hlsl. It changes the state of the device context:
// the caller puts its own back afterwards.
class FloorFogD3D11 {
  public:
    using Compile = std::function<Microsoft::WRL::ComPtr<ID3DBlob>(const std::string& source, const char* entry,
                                                                   const char* target)>;

    struct Picture {
        ID3D11RenderTargetView* target;
        ID3D11ShaderResourceView* depth;
        uint32_t width, height, samples;
        D3D11_VIEWPORT view;
        ID3D11RasterizerState* rasterizer; // for the last pass: it keeps to the scissor
    };

    // The shaders are compiled by the workers. They have to stop before this goes away.
    FloorFogD3D11(ID3D11Device* device, ID3D11DeviceContext* context, std::string source, Compile compile,
                  BackgroundWorkers& workers);
    // Draws nothing until the shaders are ready.
    void Draw(const FloorFogDraw& draw, const Picture& picture);

  private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    struct Constants;
    struct Map {
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11ShaderResourceView> view;
        uint32_t width = 0, height = 0;
    };
    struct Part { // in pixels
        int left, top, right, bottom;
    };
    // Two maps: one is drawn from what the other one holds.
    struct Maps {
        Map now, next;
        void Swap() {
            std::swap(now, next);
        }
    };
    enum Pass { AIR, PRESSURE, FLOW, FOG, MARCH, SMOOTH, NUM_PASSES };
    // Those that read the depth of the picture, for one kind of edge smoothing
    struct DepthShaders {
        std::atomic<bool> ready = false;
        ComPtr<ID3D11PixelShader> depth, blend;
    };

    Map MakeMap(uint32_t width, uint32_t height, DXGI_FORMAT format);
    ComPtr<ID3D11PixelShader> MakePixelShader(const std::string& source, const char* entry);
    void Prepare();
    DepthShaders& GetDepthShaders(uint32_t samples);
    void Run(ID3D11PixelShader* shader, const Map& target, std::initializer_list<ID3D11ShaderResourceView*> maps,
             const Part* part = nullptr);
    void Upload(const Constants& constants);
    void Stir(const FloorFogDraw& draw, Constants& constants);
    void Step(Constants& constants);
    void UpdateGround(const FloorFogDraw& draw);

    ID3D11Device* mDevice;
    ID3D11DeviceContext* mContext;
    const std::string mSource;
    const Compile mCompile;
    BackgroundWorkers& mWorkers;

    // Made in the background
    std::atomic<bool> mReady = false;
    ComPtr<ID3D11VertexShader> mVertexShader;
    ComPtr<ID3D11PixelShader> mShaders[NUM_PASSES];
    ComPtr<ID3D11ShaderResourceView> mNoise;
    std::unordered_map<uint32_t, DepthShaders> mDepthShaders;

    ComPtr<ID3D11Buffer> mConstants;
    ComPtr<ID3D11SamplerState> mSamplers[2];
    ComPtr<ID3D11RasterizerState> mRasterizer;
    ComPtr<ID3D11DepthStencilState> mNoDepth;
    ComPtr<ID3D11BlendState> mBlend;

    struct {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        uint32_t version = 0;
        float base = 0.0f; // height that the map starts from
    } mGrounds[FLOOR_FOG_AREAS];

    Maps mAir, mPressure, mFog;
    double mSeconds = -1.0; // when it was stirred last
    float mHere[2] = {};
    std::unordered_map<int32_t, std::pair<float, float>> mPlaces; // where the bodies were then

    Map mHalfDepth, mHalfFog[2];
};

} // namespace Fast
#endif
