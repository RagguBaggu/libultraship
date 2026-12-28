#pragma once

#include <stdint.h>

#include <unordered_map>
#include <set>
#include "imconfig.h"

namespace Fast {
struct ShaderProgram;

struct GfxClipParameters {
    bool z_is_from_0_to_1;
    bool invertY;
};

// Static meshes: geometry that is uploaded once and then drawn with one call per frame. The interpreter decides what
// becomes a mesh (see DrawStaticRun and docs/STATIC_GEOMETRY.md), the backend keeps the buffers and draws them.

// A vertex of a mesh that stays on the graphics card, in model space.
struct StaticMeshVertex {
    float pos[3];
    float uv[2]; // N64 texture coordinates, after the RSP texture scale
    uint8_t color[4]; // red, green, blue and alpha, or with G_LIGHTING a normal in the first three as signed bytes
};

constexpr int MAX_STATIC_MESH_LIGHTS = 8;

// What the static vertex shader needs for one draw. The shaders read this as an array of float4: keep the layout
// in step with uStatic in shaders/opengl/default.shader.glsl and static_mesh in shaders/directx/default.shader.hlsl.
struct StaticMeshConstants {
    float clip[4][4];   // clip x, y, z and w, each as dot(float4(pos, 1), clip[i])
    float fogZ[4];      // clip z before any change of range, for the fog
    float fogParams[4]; // multiplier, offset, 1 = alpha comes from the fog, 1 = that alpha is the fog factor
    float fogColor[4];
    float grayscale[4];
    float uv[2][4];         // per texture: scale s, t and offset s, t
    float texClamp[2][4];   // per texture: s, t
    float input[7][4];      // combiner inputs that are the same for the whole draw
    float inputShade[7][4]; // 1 where the input is the vertex colour instead
    float ambient[4];       // 0 to 255; 1 + number of lights, or 0 if the vertices carry colours instead of normals
    float lightDir[MAX_STATIC_MESH_LIGHTS][4];   // in model space, scaled for normals from -128 to 127
    float lightColor[MAX_STATIC_MESH_LIGHTS][4]; // 0 to 255
};
static_assert(sizeof(StaticMeshConstants) == 43 * 4 * sizeof(float));

// Which side is left out. The interpreter otherwise does this itself for each triangle.
enum class StaticMeshCull { None, Front, Back };

enum FilteringMode { FILTER_THREE_POINT, FILTER_LINEAR, FILTER_NONE };

// A hash function used to hash a: pair<float, float>
struct hash_pair_ff {
    size_t operator()(const std::pair<float, float>& p) const {
        const auto hash1 = std::hash<float>{}(p.first);
        const auto hash2 = std::hash<float>{}(p.second);

        // If hash1 == hash2, their XOR is zero.
        return (hash1 != hash2) ? hash1 ^ hash2 : hash1;
    }
};

class GfxRenderingAPI {
  public:
    virtual ~GfxRenderingAPI() = default;
    virtual const char* GetName() = 0;
    virtual int GetMaxTextureSize() = 0;
    virtual GfxClipParameters GetClipParameters() = 0;
    virtual void UnloadShader(ShaderProgram* oldPrg) = 0;
    virtual void LoadShader(ShaderProgram* newPrg) = 0;
    virtual void ClearShaderCache() = 0;
    virtual ShaderProgram* CreateAndLoadNewShader(uint64_t shaderId0, uint64_t shaderId1) = 0;
    virtual ShaderProgram* LookupShader(uint64_t shaderId0, uint64_t shaderId1) = 0;
    virtual void ShaderGetInfo(ShaderProgram* prg, uint8_t* numInputs, bool usedTextures[2]) = 0;
    virtual uint32_t NewTexture() = 0;
    virtual void SelectTexture(int tile, uint32_t textureId) = 0;
    virtual void UploadTexture(const uint8_t* rgba32Buf, uint32_t width, uint32_t height) = 0;
    virtual void SetSamplerParameters(int sampler, bool linear_filter, uint32_t cms, uint32_t cmt) = 0;
    virtual void SetDepthTestAndMask(bool depth_test, bool z_upd) = 0;
    virtual void SetZmodeDecal(bool decal) = 0;
    virtual void SetViewport(int x, int y, int width, int height) = 0;
    virtual void SetScissor(int x, int y, int width, int height) = 0;
    virtual void SetUseAlpha(bool useAlpha) = 0;
    virtual void DrawTriangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris) = 0;

    // Meshes that stay on the graphics card. A backend without support keeps these defaults, and the interpreter
    // then sends the triangles through DrawTriangles.
    virtual bool SupportsStaticMeshes() {
        return false;
    }
    // Returns an id, never 0.
    virtual uint32_t CreateStaticMesh(const StaticMeshVertex* vertices, size_t numVertices, const uint32_t* indices,
                                      size_t numIndices) {
        return 0;
    }
    virtual void DeleteStaticMesh(uint32_t id) {
    }
    // Draws with the loaded shader program, the selected textures and the current depth and blend state.
    virtual void DrawStaticMesh(uint32_t id, const StaticMeshConstants& constants, StaticMeshCull cull) {
    }
    virtual void Init() = 0;
    virtual void OnResize() = 0;
    virtual void StartFrame() = 0;
    virtual void EndFrame() = 0;
    virtual void FinishRender() = 0;
    virtual int CreateFramebuffer() = 0;
    virtual void UpdateFramebufferParameters(int fb_id, uint32_t width, uint32_t height, uint32_t msaa_level,
                                             bool opengl_invertY, bool render_target, bool has_depth_buffer,
                                             bool can_extract_depth) = 0;
    virtual void StartDrawToFramebuffer(int fbId, float noiseScale) = 0;
    virtual void CopyFramebuffer(int fbDstId, int fbSrcId, int srcX0, int srcY0, int srcX1, int srcY1, int dstX0,
                                 int dstY0, int dstX1, int dstY1) = 0;
    virtual void ClearFramebuffer(bool color, bool depth) = 0;
    virtual void ClearDepthRegion(int x, int y, int w, int h) {
        // Default: full depth clear. Backends that support scissored depth clears
        // (e.g. OpenGL) should override for a more precise partial clear.
        ClearFramebuffer(false, true);
    }
    virtual void ReadFramebufferToCPU(int fbId, uint32_t width, uint32_t height, uint16_t* rgba16Buf) = 0;
    virtual void ResolveMSAAColorBuffer(int fbIdTarger, int fbIdSrc) = 0;
    virtual std::unordered_map<std::pair<float, float>, uint16_t, hash_pair_ff>
    GetPixelDepth(int fb_id, const std::set<std::pair<float, float>>& coordinates) = 0;
    virtual void* GetFramebufferTextureId(int fbId) = 0;
    virtual void SelectTextureFb(int fbId) = 0;
    virtual void DeleteTexture(uint32_t texId) = 0;
    virtual void SetTextureFilter(FilteringMode mode) = 0;
    virtual FilteringMode GetTextureFilter() = 0;
    virtual void SetSrgbMode() = 0;
    virtual ImTextureID GetTextureById(int id) = 0;
    virtual void SetCurrentPrimDepth(float depth) = 0;

  protected:
    int8_t mCurrentDepthTest = 0;
    int8_t mCurrentDepthMask = 0;
    int8_t mCurrentZmodeDecal = 0;
    int8_t mLastDepthTest = -1;
    int8_t mLastDepthMask = -1;
    int8_t mLastZmodeDecal = -1;
    bool mSrgbMode = false;
    float mCurrentPrimDepth = 0.0f;
    bool mPrimDepthDirty = true;
};
} // namespace Fast
