#pragma once

#include <stdint.h>

#include <chrono>

#include <optional>
#include <unordered_map>
#include <set>
#include <vector>
#include "imconfig.h"
#include "fast/floor_fog.h"
#include "fast/grass.h"
#include "fast/ice_mirror.h"
#include "fast/water.h"
#include "fast/water_waves.h"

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
    int8_t normal[4]; // of the shape itself, for light on rooms whose vertices carry colours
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
    // 0 to 255; 1 + number of lights. Or 0 if the vertices carry colours instead of normals: then the first says how
    // much brighter dark colours get, 0 to 1, and the second how bright the painted light is, as a power of two.
    float ambient[4];
    float lightDir[MAX_STATIC_MESH_LIGHTS][4];   // in model space, scaled for normals from -128 to 127
    float lightColor[MAX_STATIC_MESH_LIGHTS][4]; // 0 to 255
    float world[3][4];                           // world x, y and z, each as dot(float4(pos, 1), world[i])
    // Number of the light that casts shadows; how dark they are, 0 = no shadows on this draw; which of the point lights
    // reach this draw, as the bits of two whole numbers for lights 0 to 15 and 16 to 31
    float sunShadows[4];
    // How much closer to the light moving things have to be to cast a shadow here, in world units; from which distance
    // on a point light has a clear direction; how much darker than rooms the brightest spots stay in its light
    float movingShadows[4];
};
static_assert(sizeof(StaticMeshConstants) == 48 * 4 * sizeof(float));

// ---- Shadows of the sun or moon ----
// The scene is drawn from the light's side into a few depth pictures: the first covers what is near the camera in
// detail, each further one covers more with less detail.
constexpr int SHADOW_CASCADES = 4;
constexpr int SHADOW_MAP_SIZE = 4096;
// What moves has maps of its own, for the first cascades only: small things far away have no visible shadow. So the
// other maps only have to be drawn again when the light or their place in the world changes.
constexpr int MOVING_SHADOW_CASCADES = 3;

// The shaders read this as an array of float4, see sun_shadows in shaders/directx/default.shader.hlsl.
struct ShadowConstants {
    float toMap[SHADOW_CASCADES][3][4];      // map x, y (0 to 1) and depth, each as dot(float4(world, 1), toMap[c][i])
    float toLight[4];                        // unit vector; w = SHADOW_MAP_SIZE
    float texel[4];                          // world size of one texel per cascade
    float moving[MOVING_SHADOW_CASCADES][4]; // part of the map with shadows of moving things: left, top, right, bottom
};
static_assert(sizeof(ShadowConstants) == 17 * 4 * sizeof(float));

// A static mesh that casts a shadow.
struct ShadowCaster {
    uint32_t mesh;
    int64_t texture; // where this texture is see-through no shadow is cast; -1 = solid
    float world[3][4];
    float uv[4];        // as in StaticMeshConstants
    float texClamp[4];  // largest s and t, only used if z and w are 1
    float lo[3], hi[3]; // bounds in the world
    bool sun;           // the sun and the moon shine on it, so it also casts a shadow in their light
};

// The triangles of everything that moves.
struct MovingShadowCasters {
    // Triangles that lie next to each other and look alike
    struct Part {
        size_t first, count; // corners
        int64_t texture;     // as in ShadowCaster
        float texClamp[4];
    };
    static constexpr size_t FLOATS = 5; // for each corner: its place in the world, s and t
    std::vector<float> corners;
    std::vector<Part> parts;

    size_t NumCorners() const {
        return corners.size() / FLOATS;
    }
};

// ---- Torches and other lights that shine on static meshes ----
constexpr int MAX_POINT_LIGHTS = 32;
// So many of them cast shadows. Each has a depth picture of what stands around it for every side of a cube.
constexpr int MAX_SHADOW_LIGHTS = 4;
constexpr int POINT_SHADOW_MAP_SIZE = 1024;
constexpr int POINT_SHADOW_MAPS = MAX_SHADOW_LIGHTS * 6;
// Texels around the side itself, so that nothing has to look around a corner
constexpr float POINT_SHADOW_BORDER = 4.0f;
// What is closer to the light than this casts no shadow. The depth is this / distance.
constexpr float POINT_SHADOW_NEAR = 8.0f;
// So many of them can be beams of light that come through a window.
constexpr int MAX_LIGHT_BEAMS = 12;

