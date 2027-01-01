#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <unordered_map>
#include <map>
#include <list>
#include <cstddef>
#include <vector>
#include <array>
#include <chrono>
#include <utility>
#include <stack>
#include <string>
#include <string_view>
#include <memory>

#include "fast/lus_gbi.h"
#include "fast/types.h"
#include "fast/ucodehandlers.h"
#include "backends/gfx_rendering_api.h"
#include "fast/debug/GfxDebugger.h"

#include "fast/resource/type/Texture.h"
#include "ship/resource/Resource.h"

// TODO figure out why changing these to 640x480 makes the game only render in a quarter of the window
#define SCREEN_WIDTH 320
#define SCREEN_HEIGHT 240

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
#include <compare>
#endif

/*enum {
    CC_0,
    CC_TEXEL0,
    CC_TEXEL1,
    CC_PRIM,
    CC_SHADE,
    CC_ENV,
    CC_TEXEL0A,
    CC_LOD
};*/

enum {
    SHADER_0,
    SHADER_INPUT_1,
    SHADER_INPUT_2,
    SHADER_INPUT_3,
    SHADER_INPUT_4,
    SHADER_INPUT_5,
    SHADER_INPUT_6,
    SHADER_INPUT_7,
    SHADER_TEXEL0,
    SHADER_TEXEL0A,
    SHADER_TEXEL1,
    SHADER_TEXEL1A,
    SHADER_1,
    SHADER_COMBINED,
    SHADER_NOISE
};

#ifdef __cplusplus
enum class ShaderOpts {
    ALPHA,
    FOG,
    TEXTURE_EDGE,
    NOISE,
    _2CYC,
    ALPHA_THRESHOLD,
    INVISIBLE,
    GRAYSCALE,
    TEXEL0_CLAMP_S,
    TEXEL0_CLAMP_T,
    TEXEL1_CLAMP_S,
    TEXEL1_CLAMP_T,
    TEXEL0_MASK,
    TEXEL1_MASK,
    TEXEL0_BLEND,
    TEXEL1_BLEND,
    PRIM_DEPTH,
    PRISM_SHADER, // 16-bit width
    MAX
};

#define SHADER_OPT(opt) ((uint64_t)(1 << static_cast<int>(ShaderOpts::opt)))
#endif

struct ColorCombinerKey {
    uint64_t combine_mode;
    uint64_t options;
    uint64_t shader_id;

#ifdef __cplusplus
    auto operator<=>(const ColorCombinerKey&) const = default;
#endif
};

#define SHADER_MAX_TEXTURES 6
#define SHADER_FIRST_TEXTURE 0
#define SHADER_FIRST_MASK_TEXTURE 2
#define SHADER_FIRST_REPLACEMENT_TEXTURE 4

struct CCFeatures {
    int c[2][2][4];
    bool opt_alpha;
    bool opt_fog;
    bool opt_texture_edge;
    bool opt_noise;
    bool opt_2cyc;
    bool opt_alpha_threshold;
    bool opt_invisible;
    bool opt_grayscale;
    bool opt_prim_depth;
    bool usedTextures[2];
    bool used_masks[2];
    bool used_blend[2];
    bool clamp[2][2];
    int numInputs;
    bool do_single[2][2];
    bool do_multiply[2][2];
    bool do_mix[2][2];
    bool color_alpha_same[2];
    int16_t shader_id;
};

void gfx_cc_get_features(uint64_t shader_id0, uint64_t shader_id1, struct CCFeatures* cc_features);

union Gfx;

namespace Fast {

class GfxRenderingAPI;
class GfxWindowBackend;

constexpr size_t MAX_SEGMENT_POINTERS = 16;
constexpr size_t SHADER_ID_SHIFT = 17;
constexpr int16_t ShaderIdUnmask(int id) {
    return (id >> SHADER_ID_SHIFT) & 0xFFFF;
}

struct GfxExecStack {
    // This is a dlist stack used to handle dlist calls.
    std::stack<F3DGfx*> cmd_stack = {};
    // This is also a dlist stack but a std::vector is used to make it possible
    // to iterate on the elements.
    // The purpose of this is to identify an instruction at a poin in time
    // which would not be possible with just a F3DGfx* because a dlist can be called multiple times
    // what we do instead is store the call path that leads to the instruction (including branches)
    std::vector<const F3DGfx*> gfx_path = {};
    struct CodeDisp {
        const char* file;
        int line;
    };
    // stack for OpenDisp/CloseDisps
    std::vector<CodeDisp> disp_stack{};

    void start(F3DGfx* dlist);
    void stop();
    F3DGfx*& currCmd();
    void openDisp(const char* file, int line);
    void closeDisp();
    const std::vector<CodeDisp>& getDisp() const;
    void branch(F3DGfx* caller);
    void call(F3DGfx* caller, F3DGfx* callee);
    F3DGfx* ret();
};

struct XYWidthHeight {
    int16_t x, y;
    uint32_t width, height;
};

struct GfxDimensions {
    float internal_mul;
    uint32_t width, height;
    float aspect_ratio;
};

struct TextureCacheKey {
    const uint8_t* texture_addr;
    const uint8_t* palette_addrs[2];
    uint8_t fmt, siz;
    uint8_t palette_index;
    uint32_t size_bytes;

    bool operator==(const TextureCacheKey&) const noexcept = default;

    struct Hasher {
        size_t operator()(const TextureCacheKey& key) const noexcept {
            uintptr_t addr = (uintptr_t)key.texture_addr;
            return (size_t)(addr ^ (addr >> 5));
        }
    };
};

typedef std::unordered_map<TextureCacheKey, struct TextureCacheValue, TextureCacheKey::Hasher> TextureCacheMap;
typedef std::pair<const TextureCacheKey, struct TextureCacheValue> TextureCacheNode;

struct TextureCacheValue {
    uint32_t texture_id;
    uint8_t cms, cmt;
    bool linear_filter;

    std::list<struct TextureCacheMapIter>::iterator lru_location;
};

struct TextureCacheMapIter {
    TextureCacheMap::iterator it;
};

struct RGBA {
    uint8_t r, g, b, a;
};

struct LoadedVertex {
    float x, y, z, w;
    float u, v;
    struct RGBA color;
    uint8_t clip_rej;
    bool mirrored; // the camera of the scene sees it, and the floor shows a mirror image. Only then these two are set
    uint8_t mirror_rej;
    float mirror[3]; // x, y and w in the mirror image
    bool in_sun;     // the shadows of the sun or moon can fall on it
    uint32_t lights; // which of the point lights reach it, as bits
    struct {
        float world[3];  // only while something casts shadows or point lights shine
        float sun[3];    // what the colour loses in the shadow of the sun, 0 to 1
        float shade[3];  // these three only while point lights shine: the colour without them,
        float lamps[3];  // what the game's own point lights add to it, 0 to 1,
        float facing[3]; // and the normal in the world, or 0 if the renderer has to find it itself
    } lit;               // the values of ShadowedTriangles
};

struct RawTexMetadata {
    uint16_t width, height;
    float h_byte_scale = 1, v_pixel_scale = 1;
    std::shared_ptr<Fast::Texture> resource;
    Fast::TextureType type;
};

#define MAX_LIGHTS 32
#define MAX_VERTICES 64

struct RSP {
    float modelview_matrix_stack[11][4][4];
    uint8_t modelview_matrix_stack_size;

    float MP_matrix[4][4];
    float P_matrix[4][4];

    F3DLight_t lookat[2];
    F3DLight current_lights[MAX_LIGHTS + 1];
    float current_lights_coeffs[MAX_LIGHTS][3];
    float current_lookat_coeffs[2][3]; // lookat_x, lookat_y
    uint8_t current_num_lights;        // includes ambient light
    bool lights_changed;

    uint32_t geometry_mode;
    float fog_mul, fog_offset; // SOH [Unbound] float so fog can start beyond the s16 range (OTR_G_FOGF)

    uint32_t extra_geometry_mode;

    struct {
        // U0.16
        uint16_t s, t;
    } texture_scaling_factor;

    struct LoadedVertex loaded_vertices[MAX_VERTICES + 4];
};

struct RDP {
    const uint8_t* palettes[2];
    // Original DRAM source address of the most recent TLUT load per palette half.
    // Used in texture cache keys instead of palettes[] (which always points to staging).
    const uint8_t* palette_dram_addr[2];
    // CI4 palette staging buffer: N64 TMEM holds up to 16 CI4 palettes (16 entries x 2 bytes each = 32 bytes per
    // palette). palettes[0] covers indices 0-7 (256 bytes), palettes[1] covers 8-15 (256 bytes). GfxDpLoadTlut copies
    // TLUT data here at the correct offset so multi-palette CI4 models work.
    uint8_t palette_staging[2][256];
    struct {
        const uint8_t* addr;
        uint8_t siz;
        uint32_t width;
        uint32_t tex_flags;
        struct RawTexMetadata raw_tex_metadata;
    } texture_to_load;
    struct {
        const uint8_t* addr;
        uint32_t orig_size_bytes;
        uint32_t size_bytes;
        uint32_t full_image_line_size_bytes;
        uint32_t line_size_bytes;
        uint32_t tex_flags;
        struct RawTexMetadata raw_tex_metadata;
        bool masked;
        bool blended;
    } loaded_texture[2];
    struct {
        uint8_t fmt;
        uint8_t siz;
        uint8_t cms, cmt;
        uint8_t masks, maskt; // mask exponents from SetTile; 2^mask is the WRAP/MIRROR period
        uint8_t shifts, shiftt;
        float uls, ult, lrs, lrt;
        uint16_t tmem; // 0-511, in 64-bit word units
        uint32_t line_size_bytes;
        uint8_t palette;
        uint8_t tmem_index; // 0 or 1 for offset 0 kB or offset 2 kB, respectively
        bool moves;         // the game moves the texture over the shape, see gfx_set_tile_size_lerp_handler_rdp
        float steps, stept; // and so far in one game tick, as in uls and ult
    } texture_tile[8];
    bool textures_changed[2];