// The shaders read this as an array of float4, see point_lights in shaders/directx/default.shader.hlsl.
struct PointLightConstants {
    float position[MAX_POINT_LIGHTS][4]; // in the world; w = how far the light reaches
    // About 1 for a torch; w = 1 + number in shadows, 0 = casts none; plus 16 * (1 + number in beams) for a beam
    float color[MAX_POINT_LIGHTS][4];
    float eye[4]; // where the camera is
    // How much of the shadows shows, 0 to 1; which sides of the cube have moving things, as bits
    float shadows[MAX_SHADOW_LIGHTS][4];
    // Where a place lies in the beam: across and up the window, -1 to 1, and the way from the window in world units,
    // each as dot(float4(world, 1), beams[b][i]). Then the direction the light goes in, and the LightBeamShape
    float beams[MAX_LIGHT_BEAMS][4][4];
};
static_assert(sizeof(PointLightConstants) == 117 * 4 * sizeof(float));

// 3 is a round window of coloured glass with twelve petals.
enum class LightBeamShape { Square = 0, Round = 1, PointedArch = 2, RoseWindow = 3 };

// One side of the cube around a light. Side 0 looks along x, 1 against it, 2 and 3 are the same for y, 4 and 5 for z.
struct PointShadowMap {
    int map; // number of the light in PointLightConstants::shadows * 6 + side
    // Clip x, y, z and w, each as dot(float4(world, 1), toClip[i]). The largest depth is the nearest.
    float toClip[4][4];
    float reach; // of the light
    std::vector<const ShadowCaster*> casters;
    size_t firstMoving, numMoving; // part of the moving corners
};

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

// What DrawShadowedTriangles has to know beside the values for DrawTriangles
struct ShadowedTriangles {
    // For each corner: its place in the world, and what its shade loses in the shadow of the sun (r, g, b)
    static constexpr size_t SUN_FLOATS = 6;
    // The same, then: the shade without point lights, what the game's point lights add to it, and the normal in the
    // world. That light is replaced by the light that rooms get.
    static constexpr size_t LIT_FLOATS = 15;
    const float* values;
    size_t floats;       // for each corner, one of the two
    uint8_t shadeInputs; // which inputs of the shader are the shade, as bits
    bool sun;            // the sun or moon shines on some of them
    uint32_t lights;     // which of the point lights reach them, as bits
};

// Work that is done when something is seen for the first time. The picture has to wait for it, so the log can tell
// afterwards why one was late. Only for the thread that draws.
struct FirstTimeWork {
    float ms = 0.0f;
    int count = 0;
};
struct FirstTimeWorks {
    FirstTimeWork shaders, textures, files, meshes;
    float Ms() const {
        return shaders.ms + textures.ms + files.ms + meshes.ms;
    }
};
inline FirstTimeWorks gFirstTimeWorks;

class FirstTimeWorkTimer {
  public:
    // Work that takes less than minMs isn't counted: it was already done.
    explicit FirstTimeWorkTimer(FirstTimeWork& work, float minMs = 0.0f)
        : mWork(work), mMinMs(minMs), mBefore(sCounted) {
    }
    ~FirstTimeWorkTimer() {
        const std::chrono::duration<float, std::milli> time = std::chrono::steady_clock::now() - mStart;
        // Without the timers that ran inside this one
        const float ms = time.count() - (float)(sCounted - mBefore);
        if (ms >= mMinMs) {
            mWork.ms += ms;
            mWork.count++;
            sCounted += ms;
        }
    }

  private:
    static inline double sCounted = 0.0; // by all timers
    FirstTimeWork& mWork;
    const float mMinMs;
    const double mBefore;
    const std::chrono::steady_clock::time_point mStart = std::chrono::steady_clock::now();
};

// A mesh of the room that may be part of the ground on which grass grows, see fast/grass.h
struct GroundMesh {
    uint32_t mesh;
    StaticMeshConstants constants; // world is always there
    float lo[3], hi[3];            // bounds in the world
    bool layer;                    // it is painted on the ground, such as a path
};

struct GrassDraw {
    StaticMeshConstants ground; // clip, fog, lights and shadows of the ground, for places in the world
    float eye[3];
};