    uint8_t first_tile_index;

    uint32_t other_mode_l, other_mode_h;
    uint64_t combine_mode;
    bool grayscale;

    uint8_t prim_lod_fraction;
    uint16_t prim_depth;
    struct RGBA env_color, prim_color, fog_color, blend_color, fill_color, grayscale_color;

    // Chroma key parameters (G_SETKEYR / G_SETKEYGB)
    struct RGBA key_center;
    struct RGBA key_scale;
    int16_t convert_k[6]; // YUV convert coefficients (G_SETCONVERT) — K0-K5

    struct XYWidthHeight viewport, scissor;
    bool viewport_or_scissor_changed;
    void* z_buf_address;
    void* color_image_address;
};

typedef enum Attribute {
    MTX_PROJECTION,
    MTX_LOAD,
    MTX_PUSH,
    MTX_NOPUSH,
    CULL_FRONT,
    CULL_BACK,
    CULL_BOTH,
    MV_VIEWPORT,
    MV_LIGHT,
} Attribute;

extern GfxExecStack g_exec_stack;

struct GfxTextureCache {
    TextureCacheMap map;
    std::list<TextureCacheMapIter> lru;
    std::vector<uint32_t> free_texture_ids;
};

struct ColorCombiner {
    uint64_t shader_id0;
    uint64_t shader_id1;
    bool usedTextures[2];
    int8_t alphaTexture; // the one that decides where a shape is see-through, -1 = none
    struct ShaderProgram* prg[16];
    uint8_t shader_input_mapping[2][7];
};

struct RenderingState {
    uint8_t depth_test_and_mask; // 1: depth test, 2: depth mask
    bool decal_mode;
    bool alpha_blend;
    bool adds_light;
    struct XYWidthHeight viewport, scissor;
    struct ShaderProgram* mShaderProgram;
    TextureCacheNode* mTextures[SHADER_MAX_TEXTURES];
};

struct FBInfo {
    uint32_t orig_width, orig_height;       // Original shape
    uint32_t applied_width, applied_height; // Up-scaled for the viewport
    uint32_t native_width, native_height;   // Max "native" size of the screen, used for up-scaling
    bool resize;                            // Scale to match the viewport
    bool forceFixedAspect;                  // Preserve aspect ratio even if resize is true
};

struct MaskedTextureEntry {
    uint8_t* mask;
    uint8_t* replacementData;
};

// Everything GfxSpTri1 derives from the RDP/RSP state. It only changes between runs of triangles.
// What the state says about a shape that lies where water is, see water.h
enum class WaterKind : uint8_t {
    None,
    Still,  // see-through: it is water if it lies exactly at the surface
    Moving, // all of its textures move
};

struct TriState {
    bool valid = false; // false after any command that could change it, see gfx_step
    bool is_rect, use_alpha, use_fog, use_blend_color, use_grayscale;
    bool per_triangle_input; // a shader input depends on the triangle, not only on the vertex
    bool usedTextures[2];
    uint8_t numInputs;
    uint8_t shade_inputs; // which of them are the vertex colour, as bits
    uint32_t tm;          // which textures clamp in the shader: bit 2 * texture for s, + 1 for t
    // The size of the loaded texture, and with a 2 that of the tile.
    uint32_t tex_width[2], tex_height[2], tex_width2[2], tex_height2[2];
    uint32_t effective_tile[2];
    ColorCombiner* comb;
    GfxClipParameters clip;
    WaterKind water = WaterKind::None;
    WaterTextures waterTextures;
    uint64_t generation = 0; // counts up with every PrepareTriState, tells which packed vertices are still good
};

// Position, two textures with clamping, fog, grayscale and seven combiner inputs.
constexpr size_t MAX_FLOATS_PER_VERTEX = 4 + 2 * 4 + 4 + 4 + 7 * 4;

// A loaded vertex in the form the shader takes. Most vertices belong to several triangles, so it is made once for the
// first of them and copied for the others.
struct PackedVertex {
    uint64_t generation = 0; // the TriState it was made for, 0 = none
    size_t len = 0;
    float data[MAX_FLOATS_PER_VERTEX];
};

// A run of vertex loads and triangles from a display list under G_EX_STATIC_GEOMETRY, kept on the graphics card.
struct StaticRun {
    uint32_t mesh = 0;                                     // 0: not suitable, goes through GfxSpVertex and GfxSpTri1
    const F3DGfx* end = nullptr;                           // the first command after the run
    float lo[3], hi[3];                                    // model space bounds
    std::vector<std::pair<const F3DVtx*, size_t>> sources; // the vertices it was made from, to notice when they change
    std::array<const F3DVtx*, MAX_VERTICES> slots{};       // what the run leaves in the RSP vertex buffer
    bool prepared = false;                                 // it has been in view, or its shaders have been asked for
    uint32_t waterChecked = 0;                             // for which version of the areas these are right
    std::vector<WaterCorner> water;                        // the triangles that are water, in the world
    bool onlyWater = false;                                // nearly all of them are
    uint32_t groundKept = 0; // for which floor with grass the renderer knows it, see fast/grass.h
};

// The texture scale is part of the key because it is applied before the vertices are stored.
struct StaticRunKey {
    const F3DGfx* start;
    uint32_t textureScale;
    bool operator==(const StaticRunKey&) const = default;
};
struct StaticRunKeyHash {
    size_t operator()(const StaticRunKey& key) const {
        return std::hash<const void*>{}(key.start) ^ (size_t)key.textureScale * 0x9E3779B97F4A7C15ull;
    }
};

class BackgroundWorkers;

class Interpreter {
  public:
    Interpreter();
    ~Interpreter();

    void Init(GfxWindowBackend* wapi, class GfxRenderingAPI* rapi, const char* game_name, bool start_in_fullscreen,
              uint32_t width, uint32_t height, uint32_t posX, uint32_t posY);
    void Destroy();
    void SetGfxDebugger(std::shared_ptr<GfxDebugger> debugger);
    std::shared_ptr<GfxDebugger> GetGfxDebugger() const;
    void GetDimensions(uint32_t* width, uint32_t* height, int32_t* posX, int32_t* posY);
    GfxRenderingAPI* GetCurrentRenderingAPI();
    void StartFrame();
    void RunGuiOnly();
    void Run(Gfx* commands, const std::unordered_map<Mtx*, MtxF>& mtx_replacements);
    void EndFrame();
    void HandleWindowEvents();
    bool IsFrameReady();
    bool ViewportMatchesRendererResolution();
    int GetTargetFps();
    void SetTargetFps(int fps);
    void SetMaxFrameLatency(int latency);
    int CreateFrameBuffer(uint32_t width, uint32_t height, uint32_t native_width, uint32_t native_height,
                          uint8_t resize, bool forceFixedAspect = false);
    void SetFrameBuffer(int fb, float noiseScale);
    void CopyFrameBuffer(int fb_dst_id, int fb_src_id, bool copyOnce, bool* hasCopiedPtr);
    void ResetFrameBuffer();
    void AdjustPixelDepthCoordinates(float& x, float& y);
    void GetPixelDepthPrepare(float x, float y);
    uint16_t GetPixelDepth(float x, float y);
    void RegisterBlendedTexture(const char* name, uint8_t* mask, uint8_t* replacement);
    void UnregisterBlendedTexture(const char* name);

    // Register a CPU address as a mirror of a GPU framebuffer texture.
    // When ImportTexture encounters this address, it uses SelectTextureFb instead
    // of reading from CPU memory — giving full GPU resolution with no readback.
    void RegisterFbTexture(const void* cpuAddr, int fbId);
    void UnregisterFbTexture(const void* cpuAddr);

    void SetNativeDimensions(float width, float height);
    void SetResolutionMultiplier(float multiplier);
    void SetMsaaLevel(uint32_t level);
    void GetCurDimensions(uint32_t* width, uint32_t* height);

    // private: TODO make these private
    void Flush();
    ShaderProgram* LookupOrCreateShaderProgram(uint64_t id0, uint64_t id1);
    ColorCombiner* LookupOrCreateColorCombiner(const ColorCombinerKey& key);
    void ShaderCacheClear();
    void TextureCacheClear();
    std::shared_ptr<Ship::IResource> ResolveResourceCached(const char* path);
    bool TextureCacheLookup(int i, const TextureCacheKey& key);
    void TextureCacheDelete(const uint8_t* origAddr);
    void ImportTextureRgba16(int tile, bool importReplacement);
    void ImportTextureRgba32(int tile, bool importReplacement);
    void ImportTextureIA4(int tile, bool importReplacement);
    void ImportTextureIA8(int tile, bool importReplacement);
    void ImportTextureIA16(int tile, bool importReplacement);
    void ImportTextureI4(int tile, bool importReplacement);
    void ImportTextureI8(int tile, bool importReplacement);
    void ImportTextureCi4(int tile, bool importReplacement);
    void ImportTextureCi8(int tile, bool importReplacement);
    void ImportTextureRaw(int tile, bool importReplacement);
    void ImportTextureImg(int tile, bool importReplacement);
    void ImportTexture(int i, int tile, bool importReplacement);
    void ImportTextureMask(int i, int tile);
    void CalculateNormalDir(const F3DLight_t*, float coeffs[3]);
    // Opt-in memoization of OTR texture-path resolution, keyed by display-list
    // pointer and dropped with the texture cache. Safe for ports whose display
    // lists carry stable path pointers; off by default.
    void SetResolvedResourceCacheEnabled(bool enabled);
    // Brings current_lights_coeffs up to date. Does nothing while neither the lights nor the matrix have changed.
    void UpdateLightCoeffs();
    // Whether the static vertex shaders can do the lighting that is set now.
    bool CanLightStaticRuns() const;