// What the graphics card needs for a frame and, as part of that, for some of its parts, in milliseconds. 0 = unknown
struct GpuTimes {
    float frame = 0.0f;
    float shadowMaps = 0.0f;
    float floorFog = 0.0f;
    float iceMirror = 0.0f;
    float grass = 0.0f;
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
    // What is drawn next is added to the picture, as light is, and doesn't cover it. A backend without this keeps
    // covering.
    virtual void SetAddsLight(bool addsLight) {
        mAddsLight = addsLight;
    }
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
    // Says that a mesh with the loaded shader program will probably be drawn soon, though not in this frame.
    virtual void PrepareStaticMeshShaders(bool sun) {
    }
    virtual bool SupportsSunShadows() {
        return false;
    }
    virtual bool SupportsPointLights() {
        return false;
    }
    // For the following DrawStaticMesh calls.
    virtual void SetPointLights(const PointLightConstants& constants) {
    }
    // Draws the shadow maps for the following DrawStaticMesh calls. perCascade has the casters to draw into each.
    // The drawing state is the same afterwards.
    virtual void DrawShadowMaps(const ShadowConstants& constants,
                                const std::vector<const ShadowCaster*> (&perCascade)[SHADOW_CASCADES],
                                const MovingShadowCasters& moving) {
    }
    // DrawTriangles for shapes that the shadows of the sun or moon fall on, or that point lights shine on, after
    // DrawShadowMaps and SetPointLights
    virtual void DrawShadowedTriangles(float buf_vbo[], size_t buf_vbo_len, size_t buf_vbo_num_tris,
                                       const ShadowedTriangles& triangles) {
        DrawTriangles(buf_vbo, buf_vbo_len, buf_vbo_num_tris);
    }
    // Shadow maps for the point lights
    virtual void DrawPointShadowMaps(const std::vector<PointShadowMap>& maps, const MovingShadowCasters& moving) {
    }
    virtual bool SupportsFloorFog() {
        return false;
    }
    // Draws the fog before everything that is in the picture so far, in the current viewport and scissor. The drawing
    // state is the same afterwards.
    virtual void DrawFloorFog(const FloorFogDraw& draw) {
    }
    // A mirror image on the floor. From here on the backend keeps what is drawn after MirrorNextDraw. False: there will
    // be no mirror image in this frame.
    virtual bool StartIceMirror(const IceMirrorDraw& draw) {
        return false;
    }
    // The next draw also shows in the mirror. It may have triangles that should be left out in the picture, in the
    // mirror image or in both, so the graphics card has to do that, as with DrawStaticMesh. sky: it is so far away that
    // the camera never gets closer to it. only_mirrored: it can't be seen in the picture itself. Only for meshes
    virtual void MirrorNextDraw(StaticMeshCull cull, bool sky, bool only_mirrored) {
    }
    // Lays the image onto the floor. The drawing state is the same afterwards. What is kept from now on shows in the
    // image of the next frame.
    virtual void LayIceMirror() {
    }
    // Water that shows the same mirror image. Called when the camera is set, before StartIceMirror. Returns the height
    // of the water of which most was seen lately, for the image, or nothing.
    virtual std::optional<float> StartWater(const IceMirrorDraw& view) {
        return std::nullopt;
    }
    // Lays the reflections over water that has been drawn. The drawing state is the same afterwards.
    virtual void DrawWater(const WaterDraw& draw) {
    }
    // The next draw is water and shouldn't show how its textures repeat.
    virtual void VaryNextDraw(const WaterTextures& textures) {
    }
    // The drops of splashes, see fast/water_waves.h
    virtual void DrawWaterDrops() {
    }
    // Everything solid has been drawn, so opaque water can get its reflections, too.
    virtual void DrawOpaqueWater() {
    }
    virtual bool SupportsGrass() {
        return false;
    }
    // A mesh with the loaded shader program and the selected textures that may be part of the ground
    virtual void KeepGround(const GroundMesh& mesh) {
    }
    // Everything solid has been drawn. The drawing state is the same afterwards.
    virtual void DrawGrass(const GrassDraw& draw) {
    }
    virtual void GetGpuTimes(GpuTimes& times) {
        times = {};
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
    bool mAddsLight = false;
    int8_t mLastDepthTest = -1;
    int8_t mLastDepthMask = -1;
    int8_t mLastZmodeDecal = -1;
    bool mSrgbMode = false;
    float mCurrentPrimDepth = 0.0f;
    bool mPrimDepthDirty = true;
};
} // namespace Fast