    void GfxSpMatrix(uint8_t params, const int32_t* addr);
    void GfxSpPopMatrix(uint32_t count);
    void GfxSpVertex(size_t numVertices, size_t destIndex, const F3DVtx* vertices);
    void GfxSpModifyVertex(uint16_t vtxIdx, uint8_t where, uint32_t val);
    void GfxSpTri1(uint8_t vtx1Idx, uint8_t vtx2Idx, uint8_t vtx3Idx, bool isRect);
    void GfxSpGeometryMode(uint32_t clear, uint32_t set);
    void GfxSpExtraGeometryMode(uint32_t clear, uint32_t set);
    void GfxSpMovememF3dex2(uint8_t index, uint8_t offset, const void* data);
    void GfxSpMovememF3d(uint8_t index, uint8_t offset, const void* data);
    void GfxSpMovewordF3dex2(uint8_t index, uint16_t offset, uintptr_t data);
    void GfxSpMovewordF3d(uint8_t index, uint16_t offset, uintptr_t data);
    void GfxSpTexture(uint16_t sc, uint16_t tc, uint8_t level, uint8_t tile, uint8_t on);
    void GfxDpSetScissor(uint32_t mode, uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry);
    void GfxDpSetTextureImage(uint32_t format, uint32_t size, uint32_t width, const char* texPath, uint32_t texFlags,
                              RawTexMetadata rawTexMetdata, const void* addr);
    void GfxDpSetTile(uint8_t fmt, uint32_t siz, uint32_t line, uint32_t tmem, uint8_t tile, uint32_t palette,
                      uint32_t cmt, uint32_t maskt, uint32_t shiftt, uint32_t cms, uint32_t masks, uint32_t shifts);
    void GfxDpSetTileSize(uint8_t tile, uint16_t uls, uint16_t ult, uint16_t lrs, uint16_t lrt);
    void GfxDpLoadTlut(uint8_t tile, uint32_t high_index);
    void GfxDpLoadBlock(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t dxt);
    void GfxDpLoadTile(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t lrt);
    void GfxDpSetCombineMode(uint32_t rgb, uint32_t alpha, uint32_t rgb_cyc2, uint32_t alpha_cyc2);
    void GfxDpSetGrayscaleColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void GfxDpSetEnvColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void GfxDpSetPrimColor(uint8_t m, uint8_t r, uint8_t l, uint8_t g, uint8_t b, uint8_t a);
    void GfxDpSetFogColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void GfxDpSetBlendColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    void GfxDpSetFillColor(uint32_t pickedColor);
    void GfxDrawRectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry);
    void GfxDpTextureRectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry, uint8_t tile, int16_t uls,
                               int16_t ult, int16_t dsdx, int16_t dtdy, bool flip);
    void GfxDpImageRectangle(int32_t tile, int32_t w, int32_t h, int32_t ulx, int32_t uly, int16_t uls, int16_t ult,
                             int32_t lrx, int32_t lry, int16_t lrs, int16_t lrt);
    void GfxDpFillRectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry);
    void GfxDpSetZImage(void* zBufAddr);
    void GfxDpSetColorImage(uint32_t format, uint32_t size, uint32_t width, void* address);
    void GfxSpSetOtherMode(uint32_t shift, uint32_t num_bits, uint64_t mode);
    void GfxDpSetOtherMode(uint32_t h, uint32_t l);

    void Gfxs2dexBgCopy(F3DuObjBg* bg);
    void Gfxs2dexBg1cyc(F3DuObjBg* bg);
    void Gfxs2dexRecyCopy(F3DuObjSprite* spr);

    void AdjustWidthHeightForScale(uint32_t& width, uint32_t& height, uint32_t nativeWidth,
                                   uint32_t nativeHeight) const;
    float AdjXForAspectRatio(float x) const;
    void AdjustVIewportOrScissor(XYWidthHeight* area);
    void CalcAndSetViewport(const F3DVp_t* viewport);

    void SpReset();
    void* SegAddr(uintptr_t w1);
    // Same, for vertex references: the encoded offset is in units of the archive's 16-byte vertex,
    // which is not sizeof(F3DVtx) under GBI_S32_VTX. See OTR_EXPORTED_VTX_SIZE.
    F3DVtx* SegAddrVtx(uintptr_t w1);

    static const char* CCMUXtoStr(uint32_t ccmux);
    static const char* ACMUXtoStr(uint32_t acmux);
    static void GenerateCC(ColorCombiner* comb, const ColorCombinerKey& key);
    static std::string_view GetBaseTexturePath(std::string_view path);
    static void NormalizeVector(float v[3]);
    static void TransposedMatrixMul(float res[3], const float a[3], const float b[4][4]);
    static void MatrixMul(float res[4][4], const float a[4][4], const float b[4][4]);

    // GfxSpTri1 in three parts: the state (once per run), the colour behind a shader input, and the vertex itself.
    void PrepareTriState(bool isRect);
    const RGBA* SelectInputColor(uint8_t input, const RGBA& shade, float w, RGBA& tmp) const;
    size_t PackVertex(const TriState& ts, const LoadedVertex* vtx, const LoadedVertex* v1, float* out) const;
    TriState mTriState;

    // Draws the run of static geometry that starts at *cmd and moves *cmd past it. Returns false, with nothing done,
    // if the run has to go through GfxSpVertex and GfxSpTri1.
    bool DrawStaticRun(F3DGfx** cmd);
    void DrawFloorFog(size_t area);
    void StartIceMirror();
    void LayIceMirror();
    void LayWater();
    void DrawWaterDrops();
    void DrawGrass();
    // For comparing both ways. Games switch it per draw with G_EX_STATIC_GEOMETRY instead.
    void SetStaticGeometryEnabled(bool enabled);
    size_t StaticRunCount() const {
        return mStaticRuns.size();
    }
    // For display lists or vertices that are freed or changed in place. Can be called from any thread. The resources
    // Vertex and DisplayList report themselves when they are freed, so only code that patches them has to call it.
    static void StaticGeometryChanged(const void* data, size_t size);
    // Loads these display lists and all files they use on threads of their own, so that no picture has to wait for
    // them: first those that are needed now, then the others. What is left of the last call is dropped.
    void LoadAhead(const std::vector<std::string>& now, const std::vector<std::string>& later);
    // Loads vertices that a static run skipped, for commands that use them after the run.
    void LoadSkippedVertices(uint64_t slots);
    uint64_t mSkippedVertices = 0; // one bit per slot of the RSP vertex buffer
    PackedVertex mPackedVertices[MAX_VERTICES + 4];

  private:
    StaticRun BuildStaticRun(F3DGfx* cmd);
    bool ReadStaticRun(F3DGfx* cmd, StaticRun& run, std::vector<StaticMeshVertex>& vertices,
                       std::vector<uint32_t>& indices) const;
    void FillStaticConstants(StaticMeshConstants& c) const;
    void FillTextureCoordinates(int t, float uv[4], float texClamp[4]) const;
    void FillWorldMatrix(const StaticRun& run, float world[3][4], float lo[3], float hi[3]) const;
    bool CanBeGround(const StaticRun& run) const;
    void KeepGround(StaticRun& run, const StaticMeshConstants& constants);
    void DropChangedStaticRuns();
    void ClearStaticRuns();
    std::unordered_map<StaticRunKey, StaticRun, StaticRunKeyHash> mStaticRuns;
    std::array<const F3DVtx*, MAX_VERTICES> mSkippedSources{}; // for each skipped slot: the vertex that belongs there
    std::array<StaticRunKey, MAX_VERTICES> mSkippedRuns{};     // and the run that skipped it
    std::pair<const F3DGfx*, const F3DGfx*> mClassicRun{};     // commands that are not to be tried again this frame
    bool mStaticGeometryEnabled = true;

    // Shadows. What casts them is collected while a frame is drawn and used for the next one: the shadow maps are
    // needed before the frame's own shapes are known.
    bool PrepareSunShadows();
    void RecordShadowCaster(const StaticRun& run, bool sun);
    void LogSlowPicture();
    std::chrono::steady_clock::time_point mPictureStart{};
    float mPictureDrawTime = 0.0f, mPictureShowTime = 0.0f, mUsualPictureTime = 0.0f; // in milliseconds
    struct LoadAheadPlan;
    static void AddToPlan(const std::shared_ptr<LoadAheadPlan>& plan, const std::string& path, bool urgent);
    static void LoadFileAhead(const std::shared_ptr<LoadAheadPlan>& plan, const std::string& path, bool urgent);
    std::shared_ptr<LoadAheadPlan> mLoadAheadPlan;
    std::unique_ptr<BackgroundWorkers> mFileWorkers;
    void RecordShadowTriangle(const LoadedVertex* const v[3]);
    int64_t FillCasterTexture(float uv[4], float texClamp[4]) const;
    void GroupMovingShadows();
    enum class SunShadows { Unknown, Off, On } mSunShadows = SunShadows::Unknown; // for the current frame
    int mShadowLight = 0;
    int8_t mShadowLightDir[3]{};
    float mShadowDirection[3]{};  // the way to the light, more exact than mShadowLightDir
    int mCurrentShadowLight = -1; // number of the same light among the current ones, -1 if it isn't there
    float mShadowStrength = 0;
    bool mRecordShadows = false;         // the sun, the moon or a point light casts shadows in this frame
    float mShadowViewProjection[4][4]{}; // of the camera that the shadow maps are made for
    // How the map for one part of the view lies in the world. It stays like that until the camera leaves it or the sun
    // has moved on.
    struct SunMap {
        float axis[3][3]{}; // right, up and towards the light. All zero: not used yet
        float middle[3]{};  // the place in its centre
        float radius = 0.0f;
        std::chrono::steady_clock::time_point turned{}; // the last time it followed the sun
    };
    std::array<SunMap, SHADOW_CASCADES> mSunMaps;
    std::chrono::steady_clock::time_point mSunMapsTime{}; // of the last picture with these shadows
    void PlaceSunMaps(const float (&centers)[SHADOW_CASCADES][3], const float (&radii)[SHADOW_CASCADES]);
    struct {
        bool on = false;    // a mirror image is made: from ICE_MIRROR_START to the end of the frame
        bool ice = false;   // the image is for a floor of ice
        bool scene = false; // these three are known
        float viewProjection[4][4];
        float eye[3];
        float toWorld[4][4];    // see IceMirrorDraw, but for places as in LoadedVertex
        float floor;            // height of the mirror
        float lowest;           // what is this far above it shows in the image,
        float lowestAway;       // and this much lower for every unit that it is away
        float height[4], up[4]; // like toWorld
        bool sky = true;        // nothing solid has been drawn yet
    } mMirror;
    bool IsInScene() const;
    bool IsMirrored() const;
    StaticMeshCull CullMode() const;
    void MirrorNextDraw(StaticMeshCull cull, bool onlyMirrored);

    // Water, see water.h
    struct {
        std::vector<WaterCorner> corners; // of those triangles in mBufVbo that are water
        WaterDraw draw;                   // the rest of what belongs to them
    } mWater;
    std::vector<WaterCorner> mWaterCorners; // of the current static run
    // The light of the ground in this picture, for the grass on it
    struct {
        bool known = false;
        StaticMeshConstants constants;
    } mGroundLight;
    // Textures that were found on level water
    struct WaterMaterial {
        float repeat[2][2]; // how long one of both textures is in the world, along s and t
        // How far draws with these textures have moved them. They may do it at different speeds.
        struct Movement {
            float speed[2][2]; // in repeats per game tick. It tells draws apart that meet at the same place.
            float now[2][2];   // in repeats
            double tick;       // when it was there
            WaterTextures textures;
            uint32_t picture;
        };
        std::vector<Movement> movements;
    };
    std::unordered_map<uint64_t, WaterMaterial> mWaterMaterials;
    uint32_t mWaterPlace = 0;          // the areas for which that is right
    uint32_t mWaterPicture = 0;        // counts them
    WaterTextures mBufWaterTextures{}; // of the triangles in mBufVbo
    WaterTextures FollowWaterTextures();
    void GetTextureSpeed(int t, float (&speed)[2]) const;
    void GetFlow(const float (&at)[3][3], const float (&uv)[2][3][2], float (&flow)[2]) const;
    WaterKind GetWaterKind() const;
    uint64_t WaterMaterialId() const;
    bool UsesVertexAlpha() const;
    void FindWater(StaticRun& run, F3DGfx* cmd);
    void PlaceRipples(WaterCorner& corner, const float (&uv)[2][4], const WaterMaterial& material,
                      const WaterTextures& textures, const float (&at)[2]) const;
    void FillWaterDraw(WaterDraw& draw) const;
    void DrawWaterOfRun(const StaticRun& run);
    bool KeepWaterTriangle(const LoadedVertex* const v[3], bool visible);
    std::vector<ShadowCaster> mShadowCasters, mLastShadowCasters;
    MovingShadowCasters mMovingShadows, mLastMovingShadows;
    struct Bounds {
        float lo[3], hi[3];
    };
    std::vector<Bounds> mLastMovingBounds; // of every 64 triangles in mLastMovingShadows
    // The texture for the last part of mMovingShadows. It holds as long as the triangle state is the same.
    uint64_t mMovingShadowState = 0;
    float mMovingShadowUv[4]{};
    bool mStaticRunsStale = false; // all runs are to be dropped before the next frame

    // Torches and other lights that shine on static runs
    void PreparePointLights();
    void ApplyViewportAndScissor();
    uint32_t PointLightsReaching(const float lo[3], const float hi[3], bool room) const;
    bool MovesInBeam(int beam) const;
    enum class PointLights { Unknown, Off, On } mPointLights = PointLights::Unknown; // for the current frame
    struct ShadowLight {
        int id; // as in gfx_set_point_lights
        float position[3];
        float reach;    // things within this distance cast shadows
        float strength; // 0 to 1: shadows come and go softly. 0 = free for another light
    };
    void ChooseShadowLights(const float eye[3], float seconds);
    uint32_t AddPointShadowMaps(const ShadowLight& light, int first, std::vector<PointShadowMap>& maps) const;
    std::array<ShadowLight, MAX_SHADOW_LIGHTS> mShadowLights{};
    std::chrono::steady_clock::time_point mShadowLightsTime{}; // of the last choice

  public:
    RSP* mRsp;
    RDP* mRdp;
    RenderingState mRenderingState{};

    GfxTextureCache mTextureCache{};
    std::unordered_map<const void*, std::shared_ptr<Ship::IResource>> mResolvedResourceCache;
    bool mResolvedResourceCacheEnabled = false;
    std::map<ColorCombinerKey, ColorCombiner> mColorCombinerPool; // color_combiner_pool;
    std::map<ColorCombinerKey, ColorCombiner>::iterator mPrevCombiner = mColorCombinerPool.end();
    uint8_t* mTexUploadBuffer = nullptr;

    GfxDimensions mGfxCurrentWindowDimensions{}; // gfx_current_window_dimensions;
    int32_t mCurWindowPosX{};
    int32_t mCurWindowPosY{};
    GfxDimensions mCurDimensions{};        // gfx_current_dimensions;
    GfxDimensions mPrvDimensions{};        // gfx_prev_dimensions;
    XYWidthHeight mGameWindowViewport{};   // gfx_current_game_window_viewport;
    XYWidthHeight mNativeDimensions{};     // gfx_native_dimensions;
    XYWidthHeight mPrevNativeDimensions{}; // gfx_prev_native_dimensions;
    uintptr_t mGfxFrameBuffer{};

    unsigned int mMsaaLevel = 1;
    bool mDroppedFrame{};
    float* mBufVbo; // 3 vertices in a triangle and 32 floats per vtx
    size_t mBufVboLen{};
    std::vector<float> mBufShadows; // for DrawShadowedTriangles, always large enough for a full buffer
    size_t mBufShadowsLen = 0;
    uint8_t mBufShadeInputs = 0; // the same; 0 = plain DrawTriangles
    bool mBufSun = false;
    uint32_t mBufLights = 0;
    // Whether they also show in the mirror image on the floor, and which of them the graphics card has to leave out
    // then
    std::optional<StaticMeshCull> mBufMirrored;
    size_t mBufVboNumTris{};
    GfxWindowBackend* mWapi = nullptr;
    GfxRenderingAPI* mRapi = nullptr;
    std::shared_ptr<GfxDebugger> mGfxDebugger;

    uintptr_t mSegmentPointers[MAX_SEGMENT_POINTERS]{};

    bool mFbActive{};
    bool mRendersToFb{}; // game_renders_to_framebuffer;
    std::map<int, FBInfo>::iterator mActiveFrameBuffer;
    std::map<int, FBInfo> mFrameBuffers;

    int mGameFb{};             // game_framebuffer;
    int mGameFbMsaaResolved{}; // game_framebuffer_msaa_resolved;

    std::set<std::pair<float, float>> mGetPixelDepthPending; // get_pixel_depth_pending;
    std::unordered_map<std::pair<float, float>, uint16_t, hash_pair_ff> mGetPixelDepthCached; // get_pixel_depth_cached;
    std::map<std::string, MaskedTextureEntry, std::less<>> mMaskedTextures;
    std::unordered_map<uintptr_t, int> mFbTextures; // CPU addr -> GPU FB id

    const std::unordered_map<Mtx*, MtxF>* mCurMtxReplacements;
    bool mMarkerOn; // This was originally a debug feature. Now it seems to control s2dex?
    std::unordered_map<size_t, const char*> mShaders;

    typedef size_t ShaderId;
    std::stack<ShaderId> mShaderStack;
    size_t mShadersIndex;
    int mInterpolationIndex;
    int mInterpolationIndexTarget;
    // Interpolation factor for the current rendered frame within a game tick:
    // 0 = previous tick, 1 = current tick. Set by the port before each
    // DrawAndRunGraphicsCommands call, like mInterpolationIndex.
    float mInterpolationT = 1.0f;
};

void gfx_set_target_ucode(UcodeHandlers ucode);
void gfx_push_current_dir(char* path);
int32_t gfx_check_image_signature(const char* imgData);
const char* gfx_get_shader(int16_t id);
const char* GfxGetOpcodeName(int8_t opcode);

} // namespace Fast

extern "C" void gfx_texture_cache_clear();
extern "C" void gfx_shader_cache_clear();
extern "C" int gfx_create_framebuffer(uint32_t width, uint32_t height, uint32_t native_width, uint32_t native_height,
                                      uint8_t resize, bool forceFixedAspect = false);