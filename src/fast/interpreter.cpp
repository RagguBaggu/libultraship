#define NOMINMAX

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
#ifndef _WIN32
#include <dlfcn.h>
#endif

#include <any>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>
#include <list>
#include <stack>
#include <array>
#include <algorithm>
#include <cfloat>
#include <atomic>
#include <bit>
#include <limits>
#include <numeric>
#include <mutex>
#include <thread>
#include "fast/resource/type/Light.h"
#include "fast/resource/type/Vertex.h"

#ifndef _LANGUAGE_C
#define _LANGUAGE_C
#endif
#include "fast/debug/GfxDebugger.h"
#include "fast/types.h"
#include <string>

#include "fast/interpreter.h"
#include "fast/game_parts.h"
#include "fast/painted_light.h"
#include "fast/sun_direction.h"
#include "fast/BackgroundWorkers.h"
#include "fast/resource/type/DisplayList.h"
#include "fast/lus_gbi.h"
#include "fast/backends/gfx_window_manager_api.h"
#include "fast/backends/gfx_rendering_api.h"

#include "ship/window/gui/Gui.h"
#include "ship/resource/ResourceManager.h"
#include "ship/resource/archive/ArchiveManager.h"
#include "ship/utils/StrHash64.h"
#include "ship/utils/Utils.h"
#include "ship/Context.h"
#include "ship/config/ConsoleVariable.h"

#include "libultraship/libultra/os.h"

#include <spdlog/fmt/fmt.h>

#ifdef _WIN32
#include <windows.h>
#endif

std::stack<std::string> currentDir;

#define SEG_ADDR(seg, addr) (addr | (seg << 24) | 1)
#define SUPPORT_CHECK(x) assert(x)

// SCALE_M_N: upscale/downscale M-bit integer to N-bit
#define SCALE_5_8(VAL_) (((VAL_)*0xFF) / 0x1F)
#define SCALE_8_5(VAL_) ((((VAL_) + 4) * 0x1F) / 0xFF)
#define SCALE_4_8(VAL_) ((VAL_)*0x11)
#define SCALE_8_4(VAL_) ((VAL_) / 0x11)
#define SCALE_3_8(VAL_) ((VAL_)*0x24)
#define SCALE_8_3(VAL_) ((VAL_) / 0x24)

// Based off the current set native dimensions or active framebuffer
#define HALF_SCREEN_WIDTH(activeFb) ((mFbActive ? activeFb->second.orig_width : mNativeDimensions.width) / 2)
#define HALF_SCREEN_HEIGHT(activeFb) ((mFbActive ? activeFb->second.orig_height : mNativeDimensions.height) / 2)

// Ratios for current window dimensions or active framebuffer scaled size
#define RATIO_X(activeFb, dims) \
    ((mFbActive ? activeFb->second.applied_width : dims.width) / (2.0f * HALF_SCREEN_WIDTH(activeFb)))
#define RATIO_Y(activeFb, dims) \
    ((mFbActive ? activeFb->second.applied_height : dims.height) / (2.0f * HALF_SCREEN_HEIGHT(activeFb)))

#define TEXTURE_CACHE_MAX_SIZE 8192 // SOH [Unbound] was 1024

namespace Fast {

static UcodeHandlers ucode_handler_index = ucode_f3dex2;

const static uint32_t f3dex2AttrHandler[] = {
    F3DEX2_G_MTX_PROJECTION, F3DEX2_G_MTX_LOAD,  F3DEX2_G_MTX_PUSH,  F3DEX_G_MTX_NOPUSH,
    F3DEX2_G_CULL_FRONT,     F3DEX2_G_CULL_BACK, F3DEX2_G_CULL_BOTH,
};

const static uint32_t f3dexAttrHandler[] = { F3DEX_G_MTX_PROJECTION, F3DEX_G_MTX_LOAD,   F3DEX_G_MTX_PUSH,
                                             F3DEX_G_MTX_NOPUSH,     F3DEX_G_CULL_FRONT, F3DEX_G_CULL_BACK,
                                             F3DEX_G_CULL_BOTH };

static constexpr std::array ucode_attr_handlers = {
    &f3dexAttrHandler,  // ucode_f3db
    &f3dexAttrHandler,  // ucode_f3d
    &f3dexAttrHandler,  // ucode_f3dex
    &f3dexAttrHandler,  // ucode_f3exb
    &f3dex2AttrHandler, // ucode_f3ex2
    &f3dex2AttrHandler, // ucode_s2dex
};

static uint32_t get_attr(Attribute attr) {
    const auto ucode_map = ucode_attr_handlers[ucode_handler_index];
    // assert(ucode_map->contains(attr) && "Attribute not found in the current ucode handler");
    return (*ucode_map)[attr];
}

static std::string GetPathWithoutFileName(char* filePath) {
    size_t len = strlen(filePath);

    for (size_t i = len - 1; (long)i >= 0; i--) {
        if (filePath[i] == '/' || filePath[i] == '\\') {
            return std::string(filePath).substr(0, i);
        }
    }

    return filePath;
}

// Asking for a file that is loaded already takes less than this.
static constexpr float LOADED_ALREADY_MS = 0.05f;

static std::shared_ptr<Ship::IResource> LoadForPicture(const char* path) {
    const FirstTimeWorkTimer timer(gFirstTimeWorks.files, LOADED_ALREADY_MS);
    return Ship::Context::GetRawInstance()->GetResourceManager()->LoadResourceProcess(path);
}

// By path or hash
template <typename T> static void* PointerForPicture(T file) {
    const FirstTimeWorkTimer timer(gFirstTimeWorks.files, LOADED_ALREADY_MS);
    return Ship::Context::GetRawInstance()->GetResourceManager()->GetResourceRawPointer(file);
}

constexpr size_t MAX_TRI_BUFFER = 256; // must match the backends' vertex buffers

Interpreter::Interpreter() {
    mRsp = new RSP();
    mRdp = new RDP();
    mBufVbo = new float[MAX_TRI_BUFFER * (32 * 3)];
}

Interpreter::~Interpreter() {
    delete mRsp;
    delete mRdp;
    delete[] mBufVbo;
}

static std::weak_ptr<Interpreter> mInstance;
// The hottest commands run once or more per triangle, where locking the weak_ptr is measurable.
static Interpreter* sHotInstance = nullptr;
// Set a cached pointer to the instance so we don't need to go through the window every time
void GfxSetInstance(std::shared_ptr<Interpreter> gfx) {
    mInstance = gfx;
    sHotInstance = gfx.get();
}

// N64 prim_depth is 15-bit (0 near, 0x7FFF far).
static constexpr float N64_PRIM_DEPTH_MAX = 32767.0f;

void Interpreter::Flush() {
    if (mBufVboLen > 0) {
        mRapi->SetCurrentPrimDepth((float)mRdp->prim_depth / N64_PRIM_DEPTH_MAX);
        if (mBufMirrored.has_value()) {
            MirrorNextDraw(*mBufMirrored, false);
        }
        if (mBufWaterTextures.on) {
            mRapi->VaryNextDraw(mBufWaterTextures);
        }
        if (mBufShadeInputs != 0) {
            mRapi->DrawShadowedTriangles(
                mBufVbo, mBufVboLen, mBufVboNumTris,
                { mBufShadows.data(), mBufLights != 0 ? ShadowedTriangles::LIT_FLOATS : ShadowedTriangles::SUN_FLOATS,
                  mBufShadeInputs, mBufSun, mBufLights });
            mBufShadowsLen = 0;
            mBufSun = false;
            mBufLights = 0;
        } else {
            mRapi->DrawTriangles(mBufVbo, mBufVboLen, mBufVboNumTris);
        }
        mBufVboLen = 0;
        mBufVboNumTris = 0;
        if (!mWater.corners.empty()) {
            mWater.draw.corners = mWater.corners.data();
            mWater.draw.count = mWater.corners.size();
            mRapi->DrawWater(mWater.draw);
            mWater.corners.clear();
        }
    }
}

ShaderProgram* Interpreter::LookupOrCreateShaderProgram(uint64_t id0, uint64_t id1) {
    ShaderProgram* prg = mRapi->LookupShader(id0, id1);
    if (prg == nullptr) {
        mRapi->UnloadShader(mRenderingState.mShaderProgram);
        const FirstTimeWorkTimer timer(gFirstTimeWorks.shaders);
        prg = mRapi->CreateAndLoadNewShader(id0, id1);
        mRenderingState.mShaderProgram = prg;
    }
    return prg;
}

const char* Interpreter::CCMUXtoStr(uint32_t ccmux) {
    static constexpr std::array tbl = {
        "G_CCMUX_COMBINED",
        "G_CCMUX_TEXEL0",
        "G_CCMUX_TEXEL1",
        "G_CCMUX_PRIMITIVE",
        "G_CCMUX_SHADE",
        "G_CCMUX_ENVIRONMENT",
        "G_CCMUX_1",
        "G_CCMUX_COMBINED_ALPHA",
        "G_CCMUX_TEXEL0_ALPHA",
        "G_CCMUX_TEXEL1_ALPHA",
        "G_CCMUX_PRIMITIVE_ALPHA",
        "G_CCMUX_SHADE_ALPHA",
        "G_CCMUX_ENV_ALPHA",
        "G_CCMUX_LOD_FRACTION",
        "G_CCMUX_PRIM_LOD_FRAC",
        "G_CCMUX_K5",
    };
    if (ccmux > tbl.size()) {
        return "G_CCMUX_0";
    }
    return tbl[ccmux];
}

// Seems unused
const char* Interpreter::ACMUXtoStr(uint32_t acmux) {
    static constexpr std::array tbl = {
        "G_ACMUX_COMBINED or G_ACMUX_LOD_FRACTION",
        "G_ACMUX_TEXEL0",
        "G_ACMUX_TEXEL1",
        "G_ACMUX_PRIMITIVE",
        "G_ACMUX_SHADE",
        "G_ACMUX_ENVIRONMENT",
        "G_ACMUX_1 or G_ACMUX_PRIM_LOD_FRAC",
        "G_ACMUX_0",
    };
    return tbl[acmux];
}

void Interpreter::GenerateCC(ColorCombiner* comb, const ColorCombinerKey& key) {
    const bool is2Cyc = (key.options & SHADER_OPT(_2CYC)) != 0;

    uint8_t c[2][2][4];
    uint64_t shaderId0 = 0;
    uint64_t shaderId1 = key.options;
    uint8_t shaderInputMapping[2][7] = { { 0 } };
    bool usedTextures[2]{};
    for (uint32_t i = 0; i < 2 && (i == 0 || is2Cyc); i++) {
        uint32_t rgbA = (key.combine_mode >> (i * 28)) & 0xf;
        uint32_t rgbB = (key.combine_mode >> (i * 28 + 4)) & 0xf;
        uint32_t rgbC = (key.combine_mode >> (i * 28 + 8)) & 0x1f;
        uint32_t rgbD = (key.combine_mode >> (i * 28 + 13)) & 7;
        uint32_t alphaA = (key.combine_mode >> (i * 28 + 16)) & 7;
        uint32_t alphaB = (key.combine_mode >> (i * 28 + 16 + 3)) & 7;
        uint32_t alphaC = (key.combine_mode >> (i * 28 + 16 + 6)) & 7;
        uint32_t alphaD = (key.combine_mode >> (i * 28 + 16 + 9)) & 7;

        if (rgbA >= 8) {
            rgbA = G_CCMUX_0;
        }
        if (rgbB >= 8) {
            rgbB = G_CCMUX_0;
        }
        if (rgbC >= 16) {
            rgbC = G_CCMUX_0;
        }
        if (rgbD == 7) {
            rgbD = G_CCMUX_0;
        }

        if (rgbA == rgbB || rgbC == G_CCMUX_0) {
            // Normalize
            rgbA = G_CCMUX_0;
            rgbB = G_CCMUX_0;
            rgbC = G_CCMUX_0;
        }
        if (alphaA == alphaB || alphaC == G_ACMUX_0) {
            // Normalize
            alphaA = G_ACMUX_0;
            alphaB = G_ACMUX_0;
            alphaC = G_ACMUX_0;
        }
        if (i == 1) {
            if (rgbA != G_CCMUX_COMBINED && rgbB != G_CCMUX_COMBINED && rgbC != G_CCMUX_COMBINED &&
                rgbD != G_CCMUX_COMBINED) {
                // First cycle RGB not used, so clear it away
                c[0][0][0] = c[0][0][1] = c[0][0][2] = c[0][0][3] = G_CCMUX_0;
            }
            if (rgbC != G_CCMUX_COMBINED_ALPHA && alphaA != G_ACMUX_COMBINED && alphaB != G_ACMUX_COMBINED &&
                alphaD != G_ACMUX_COMBINED) {
                // First cycle ALPHA not used, so clear it away
                c[0][1][0] = c[0][1][1] = c[0][1][2] = c[0][1][3] = G_ACMUX_0;
            }
        }

        c[i][0][0] = rgbA;
        c[i][0][1] = rgbB;
        c[i][0][2] = rgbC;
        c[i][0][3] = rgbD;
        c[i][1][0] = alphaA;
        c[i][1][1] = alphaB;
        c[i][1][2] = alphaC;
        c[i][1][3] = alphaD;
    }
    if (!is2Cyc) {
        for (uint32_t i = 0; i < 2; i++) {
            for (uint32_t k = 0; k < 4; k++) {
                c[1][i][k] = i == 0 ? G_CCMUX_0 : G_ACMUX_0;
            }
        }

        // In 1-cycle mode, TEXEL1 returns the same value as TEXEL0.
        // Remap combiner inputs so the shader samples from the correct slot.
        // Ex: TEXEL1/TEXEL1_ALPHA → TEXEL0/TEXEL0_ALPHA
        for (uint32_t k = 0; k < 4; k++) {
            if (c[0][0][k] == G_CCMUX_TEXEL1)
                c[0][0][k] = G_CCMUX_TEXEL0;
            if (c[0][0][k] == G_CCMUX_TEXEL1_ALPHA)
                c[0][0][k] = G_CCMUX_TEXEL0_ALPHA;
            if (c[0][1][k] == G_ACMUX_TEXEL1)
                c[0][1][k] = G_ACMUX_TEXEL0;
        }
    }
    {
        uint8_t inputNumber[32] = { 0 };
        uint32_t nextInputNumber = SHADER_INPUT_1;
        for (uint32_t i = 0; i < 2 && (i == 0 || is2Cyc); i++) {
            for (uint32_t j = 0; j < 4; j++) {
                // Mux values 6/7/15 are overloaded by slot. Only B (value 6 = CENTER, 7 = K4)
                // and C (value 6 = SCALE, 15 = K5) carry chroma-key/convert inputs; A and D
                // reuse those values for unrelated constants.
                if (j == 1 && c[i][0][j] == G_CCMUX_CENTER) {
                    c[i][0][j] = G_CCMUX_KEY_CENTER;
                } else if (j == 1 && c[i][0][j] == G_CCMUX_K4) {
                    c[i][0][j] = G_CCMUX_CONVERT_K4;
                } else if (j == 2 && c[i][0][j] == G_CCMUX_SCALE) {
                    c[i][0][j] = G_CCMUX_KEY_SCALE;
                } else if (j == 2 && c[i][0][j] == G_CCMUX_K5) {
                    c[i][0][j] = G_CCMUX_CONVERT_K5;
                }
                uint32_t val = 0;
                switch (c[i][0][j]) {
                    case G_CCMUX_0:
                        val = SHADER_0;
                        break;
                    case G_CCMUX_1:
                        val = SHADER_1;
                        break;
                    case G_CCMUX_TEXEL0:
                        val = SHADER_TEXEL0;
                        // Set the opposite texture when reading from the second cycle color options
                        if (i == 0) {
                            usedTextures[0] = true;
                        } else {
                            usedTextures[1] = true;
                        }
                        break;
                    case G_CCMUX_TEXEL1:
                        val = SHADER_TEXEL1;
                        if (i == 0) {
                            usedTextures[1] = true;
                        } else {
                            usedTextures[0] = true;
                        }
                        break;
                    case G_CCMUX_TEXEL0_ALPHA:
                        val = SHADER_TEXEL0A;
                        if (i == 0) {
                            usedTextures[0] = true;
                        } else {
                            usedTextures[1] = true;
                        }
                        break;
                    case G_CCMUX_TEXEL1_ALPHA:
                        val = SHADER_TEXEL1A;
                        if (i == 0) {
                            usedTextures[1] = true;
                        } else {
                            usedTextures[0] = true;
                        }
                        break;
                    case G_CCMUX_NOISE:
                        val = SHADER_NOISE;
                        break;
                    case G_CCMUX_PRIMITIVE:
                    case G_CCMUX_PRIMITIVE_ALPHA:
                    case G_CCMUX_PRIM_LOD_FRAC:
                    case G_CCMUX_SHADE:
                    case G_CCMUX_ENVIRONMENT:
                    case G_CCMUX_ENV_ALPHA:
                    case G_CCMUX_LOD_FRACTION:
                    case G_CCMUX_KEY_CENTER:
                    case G_CCMUX_KEY_SCALE:
                    case G_CCMUX_CONVERT_K4:
                    case G_CCMUX_CONVERT_K5:
                        if (inputNumber[c[i][0][j]] == 0) {
                            shaderInputMapping[0][nextInputNumber - 1] = c[i][0][j];
                            inputNumber[c[i][0][j]] = nextInputNumber++;
                        }
                        val = inputNumber[c[i][0][j]];
                        break;
                    case G_CCMUX_COMBINED:
                        val = SHADER_COMBINED;
                        break;
                    default:
                        fprintf(stderr, "Unsupported ccmux: %d\n", c[i][0][j]);
                        break;
                }
                shaderId0 |= (uint64_t)val << (i * 32 + j * 4);
            }
        }
    }
    {
        uint8_t inputNumber[16] = { 0 };
        uint32_t nextInputNumber = SHADER_INPUT_1;
        for (uint32_t i = 0; i < 2; i++) {
            for (uint32_t j = 0; j < 4; j++) {
                uint32_t val = 0;
                switch (c[i][1][j]) {
                    case G_ACMUX_0:
                        val = SHADER_0;
                        break;
                    case G_ACMUX_TEXEL0:
                        val = SHADER_TEXEL0;
                        // Set the opposite texture when reading from the second cycle color options
                        if (i == 0) {
                            usedTextures[0] = true;
                        } else {
                            usedTextures[1] = true;
                        }
                        break;
                    case G_ACMUX_TEXEL1:
                        val = SHADER_TEXEL1;
                        if (i == 0) {
                            usedTextures[1] = true;
                        } else {
                            usedTextures[0] = true;
                        }
                        break;
                    case G_ACMUX_LOD_FRACTION:
                        // case G_ACMUX_COMBINED: same numerical value
                        if (j != 2) {
                            val = SHADER_COMBINED;
                            break;
                        }
                        c[i][1][j] = G_CCMUX_LOD_FRACTION;
                        [[fallthrough]]; // for G_ACMUX_LOD_FRACTION
                    case G_ACMUX_1:
                        // case G_ACMUX_PRIM_LOD_FRAC: same numerical value
                        if (j != 2) {
                            val = SHADER_1;
                            break;
                        }
                        [[fallthrough]]; // for G_ACMUX_PRIM_LOD_FRAC
                    case G_ACMUX_PRIMITIVE:
                    case G_ACMUX_SHADE:
                    case G_ACMUX_ENVIRONMENT:
                        if (inputNumber[c[i][1][j]] == 0) {
                            shaderInputMapping[1][nextInputNumber - 1] = c[i][1][j];
                            inputNumber[c[i][1][j]] = nextInputNumber++;
                        }
                        val = inputNumber[c[i][1][j]];
                        break;
                }
                shaderId0 |= (uint64_t)val << (i * 32 + 16 + j * 4);
            }
        }
    }
    comb->shader_id0 = shaderId0;
    comb->shader_id1 = shaderId1;
    comb->usedTextures[0] = usedTextures[0];
    comb->usedTextures[1] = usedTextures[1];
    // The second cycle has the textures the other way round.
    const auto alpha_reads = [&c](int i, int mux) { return std::find(c[i][1], c[i][1] + 4, mux) != c[i][1] + 4; };
    if (alpha_reads(0, G_ACMUX_TEXEL0) || alpha_reads(1, G_ACMUX_TEXEL1)) {
        comb->alphaTexture = 0;
    } else {
        comb->alphaTexture = alpha_reads(0, G_ACMUX_TEXEL1) || alpha_reads(1, G_ACMUX_TEXEL0) ? 1 : -1;
    }
    // comb->prg = gfx_lookup_or_create_mShaderProgram(shader_id0, shader_id1);
    memcpy(comb->shader_input_mapping, shaderInputMapping, sizeof(shaderInputMapping));
}

ColorCombiner* Interpreter::LookupOrCreateColorCombiner(const ColorCombinerKey& key) {
    if (mPrevCombiner != mColorCombinerPool.end() && mPrevCombiner->first == key) {
        return &mPrevCombiner->second;
    }
    mPrevCombiner = mColorCombinerPool.find(key);
    if (mPrevCombiner != mColorCombinerPool.end()) {
        return &mPrevCombiner->second;
    }
    Flush();
    mPrevCombiner = mColorCombinerPool.insert(std::make_pair(key, ColorCombiner())).first;
    GenerateCC(&mPrevCombiner->second, key);
    return &mPrevCombiner->second;
}

void Interpreter::SetResolvedResourceCacheEnabled(bool enabled) {
    mResolvedResourceCacheEnabled = enabled;
    if (!enabled) {
        mResolvedResourceCache.clear();
    }
}

// Texture binds resolve the same paths every frame; skip the resource
// manager's string/hash/mutex work by memoizing on the pointer.
std::shared_ptr<Ship::IResource> Interpreter::ResolveResourceCached(const char* path) {
    if (path == nullptr) {
        return nullptr;
    }
    if (!mResolvedResourceCacheEnabled) {
        return LoadForPicture(path);
    }
    auto it = mResolvedResourceCache.find(path);
    if (it != mResolvedResourceCache.end()) {
        return it->second;
    }
    auto res = LoadForPicture(path);
    // Only memoize a hit. The resource manager caches its own misses, so re-asking
    // for one is cheap, and CacheExternalResource can turn a path that missed into a
    // valid resource at runtime. A memoized null would outlive the resource itself.
    if (res != nullptr) {
        mResolvedResourceCache[path] = res;
    }
    return res;
}

// The files that a room needs. Every file is loaded only once, and only as long as nobody asked for another room.
struct Interpreter::LoadAheadPlan {
    BackgroundWorkers* workers;
    std::shared_ptr<Ship::ResourceManager> resources;
    std::atomic<bool> dropped = false;
    std::mutex mutex;
    std::unordered_set<uint64_t> files; // by hash, the same as in the archives
};

void Interpreter::LoadAhead(const std::vector<std::string>& now, const std::vector<std::string>& later) {
#ifndef __EMSCRIPTEN__ // Browser builds have no threads. There every file is loaded when it is needed, as before.
    if (mFileWorkers == nullptr) {
        mFileWorkers = std::make_unique<BackgroundWorkers>(2, []() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        });
    }
    if (mLoadAheadPlan != nullptr) {
        mLoadAheadPlan->dropped = true;
    }
    mLoadAheadPlan = std::make_shared<LoadAheadPlan>();
    mLoadAheadPlan->workers = mFileWorkers.get();
    mLoadAheadPlan->resources = Ship::Context::GetRawInstance()->GetResourceManager();
    for (const std::string& path : now) {
        AddToPlan(mLoadAheadPlan, path, true);
    }
    for (const std::string& path : later) {
        AddToPlan(mLoadAheadPlan, path, false);
    }
#endif
}

void Interpreter::AddToPlan(const std::shared_ptr<LoadAheadPlan>& plan, const std::string& path, bool urgent) {
    const std::string file = plan->resources->OtrSignatureCheck(path.c_str()) ? path.substr(7) : path;
    {
        const std::lock_guard lock(plan->mutex);
        if (!plan->files.insert(CRC64(file.c_str())).second) {
            return;
        }
    }
    plan->workers->Add([plan, file, urgent]() { LoadFileAhead(plan, file, urgent); }, urgent);
}

// Runs on a thread of its own.
void Interpreter::LoadFileAhead(const std::shared_ptr<LoadAheadPlan>& plan, const std::string& path, bool urgent) {
    if (plan->dropped) {
        return;
    }
    std::shared_ptr<DisplayList> list;
    try {
        list = std::dynamic_pointer_cast<DisplayList>(plan->resources->LoadResourceProcess(path));
    } catch (const std::exception& e) { SPDLOG_ERROR("Loading {} ahead failed: {}", path, e.what()); }
    if (list == nullptr) {
        return; // vertices or a texture
    }

    const std::unordered_set<const char*> strings(list->Strings.begin(), list->Strings.end());
    uint64_t last = 0; // most vertices come from the same file as those before
    const std::vector<Gfx>& commands = list->Instructions;
    for (size_t i = 0; i < commands.size() && !plan->dropped; i++) {
        switch ((int8_t)(commands[i].words.w0 >> 24)) {
            case OTR_G_SETTIMG_OTR_HASH:
            case OTR_G_DL_OTR_HASH:
            case OTR_G_VTX_OTR_HASH:
            case OTR_G_BRANCH_Z_OTR:
            case OTR_G_MTX_OTR:
                if (++i < commands.size()) {
                    const uint64_t hash = ((uint64_t)commands[i].words.w0 << 32) + commands[i].words.w1;
                    if (hash != last) {
                        last = hash;
                        const char* file = plan->resources->GetArchiveManager()->HashToCString(hash);
                        if (file != nullptr) {
                            AddToPlan(plan, file, urgent);
                        }
                    }
                }
                break;
            case OTR_G_MARKER:
            case OTR_G_MOVEMEM_HASH:
                i++;
                break;
            case OTR_G_SETTIMG_OTR_FILEPATH:
            case OTR_G_DL_OTR_FILEPATH:
            case OTR_G_VTX_OTR_FILEPATH:
            case OTR_G_MTX_OTR_FILEPATH: {
                const char* file = (const char*)commands[i].words.w1;
                if (strings.contains(file)) {
                    AddToPlan(plan, file, urgent);
                }
                break;
            }
        }
    }
}

void Interpreter::TextureCacheClear() {
    for (const auto& entry : mTextureCache.map) {
        mTextureCache.free_texture_ids.push_back(entry.second.texture_id);
    }
    mTextureCache.map.clear();
    mTextureCache.lru.clear();
    mResolvedResourceCache.clear();
    // Other assets may be in use from now on. The meshes are freed before the next frame, on the render thread.
    mStaticRunsStale = true;
    // Pre-allocate buckets so the map never rehashes during normal operation.
    // Rehashing invalidates all iterators, including those stored in LRU entries.
    mTextureCache.map.reserve(TEXTURE_CACHE_MAX_SIZE);
    // Null rendering-state pointers — they pointed into map nodes that are now freed.
    std::fill(std::begin(mRenderingState.mTextures), std::end(mRenderingState.mTextures), nullptr);
}

void Interpreter::ShaderCacheClear() {
    mRapi->ClearShaderCache();
}

bool Interpreter::TextureCacheLookup(int i, const TextureCacheKey& key) {
    TextureCacheMap::iterator it = mTextureCache.map.find(key);
    TextureCacheNode** n = &mRenderingState.mTextures[i];

    if (it != mTextureCache.map.end()) {
        mRapi->SelectTexture(i, it->second.texture_id);
        *n = &*it;
        mTextureCache.lru.splice(mTextureCache.lru.end(), mTextureCache.lru,
                                 it->second.lru_location); // move to back
        return true;
    }

    if (mTextureCache.map.size() >= TEXTURE_CACHE_MAX_SIZE) {
        // Remove the texture that was least recently used
        it = mTextureCache.lru.front().it;
        mTextureCache.free_texture_ids.push_back(it->second.texture_id);
        for (int j = 0; j < SHADER_MAX_TEXTURES; j++) {
            if (mRenderingState.mTextures[j] == &*it)
                mRenderingState.mTextures[j] = nullptr;
        }
        mTextureCache.map.erase(it);
        mTextureCache.lru.pop_front();
    }

    uint32_t texture_id;
    if (!mTextureCache.free_texture_ids.empty()) {
        texture_id = mTextureCache.free_texture_ids.back();
        mTextureCache.free_texture_ids.pop_back();
    } else {
        texture_id = mRapi->NewTexture();
    }

    it = mTextureCache.map.insert(std::make_pair(key, TextureCacheValue())).first;
    TextureCacheNode* node = &*it;
    node->second.texture_id = texture_id;
    node->second.lru_location = mTextureCache.lru.insert(mTextureCache.lru.end(), { it });

    mRapi->SelectTexture(i, texture_id);
    mRapi->SetSamplerParameters(i, false, 0, 0);
    *n = node;
    return false;
}

std::string_view Interpreter::GetBaseTexturePath(std::string_view path) {
    if (path.starts_with(Ship::IResource::gAltAssetPrefix)) {
        return path.substr(Ship::IResource::gAltAssetPrefix.length());
    }

    return path;
}

void Interpreter::TextureCacheDelete(const uint8_t* origAddr) {
    while (mTextureCache.map.bucket_count() > 0) {
        TextureCacheKey key = { origAddr, { 0 }, 0, 0, 0 }; // bucket index only depends on the address
        size_t bucket = mTextureCache.map.bucket(key);
        bool again = false;
        for (auto it = mTextureCache.map.begin(bucket); it != mTextureCache.map.end(bucket); ++it) {
            if (it->first.texture_addr == origAddr) {
                for (int j = 0; j < SHADER_MAX_TEXTURES; j++) {
                    if (mRenderingState.mTextures[j] == &*it)
                        mRenderingState.mTextures[j] = nullptr;
                }
                mTextureCache.lru.erase(it->second.lru_location);
                mTextureCache.free_texture_ids.push_back(it->second.texture_id);
                mTextureCache.map.erase(it->first);
                again = true;
                break;
            }
        }
        if (!again) {
            break;
        }
    }
}

// Pick the per-line byte width for texture decode. Prefer the DRAM stride from
// loaded_texture when it looks like real per-line info (differs from total size).
// Fall back to the TMEM tile stride when loaded sizes match total (LoadBlock with
// width=1, where line_size == full_image_line_size == size).
static uint32_t GetEffectiveLineSize(uint32_t lineSizeBytes, uint32_t fullImageLineSizeBytes, uint32_t sizeBytes,
                                     uint32_t tileLineSizeBytes) {
    if ((lineSizeBytes != sizeBytes || fullImageLineSizeBytes != sizeBytes) && lineSizeBytes > 0) {
        return lineSizeBytes;
    }
    return tileLineSizeBytes;
}

static uint32_t GetTileSizeFromCoordinates(float low, float high) {
    // An unset tile (high <= low) defines no region; return 0 so callers skip the tile-region clamp
    // instead of collapsing the texture to the phantom 1-texel size the +4 formula would yield.
    if (high <= low) {
        return 0;
    }
    return static_cast<uint32_t>(lroundf((high - low + 4.0f) / 4.0f));
}

// Loaded size is HD-scaled but the tile region is raw N64 texels; normalize before comparing.
static bool IsPyramidLike(uint32_t width, uint32_t height, uint32_t tileW, uint32_t tileH, float hByteScale,
                          float vPixelScale) {
    const float hs = hByteScale > 0.0f ? hByteScale : 1.0f;
    const float vs = vPixelScale > 0.0f ? vPixelScale : 1.0f;
    const uint32_t loadedPixels = static_cast<uint32_t>(width / hs) * static_cast<uint32_t>(height / vs);
    const uint32_t renderedPixels = tileW * tileH;
    return renderedPixels > 0 && loadedPixels > renderedPixels && loadedPixels * 8 < renderedPixels * 13; // < 1.625x
}

void Interpreter::ImportTextureRgba16(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureRgba16: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t line_size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t widthBytes = GetEffectiveLineSize(line_size_bytes, fullImageLineSizeBytes, sizeBytes,
                                               mRdp->texture_tile[tile].line_size_bytes);
    uint32_t width = widthBytes / 2;
    uint32_t height = widthBytes > 0 ? sizeBytes / widthBytes : 0;

    // Clamp to the rendered region only when the loaded buffer is ~1.33x of it (mipmap
    // pyramid signature). Window-scrolling tiles have loaded ≈ rendered or loaded >> rendered;
    // skip both. CLAMP wrap mode always opts in.
    uint32_t tile_w = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].uls, mRdp->texture_tile[tile].lrs);
    uint32_t tile_h = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].ult, mRdp->texture_tile[tile].lrt);
    bool pyramidLike = IsPyramidLike(width, height, tile_w, tile_h, metadata->h_byte_scale, metadata->v_pixel_scale);
    bool clampS = (mRdp->texture_tile[tile].cms & G_TX_CLAMP) != 0;
    bool clampT = (mRdp->texture_tile[tile].cmt & G_TX_CLAMP) != 0;
    // A masked axis wraps every 2^mask texels, so trim an over-loaded texture back to that.
    // Skip a mask smaller than the tile region though - that's stale tile state, not a real load.
    uint32_t maskW = mRdp->texture_tile[tile].masks;
    uint32_t maskH = mRdp->texture_tile[tile].maskt;
    if (maskW != 0 && (1u << maskW) >= tile_w && (1u << maskW) < width) {
        width = 1u << maskW;
    }
    if (maskH != 0 && (1u << maskH) >= tile_h && (1u << maskH) < height) {
        height = 1u << maskH;
    }
    if ((pyramidLike || clampS) && tile_w > 0 && tile_w < width) {
        width = tile_w;
    }
    if ((pyramidLike || clampT) && tile_h > 0 && tile_h < height) {
        height = tile_h;
    }

    // A single line of pixels should not equal the entire image (height == 1 non-withstanding)
    if (fullImageLineSizeBytes == sizeBytes) {
        fullImageLineSizeBytes = width * 2;
    }

    uint32_t i = 0;

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t clrIdx = (y * (fullImageLineSizeBytes / 2)) + (x);

            uint16_t col16 = (addr[2 * clrIdx] << 8) | addr[2 * clrIdx + 1];
            uint8_t a = col16 & 1;
            uint8_t r = col16 >> 11;
            uint8_t g = (col16 >> 6) & 0x1f;
            uint8_t b = (col16 >> 1) & 0x1f;
            mTexUploadBuffer[4 * i + 0] = SCALE_5_8(r);
            mTexUploadBuffer[4 * i + 1] = SCALE_5_8(g);
            mTexUploadBuffer[4 * i + 2] = SCALE_5_8(b);
            mTexUploadBuffer[4 * i + 3] = a ? 255 : 0;

            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureRgba32(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureRgba32: null texture address for tile {}", tile);
        return;
    }

    uint32_t size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t full_image_line_size_bytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t line_size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t widthBytes = GetEffectiveLineSize(line_size_bytes, full_image_line_size_bytes, size_bytes,
                                               mRdp->texture_tile[tile].line_size_bytes * 2);
    uint32_t width = widthBytes / 4;
    uint32_t height = widthBytes > 0 ? size_bytes / widthBytes : 0;

    // Clamp to the rendered region only when the loaded buffer is ~1.33x of it (mipmap
    // pyramid signature). Window-scrolling tiles have loaded ≈ rendered or loaded >> rendered;
    // skip both. CLAMP wrap mode always opts in.
    uint32_t tile_w = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].uls, mRdp->texture_tile[tile].lrs);
    uint32_t tile_h = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].ult, mRdp->texture_tile[tile].lrt);
    bool pyramidLike = IsPyramidLike(width, height, tile_w, tile_h, metadata->h_byte_scale, metadata->v_pixel_scale);
    bool clampS = (mRdp->texture_tile[tile].cms & G_TX_CLAMP) != 0;
    bool clampT = (mRdp->texture_tile[tile].cmt & G_TX_CLAMP) != 0;
    // A masked axis wraps every 2^mask texels, so trim an over-loaded texture back to that.
    // Skip a mask smaller than the tile region though - that's stale tile state, not a real load.
    uint32_t maskW = mRdp->texture_tile[tile].masks;
    uint32_t maskH = mRdp->texture_tile[tile].maskt;
    if (maskW != 0 && (1u << maskW) >= tile_w && (1u << maskW) < width) {
        width = 1u << maskW;
    }
    if (maskH != 0 && (1u << maskH) >= tile_h && (1u << maskH) < height) {
        height = 1u << maskH;
    }
    if ((pyramidLike || clampS) && tile_w > 0 && tile_w < width) {
        width = tile_w;
    }
    if ((pyramidLike || clampT) && tile_h > 0 && tile_h < height) {
        height = tile_h;
    }

    if (full_image_line_size_bytes == size_bytes) {
        full_image_line_size_bytes = width * 4;
    }

    // Copy pixel by pixel, respecting full image stride (handles sub-tile loads)
    uint32_t fullImageStridePixels = full_image_line_size_bytes / 4;
    uint32_t i = 0;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t srcIdx = y * fullImageStridePixels + x;
            mTexUploadBuffer[4 * i + 0] = addr[4 * srcIdx + 0];
            mTexUploadBuffer[4 * i + 1] = addr[4 * srcIdx + 1];
            mTexUploadBuffer[4 * i + 2] = addr[4 * srcIdx + 2];
            mTexUploadBuffer[4 * i + 3] = addr[4 * srcIdx + 3];
            i++;
        }
    }
    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureIA4(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureIA4: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t lineSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t widthBytes = GetEffectiveLineSize(lineSizeBytes, fullImageLineSizeBytes, sizeBytes,
                                               mRdp->texture_tile[tile].line_size_bytes);
    uint32_t width = widthBytes * 2;
    uint32_t height = widthBytes > 0 ? sizeBytes / widthBytes : 0;

    if (fullImageLineSizeBytes == sizeBytes) {
        fullImageLineSizeBytes = widthBytes;
    }

    uint32_t i = 0;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t srcPixelIdx = y * (fullImageLineSizeBytes * 2) + x;
            uint8_t byte = addr[srcPixelIdx / 2];
            uint8_t part = (byte >> (4 - (srcPixelIdx % 2) * 4)) & 0xf;
            uint8_t intensity = part >> 1;
            uint8_t alpha = part & 1;
            mTexUploadBuffer[4 * i + 0] = SCALE_3_8(intensity);
            mTexUploadBuffer[4 * i + 1] = SCALE_3_8(intensity);
            mTexUploadBuffer[4 * i + 2] = SCALE_3_8(intensity);
            mTexUploadBuffer[4 * i + 3] = alpha ? 255 : 0;
            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureIA8(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureIA8: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t lineSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t width = GetEffectiveLineSize(lineSizeBytes, fullImageLineSizeBytes, sizeBytes,
                                          mRdp->texture_tile[tile].line_size_bytes);
    uint32_t height = width > 0 ? sizeBytes / width : 0;

    if (fullImageLineSizeBytes == sizeBytes) {
        fullImageLineSizeBytes = width;
    }

    uint32_t i = 0;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t srcIdx = y * fullImageLineSizeBytes + x;
            uint8_t intensity = addr[srcIdx] >> 4;
            uint8_t alpha = addr[srcIdx] & 0xf;
            mTexUploadBuffer[4 * i + 0] = SCALE_4_8(intensity);
            mTexUploadBuffer[4 * i + 1] = SCALE_4_8(intensity);
            mTexUploadBuffer[4 * i + 2] = SCALE_4_8(intensity);
            mTexUploadBuffer[4 * i + 3] = SCALE_4_8(alpha);
            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureIA16(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureIA16: null texture address for tile {}", tile);
        return;
    }

    uint32_t size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t full_image_line_size_bytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t line_size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t widthBytes = GetEffectiveLineSize(line_size_bytes, full_image_line_size_bytes, size_bytes,
                                               mRdp->texture_tile[tile].line_size_bytes);
    uint32_t width = widthBytes / 2;
    uint32_t height = widthBytes > 0 ? size_bytes / widthBytes : 0;

    // A single line of pixels should not equal the entire image (height == 1 non-withstanding)
    if (full_image_line_size_bytes == size_bytes) {
        full_image_line_size_bytes = width * 2;
    }

    uint32_t i = 0;

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t clrIdx = (y * (full_image_line_size_bytes / 2)) + (x);

            uint8_t intensity = addr[2 * clrIdx];
            uint8_t alpha = addr[2 * clrIdx + 1];
            uint8_t r = intensity;
            uint8_t g = intensity;
            uint8_t b = intensity;
            mTexUploadBuffer[4 * i + 0] = r;
            mTexUploadBuffer[4 * i + 1] = g;
            mTexUploadBuffer[4 * i + 2] = b;
            mTexUploadBuffer[4 * i + 3] = alpha;

            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureI4(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureI4: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t lineSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t widthBytes = GetEffectiveLineSize(lineSizeBytes, fullImageLineSizeBytes, sizeBytes,
                                               mRdp->texture_tile[tile].line_size_bytes);
    uint32_t width = widthBytes * 2;
    uint32_t height = widthBytes > 0 ? sizeBytes / widthBytes : 0;

    // A single line of pixels should not equal the entire image (height == 1 non-withstanding)
    if (fullImageLineSizeBytes == sizeBytes) {
        fullImageLineSizeBytes = width / 2;
    }

    uint32_t i = 0;

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t clrIdx = (y * (fullImageLineSizeBytes * 2)) + (x);

            uint8_t byte = addr[clrIdx / 2];
            uint8_t part = (byte >> (4 - (clrIdx % 2) * 4)) & 0xf;
            uint8_t intensity = part;
            uint8_t r = intensity;
            uint8_t g = intensity;
            uint8_t b = intensity;
            uint8_t a = intensity;
            mTexUploadBuffer[4 * i + 0] = SCALE_4_8(r);
            mTexUploadBuffer[4 * i + 1] = SCALE_4_8(g);
            mTexUploadBuffer[4 * i + 2] = SCALE_4_8(b);
            mTexUploadBuffer[4 * i + 3] = SCALE_4_8(a);

            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureI8(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureI8: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t lineSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    uint32_t width = GetEffectiveLineSize(lineSizeBytes, fullImageLineSizeBytes, sizeBytes,
                                          mRdp->texture_tile[tile].line_size_bytes);
    uint32_t height = width > 0 ? sizeBytes / width : 0;

    if (fullImageLineSizeBytes == sizeBytes) {
        fullImageLineSizeBytes = width;
    }

    uint32_t i = 0;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint8_t intensity = addr[y * fullImageLineSizeBytes + x];
            mTexUploadBuffer[4 * i + 0] = intensity;
            mTexUploadBuffer[4 * i + 1] = intensity;
            mTexUploadBuffer[4 * i + 2] = intensity;
            mTexUploadBuffer[4 * i + 3] = intensity;
            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureCi4(int tile, bool importReplacement) {
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureCi4: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t lineSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;
    uint32_t palIdx = mRdp->texture_tile[tile].palette; // 0-15

    const uint8_t* palette;

    if (mRdp->palettes[palIdx / 8] == nullptr) {
        SPDLOG_WARN("CI4: null palette slot {} for palIdx={}", palIdx / 8, palIdx);
        return;
    }
    palette = mRdp->palettes[palIdx / 8] + (palIdx % 8) * 16 * 2;

    uint32_t baseLineSizeBytes = GetEffectiveLineSize(lineSizeBytes, fullImageLineSizeBytes, sizeBytes,
                                                      mRdp->texture_tile[tile].line_size_bytes);
    uint32_t resultLineSizeBytes = baseLineSizeBytes;

    if (metadata->h_byte_scale != 1) {
        resultLineSizeBytes *= metadata->h_byte_scale;
    }

    // CI4: 2 pixels per byte
    uint32_t width = resultLineSizeBytes * 2;
    uint32_t height = resultLineSizeBytes > 0 ? sizeBytes / resultLineSizeBytes : 0;

    // Clamp to the rendered region only when the loaded buffer is ~1.33x of it (mipmap
    // pyramid signature). Window-scrolling tiles have loaded ≈ rendered or loaded >> rendered;
    // skip both. CLAMP wrap mode always opts in.
    uint32_t tile_w = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].uls, mRdp->texture_tile[tile].lrs);
    uint32_t tile_h = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].ult, mRdp->texture_tile[tile].lrt);
    bool pyramidLike = IsPyramidLike(width, height, tile_w, tile_h, metadata->h_byte_scale, metadata->v_pixel_scale);
    bool clampS = (mRdp->texture_tile[tile].cms & G_TX_CLAMP) != 0;
    bool clampT = (mRdp->texture_tile[tile].cmt & G_TX_CLAMP) != 0;
    // A masked axis wraps every 2^mask texels, so trim an over-loaded texture back to that.
    // Skip a mask smaller than the tile region though - that's stale tile state, not a real load.
    uint32_t maskW = mRdp->texture_tile[tile].masks;
    uint32_t maskH = mRdp->texture_tile[tile].maskt;
    if (maskW != 0 && (1u << maskW) >= tile_w && (1u << maskW) < width) {
        width = 1u << maskW;
    }
    if (maskH != 0 && (1u << maskH) >= tile_h && (1u << maskH) < height) {
        height = 1u << maskH;
    }
    if ((pyramidLike || clampS) && tile_w > 0 && tile_w < width) {
        width = tile_w;
    }
    if ((pyramidLike || clampT) && tile_h > 0 && tile_h < height) {
        height = tile_h;
    }

    if (fullImageLineSizeBytes == sizeBytes) {
        fullImageLineSizeBytes = resultLineSizeBytes;
    }

    uint32_t i = 0;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t srcPixelIdx = y * (fullImageLineSizeBytes * 2) + x;
            uint8_t byte = addr[srcPixelIdx / 2];
            uint8_t idx = (byte >> (4 - (srcPixelIdx % 2) * 4)) & 0xf;
            uint16_t col16 = (palette[idx * 2] << 8) | palette[idx * 2 + 1]; // Big endian load
            uint8_t a = col16 & 1;
            uint8_t r = col16 >> 11;
            uint8_t g = (col16 >> 6) & 0x1f;
            uint8_t b = (col16 >> 1) & 0x1f;
            mTexUploadBuffer[4 * i + 0] = SCALE_5_8(r);
            mTexUploadBuffer[4 * i + 1] = SCALE_5_8(g);
            mTexUploadBuffer[4 * i + 2] = SCALE_5_8(b);
            mTexUploadBuffer[4 * i + 3] = a ? 255 : 0;
            i++;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureCi8(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureCi8: null texture address for tile {}", tile);
        return;
    }

    uint32_t sizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t lineSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    if (mRdp->palettes[0] == nullptr || mRdp->palettes[1] == nullptr) {
        SPDLOG_WARN("CI8: null palette (pal0={}, pal1={})", static_cast<const void*>(mRdp->palettes[0]),
                    static_cast<const void*>(mRdp->palettes[1]));
        return;
    }

    for (uint32_t i = 0, j = 0; i < sizeBytes; j += fullImageLineSizeBytes - lineSizeBytes) {
        for (uint32_t k = 0; k < lineSizeBytes; i++, k++, j++) {
            uint8_t idx = addr[j];
            uint16_t col16 = (mRdp->palettes[idx / 128][(idx % 128) * 2] << 8) |
                             mRdp->palettes[idx / 128][(idx % 128) * 2 + 1]; // Big endian load
            uint8_t a = col16 & 1;
            uint8_t r = col16 >> 11;
            uint8_t g = (col16 >> 6) & 0x1f;
            uint8_t b = (col16 >> 1) & 0x1f;
            mTexUploadBuffer[4 * i + 0] = SCALE_5_8(r);
            mTexUploadBuffer[4 * i + 1] = SCALE_5_8(g);
            mTexUploadBuffer[4 * i + 2] = SCALE_5_8(b);
            mTexUploadBuffer[4 * i + 3] = a ? 255 : 0;
        }
    }

    uint32_t baseLineSizeBytes = GetEffectiveLineSize(lineSizeBytes, fullImageLineSizeBytes, sizeBytes,
                                                      mRdp->texture_tile[tile].line_size_bytes);
    uint32_t resultLineSizeBytes = baseLineSizeBytes;
    if (metadata->h_byte_scale != 1) {
        resultLineSizeBytes *= metadata->h_byte_scale;
    }

    uint32_t width = resultLineSizeBytes;
    uint32_t height = resultLineSizeBytes > 0 ? sizeBytes / resultLineSizeBytes : 0;

    // Clamp to the rendered region only when the loaded buffer is ~1.33x of it (mipmap
    // pyramid signature). Window-scrolling tiles have loaded ≈ rendered or loaded >> rendered;
    // skip both. CLAMP wrap mode always opts in.
    uint32_t tile_w = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].uls, mRdp->texture_tile[tile].lrs);
    uint32_t tile_h = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].ult, mRdp->texture_tile[tile].lrt);
    bool pyramidLike = IsPyramidLike(width, height, tile_w, tile_h, metadata->h_byte_scale, metadata->v_pixel_scale);
    bool clampS = (mRdp->texture_tile[tile].cms & G_TX_CLAMP) != 0;
    bool clampT = (mRdp->texture_tile[tile].cmt & G_TX_CLAMP) != 0;
    // A masked axis wraps every 2^mask texels, so trim an over-loaded texture back to that.
    // Skip a mask smaller than the tile region though - that's stale tile state, not a real load.
    uint32_t maskW = mRdp->texture_tile[tile].masks;
    uint32_t maskH = mRdp->texture_tile[tile].maskt;
    if (maskW != 0 && (1u << maskW) >= tile_w && (1u << maskW) < width) {
        width = 1u << maskW;
    }
    if (maskH != 0 && (1u << maskH) >= tile_h && (1u << maskH) < height) {
        height = 1u << maskH;
    }
    if ((pyramidLike || clampS) && tile_w > 0 && tile_w < width) {
        width = tile_w;
    }
    if ((pyramidLike || clampT) && tile_h > 0 && tile_h < height) {
        height = tile_h;
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::ImportTextureImg(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureImg: null texture address for tile {}", tile);
        return;
    }

    uint16_t width = metadata->width;
    uint16_t height = metadata->height;
    mRapi->UploadTexture(addr, width, height);
}

void Interpreter::ImportTextureRaw(int tile, bool importReplacement) {
    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* addr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr;

    if (addr == nullptr) {
        SPDLOG_ERROR("ImportTextureRaw: null texture address for tile {}", tile);
        return;
    }

    uint16_t width = metadata->width;
    uint16_t height = metadata->height;
    Fast::TextureType type = metadata->type;
    std::shared_ptr<Fast::Texture> resource = metadata->resource;

    // if texture type is CI4 or CI8 we need to apply tlut to it
    switch (type) {
        case Fast::TextureType::Palette4bpp:
            ImportTextureCi4(tile, importReplacement);
            return;
        case Fast::TextureType::Palette8bpp:
            ImportTextureCi8(tile, importReplacement);
            return;
        default:
            break;
    }

    uint32_t numLoadedBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
    uint32_t numOriginallyLoadedBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].orig_size_bytes;

    uint32_t resultOrigLineSize = mRdp->texture_tile[tile].line_size_bytes;
    switch (mRdp->texture_tile[tile].siz) {
        case G_IM_SIZ_32b:
            resultOrigLineSize *= 2;
            break;
    }
    uint32_t resultOrigHeight = numOriginallyLoadedBytes / resultOrigLineSize;
    uint32_t resultNewLineSize = resultOrigLineSize * metadata->h_byte_scale;
    uint32_t resultNewHeight = resultOrigHeight * metadata->v_pixel_scale;

    if (resultNewLineSize == 4 * width && resultNewHeight == height) {
        // Can use the texture directly since it has the correct dimensions
        mRapi->UploadTexture(addr, width, height);
        return;
    }

    uint32_t fullImageLineSizeBytes =
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
    uint32_t line_size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;

    // Get the resource's true image size
    uint32_t resourceImageSizeBytes = resource->ImageDataSize;
    uint32_t safeFullImageLineSizeBytes = fullImageLineSizeBytes;
    uint32_t safeLineSizeBytes = line_size_bytes;
    uint32_t safeLoadedBytes = numLoadedBytes;

    // Sometimes the texture load commands will specify a size larger than the authentic texture
    // Normally the OOB info is read as garbage, but will cause a crash on some platforms
    // Restrict the bytes to a safe amount
    if (numLoadedBytes > resourceImageSizeBytes) {
        safeLoadedBytes = resourceImageSizeBytes;
        safeLineSizeBytes = resourceImageSizeBytes;
        safeFullImageLineSizeBytes = resourceImageSizeBytes;
    }

    // Safely only copy the amount of bytes the resource can allow
    for (uint32_t i = 0, j = 0; i < safeLoadedBytes; i += safeLineSizeBytes, j += safeFullImageLineSizeBytes) {
        memcpy(mTexUploadBuffer + i, addr + j, safeLineSizeBytes);
    }

    // Set the remaining bytes to load as 0
    if (numLoadedBytes > resourceImageSizeBytes) {
        memset(mTexUploadBuffer + resourceImageSizeBytes, 0, numLoadedBytes - resourceImageSizeBytes);
    }

    // Describe the buffer by what was actually packed (the loaded HD stride)
    uint32_t uploadWidth = safeLineSizeBytes / 4;
    uint32_t uploadHeight = safeLineSizeBytes > 0 ? safeLoadedBytes / safeLineSizeBytes : 0;
    const bool singleLineLoad = uploadHeight <= 1 && resultNewLineSize != 0 && resultNewLineSize < safeLineSizeBytes;
    if (uploadWidth > (uint32_t)mRapi->GetMaxTextureSize() || singleLineLoad) {
        if (safeLoadedBytes == (uint64_t)width * height * 4) {
            // buffer holds the full image, use its real dimensions
            uploadWidth = width;
            uploadHeight = height;
        } else {
            // partial load, fall back to the tile-derived dimensions
            uploadWidth = resultNewLineSize / 4;
            uploadHeight = resultNewHeight;
        }
    }
    mRapi->UploadTexture(mTexUploadBuffer, uploadWidth, uploadHeight);
}

void Interpreter::ImportTexture(int i, int tile, bool importReplacement) {
    uint8_t fmt = mRdp->texture_tile[tile].fmt;
    uint8_t siz = mRdp->texture_tile[tile].siz;
    uint32_t texFlags = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].tex_flags;
    uint32_t tmemIdex = mRdp->texture_tile[tile].tmem_index;
    uint8_t paletteIndex = mRdp->texture_tile[tile].palette;
    uint32_t origSizeBytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].orig_size_bytes;

    const RawTexMetadata* metadata = &mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
    const uint8_t* origAddr =
        importReplacement && (metadata->resource != nullptr)
            ? mMaskedTextures.find(GetBaseTexturePath(metadata->resource->GetInitData()->Path))->second.replacementData
            : mRdp->loaded_texture[tmemIdex].addr;

    // Check if this texture address is a registered GPU framebuffer mirror.
    // If so, bind the GPU FB directly — full resolution, no CPU readback needed.
    if (origAddr != nullptr && !importReplacement) {
        auto fbIt = mFbTextures.find((uintptr_t)origAddr);
        if (fbIt != mFbTextures.end()) {
            Flush();
            mRapi->SelectTextureFb(fbIt->second);
            mRdp->textures_changed[i] = false;
            return;
        }
    }

    if (origAddr == nullptr) {
        // Try the other TMEM slot -- some multi-tile setups only load one slot
        // and expect both tiles to reference it.
        uint32_t otherTmem = tmemIdex ^ 1;
        origAddr = mRdp->loaded_texture[otherTmem].addr;
        if (origAddr == nullptr) {
            SPDLOG_WARN("ImportTexture: null texture address for tile {} (both TMEM slots empty)", tile);
            return;
        }
        SPDLOG_WARN("ImportTexture: tile {} TMEM slot {} empty, falling back to slot {}", tile, tmemIdex, otherTmem);
        tmemIdex = otherTmem;
        origSizeBytes = mRdp->loaded_texture[otherTmem].orig_size_bytes;
        texFlags = mRdp->loaded_texture[otherTmem].tex_flags;
    }

    // Use palette_dram_addr (the original DRAM source) instead of palettes[]
    // (which always points to the staging buffer) so the same texture drawn
    // with different palettes gets distinct cache entries.
    TextureCacheKey key;
    if (fmt == G_IM_FMT_CI) {
        if (siz == G_IM_SIZ_4b) {
            uint8_t palSlot = paletteIndex / 8;
            key = { origAddr,
                    { palSlot == 0 ? mRdp->palette_dram_addr[0] : nullptr,
                      palSlot == 1 ? mRdp->palette_dram_addr[1] : nullptr },
                    fmt,
                    siz,
                    paletteIndex,
                    origSizeBytes };
        } else {
            // CI8 uses both palette halves
            key = { origAddr,     { mRdp->palette_dram_addr[0], mRdp->palette_dram_addr[1] }, fmt, siz, paletteIndex,
                    origSizeBytes };
        }
    } else {
        key = { origAddr, {}, fmt, siz, paletteIndex, origSizeBytes };
    }

    if (TextureCacheLookup(i, key)) {
        return;
    }
    const FirstTimeWorkTimer timer(gFirstTimeWorks.textures);

    // Guard against zero-sized textures that would cause divide-by-zero
    // or GPU API errors in UploadTexture.
    if (mRdp->texture_tile[tile].line_size_bytes == 0 || mRdp->loaded_texture[tmemIdex].size_bytes == 0 ||
        origAddr == nullptr) {
        return;
    }

    if ((texFlags & TEX_FLAG_LOAD_AS_IMG) != 0) {
        ImportTextureImg(tile, importReplacement);
        return;
    }

    // if load as raw is set then we load_raw();
    if ((texFlags & TEX_FLAG_LOAD_AS_RAW) != 0) {
        ImportTextureRaw(tile, importReplacement);
        return;
    }

    switch (fmt) {
        case G_IM_FMT_RGBA:
            if (siz == G_IM_SIZ_16b) {
                ImportTextureRgba16(tile, importReplacement);
            } else if (siz == G_IM_SIZ_32b) {
                ImportTextureRgba32(tile, importReplacement);
            } else {
                SPDLOG_ERROR("RGBA Texture that isn't 16 or 32 bit. Size = {}", siz);
                // OTRTODO: Sometimes, seemingly randomly, we end up here. Could be a bad dlist, could be
                // something F3D does not have supported. Further investigation is needed.
            }
            break;
        case G_IM_FMT_IA:
            if (siz == G_IM_SIZ_4b) {
                ImportTextureIA4(tile, importReplacement);
            } else if (siz == G_IM_SIZ_8b) {
                ImportTextureIA8(tile, importReplacement);
            } else if (siz == G_IM_SIZ_16b) {
                ImportTextureIA16(tile, importReplacement);
            } else {
                SPDLOG_ERROR("IA Texture that isn't 4, 8, or 16 bit. Size = {}", siz);
                ;
            }
            break;
        case G_IM_FMT_CI:
            if (siz == G_IM_SIZ_4b) {
                ImportTextureCi4(tile, importReplacement);
            } else if (siz == G_IM_SIZ_8b) {
                ImportTextureCi8(tile, importReplacement);
            } else if (siz == G_IM_SIZ_16b) {
                // CI+16b is hardware-invalid on N64. The tile's fmt is likely
                // stale from a prior draw. Decode as RGBA16 instead.
                ImportTextureRgba16(tile, importReplacement);
            } else if (siz == G_IM_SIZ_32b) {
                ImportTextureRgba32(tile, importReplacement);
            } else {
                SPDLOG_ERROR("CI Texture with unexpected size = {}", siz);
            }
            break;
        case G_IM_FMT_I:
            if (siz == G_IM_SIZ_4b) {
                ImportTextureI4(tile, importReplacement);
            } else if (siz == G_IM_SIZ_8b) {
                ImportTextureI8(tile, importReplacement);
            } else {
                SPDLOG_ERROR("I Texture that isn't 4 or 8 bit. Size = {}", siz);
            }
            break;
        case G_IM_FMT_YUV:
            SPDLOG_ERROR("YUV Textures not supported");
            break;
        default:
            SPDLOG_ERROR("Invalid texture format. Fmt = {}", fmt);
            break;
    }
}

void Interpreter::ImportTextureMask(int i, int tile) {
    uint32_t tmemIndex = mRdp->texture_tile[tile].tmem_index;
    RawTexMetadata metadata = mRdp->loaded_texture[tmemIndex].raw_tex_metadata;

    if (metadata.resource == nullptr) {
        return;
    }

    auto maskIter = mMaskedTextures.find(GetBaseTexturePath(metadata.resource->GetInitData()->Path));
    if (maskIter == mMaskedTextures.end()) {
        return;
    }

    const uint8_t* orig_addr = maskIter->second.mask;

    if (orig_addr == nullptr) {
        return;
    }

    TextureCacheKey key = { orig_addr, {}, 0, 0, 0, 0 };

    if (TextureCacheLookup(i, key)) {
        return;
    }

    uint32_t width = mRdp->texture_tile[tile].line_size_bytes;
    uint32_t height = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].orig_size_bytes /
                      mRdp->texture_tile[tile].line_size_bytes;
    switch (mRdp->texture_tile[tile].siz) {
        case G_IM_SIZ_4b:
            width *= 2;
            break;
        case G_IM_SIZ_8b:
        default:
            break;
        case G_IM_SIZ_16b:
            width /= 2;
            break;
        case G_IM_SIZ_32b:
            width /= 4;
            break;
    }

    for (uint32_t texIndex = 0; texIndex < width * height; texIndex++) {
        uint8_t masked = orig_addr[texIndex];
        if (masked) {
            mTexUploadBuffer[4 * texIndex + 0] = 0;
            mTexUploadBuffer[4 * texIndex + 1] = 0;
            mTexUploadBuffer[4 * texIndex + 2] = 0;
            mTexUploadBuffer[4 * texIndex + 3] = 0xFF;
        } else {
            mTexUploadBuffer[4 * texIndex + 0] = 0;
            mTexUploadBuffer[4 * texIndex + 1] = 0;
            mTexUploadBuffer[4 * texIndex + 2] = 0;
            mTexUploadBuffer[4 * texIndex + 3] = 0;
        }
    }

    mRapi->UploadTexture(mTexUploadBuffer, width, height);
}

void Interpreter::NormalizeVector(float v[3]) {
    float s = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    v[0] /= s;
    v[1] /= s;
    v[2] /= s;
}

void Interpreter::TransposedMatrixMul(float res[3], const float a[3], const float b[4][4]) {
    res[0] = a[0] * b[0][0] + a[1] * b[0][1] + a[2] * b[0][2];
    res[1] = a[0] * b[1][0] + a[1] * b[1][1] + a[2] * b[1][2];
    res[2] = a[0] * b[2][0] + a[1] * b[2][1] + a[2] * b[2][2];
}

void Interpreter::MatrixMul(float res[4][4], const float a[4][4], const float b[4][4]) {
    float tmp[4][4];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            tmp[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
        }
    }
    memcpy(res, tmp, sizeof(tmp));
}

void Interpreter::CalculateNormalDir(const F3DLight_t* light, float coeffs[3]) {
    float light_dir[3] = { light->dir[0] / 127.0f, light->dir[1] / 127.0f, light->dir[2] / 127.0f };

    Interpreter::TransposedMatrixMul(coeffs, light_dir,
                                     mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1]);
    Interpreter::NormalizeVector(coeffs);
}

void Interpreter::GfxSpMatrix(uint8_t parameters, const int32_t* addr) {
    float matrix[4][4];

    if (auto it = mCurMtxReplacements->find((Mtx*)addr); it != mCurMtxReplacements->end()) {
#if defined(GBI_FLOATS) || defined(GBI_FLOAT_MTX)
        // Float matrices: no fixed-point quantisation (the int cast below overflows past +/-32767).
        memcpy(matrix, it->second.mf, sizeof(matrix));
#else
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                float v = it->second.mf[i][j];
                int as_int = (int)(v * 65536.0f);
                matrix[i][j] = as_int * (1.0f / 65536.0f);
            }
        }
#endif
    } else {
#if defined(GBI_FLOATS) || defined(GBI_FLOAT_MTX)
        // For a modified GBI where fixed point values are replaced with floats
        memcpy(matrix, addr, sizeof(matrix));
#else
        // Original GBI where fixed point matrices are used
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j += 2) {
                int32_t int_part = addr[i * 2 + j / 2];
                uint32_t frac_part = addr[8 + i * 2 + j / 2];
                matrix[i][j] = (int32_t)((int_part & 0xffff0000) | (frac_part >> 16)) / 65536.0f;
                matrix[i][j + 1] = (int32_t)((int_part << 16) | (frac_part & 0xffff)) / 65536.0f;
            }
        }
#endif
    }

    const int8_t mtx_projection = get_attr(MTX_PROJECTION);
    const int8_t mtx_load = get_attr(MTX_LOAD);
    const int8_t mtx_push = get_attr(MTX_PUSH);

    if (parameters & mtx_projection) {
        if (parameters & mtx_load) {
            memcpy(mRsp->P_matrix, matrix, sizeof(matrix));
        } else {
            MatrixMul(mRsp->P_matrix, matrix, mRsp->P_matrix);
        }
    } else { // G_MTX_MODELVIEW
        if ((parameters & mtx_push) && mRsp->modelview_matrix_stack_size < 11) {
            ++mRsp->modelview_matrix_stack_size;
            memcpy(mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1],
                   mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 2], sizeof(matrix));
        }
        if (parameters & mtx_load) {
            if (mRsp->modelview_matrix_stack_size == 0)
                ++mRsp->modelview_matrix_stack_size;
            memcpy(mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1], matrix, sizeof(matrix));
        } else {
            MatrixMul(mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1], matrix,
                      mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1]);
        }
        mRsp->lights_changed = 1;
    }
    MatrixMul(mRsp->MP_matrix, mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1], mRsp->P_matrix);
}

void Interpreter::GfxSpPopMatrix(uint32_t count) {
    while (count--) {
        if (mRsp->modelview_matrix_stack_size > 0) {
            --mRsp->modelview_matrix_stack_size;
            if (mRsp->modelview_matrix_stack_size > 0) {
                MatrixMul(mRsp->MP_matrix, mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1],
                          mRsp->P_matrix);
            }
        }
    }
    mRsp->lights_changed = true;
}

float Interpreter::AdjXForAspectRatio(float x) const {
    // Skip widescreen adjustment for fixed-size off-screen FBs (HUD elements,
    // small capture buffers), or those which specify a fixed aspect ratio.
    if (mFbActive && mActiveFrameBuffer != mFrameBuffers.end() &&
        (!mActiveFrameBuffer->second.resize || mActiveFrameBuffer->second.forceFixedAspect)) {
        return x;
    } else {
        return x * (4.0f / 3.0f) / ((float)mCurDimensions.width / (float)mCurDimensions.height);
    }
}

// Scale the width and height value based on the ratio of the viewport to the native size
void Interpreter::AdjustWidthHeightForScale(uint32_t& width, uint32_t& height, uint32_t nativeWidth,
                                            uint32_t nativeHeight) const {
    width = round(width * (mCurDimensions.width / (2.0f * (nativeWidth / 2))));
    height = round(height * (mCurDimensions.height / (2.0f * (nativeHeight / 2))));

    if (width == 0) {
        width = 1;
    }
    if (height == 0) {
        height = 1;
    }
}

static float Dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float sSunDirection[3]; // see gfx_set_sun_direction
static bool sKnowsSunDirection = false;

// The direction of a light, more exact than the game says it if it is the sun or the moon. Its length is 1 then.
static void GetLightDirection(const F3DLight_t& light, float direction[3]) {
    // 4 degrees: the game rounds, and while the Sun's Song plays the sun moves by 2 degrees between two of its ticks.
    constexpr float SAME = 0.9976f;
    for (int i = 0; i < 3; i++) {
        direction[i] = light.dir[i] / 127.0f;
    }
    const float along = Dot(direction, sSunDirection);
    if (sKnowsSunDirection && std::abs(along) > SAME * std::sqrt(Dot(direction, direction))) {
        for (int i = 0; i < 3; i++) {
            direction[i] = along < 0.0f ? -sSunDirection[i] : sSunDirection[i];
        }
    }
}

// Turns the lights into model space, if they or the matrix changed since the last time.
// Turns the directions of the lights into model space after the lights or the matrix have changed.
void Interpreter::UpdateLightCoeffs() {
    if (!mRsp->lights_changed) {
        return;
    }
    for (int i = 0; i < mRsp->current_num_lights - 1; i++) {
        float direction[3];
        GetLightDirection(mRsp->current_lights[i].l, direction);
        TransposedMatrixMul(mRsp->current_lights_coeffs[i], direction,
                            mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1]);
        NormalizeVector(mRsp->current_lights_coeffs[i]);
    }
    /*static const Light_t lookat_x = {{0, 0, 0}, 0, {0, 0, 0}, 0, {127, 0, 0}, 0};
    static const Light_t lookat_y = {{0, 0, 0}, 0, {0, 0, 0}, 0, {0, 127, 0}, 0};*/
    CalculateNormalDir(&mRsp->lookat[0], mRsp->current_lookat_coeffs[0]);
    CalculateNormalDir(&mRsp->lookat[1], mRsp->current_lookat_coeffs[1]);
    // Things have other lights than the room, so the sun or moon can have another number here.
    mCurrentShadowLight = -1;
    for (int i = 0; i < mRsp->current_num_lights - 1 && mSunShadows == SunShadows::On; i++) {
        const F3DLight& light = mRsp->current_lights[i];
        if (memcmp(light.l.dir, mShadowLightDir, sizeof(mShadowLightDir)) == 0 &&
            ((mRsp->geometry_mode & G_LIGHTING_POSITIONAL) == 0 || light.p.unk3 == 0)) {
            mCurrentShadowLight = i;
            break;
        }
    }
    mRsp->lights_changed = false;
}

// How much brighter dark colours of rooms without lighting get, 0 to 1. Rooms with lighting get it from their ambient
// light. What is painted black stays black: it hides the end of a passage.
static float sAmbientBoost = 0.0f;
// How bright the light painted on them is, as a power of two: 0 = as painted, -1 = half. The brightest spots, such as
// windows, stay as they are.
static float sSceneBrightness = 0.0f;

// For rooms the same as in the static vertex shaders. What an actor draws has no windows, so there bright colours
// follow the scene like all others: a shutter that is painted white must not shine in a dark room.
static void AdjustPaintedLight(RGBA& color, bool room) {
    const float painted = std::max({ color.r, color.g, color.b }) / 255.0f;
    const float t = std::min(painted / 0.04f, 1.0f);
    const float level = std::exp2(sSceneBrightness * (room ? 1.0f - painted * painted : 1.0f));
    const float largest = std::min(painted * level, 1.0f);
    for (uint8_t* c : { &color.r, &color.g, &color.b }) {
        const float value = std::min(*c / 255.0f * level, 1.0f);
        const float hue = 0.5f + 0.5f * value / std::max(largest, 0.001f);
        *c = (uint8_t)std::lround((value + sAmbientBoost * (1.0f - value) * hue * t * t * (3.0f - 2.0f * t)) * 255.0f);
    }
}

// Whether the colours of the next vertices are light painted on something solid that an actor draws, see
// painted_light.h.
static bool IsPaintedActor(uint32_t extra_geometry_mode, uint32_t geometry_mode, uint32_t other_mode_l) {
    const bool solid = (other_mode_l & Z_UPD) != 0 || (other_mode_l & ZMODE_DEC) == ZMODE_DEC;
    return (geometry_mode & G_LIGHTING) == 0 && ((extra_geometry_mode & G_EX_PAINTED_LIGHT_SEE_THROUGH) != 0 ||
                                                 ((extra_geometry_mode & G_EX_PAINTED_LIGHT) != 0 && solid));
}

// Lights_BindPoint in the game marks the lights with this. They come from torches, flames or Navi.
constexpr char POINT_LIGHT_MARK = 'P';

// Which sides of the picture it lies beyond, as bits. If that is the same side for all corners of a shape, the shape
// can't be seen.
static uint8_t ClipRejection(float x, float y, float z, float w) {
    // Not CLIP_NEAR (z < -w)
    return (x < -w ? 1 : 0) | (x > w ? 2 : 0) | (y < -w ? 4 : 0) | (y > w ? 8 : 0) | (z > w ? 32 : 0);
}

void Interpreter::GfxSpVertex(size_t n_vertices, size_t dest_index, const F3DVtx* vertices) {
    // Local copies: the compiler can't prove that writing a loaded vertex leaves the matrix alone.
    float mp[4][4];
    memcpy(mp, mRsp->MP_matrix, sizeof(mp));
    const bool keep_aspect = AdjXForAspectRatio(1.0f) == 1.0f;
    const float aspect_ratio = (float)mCurDimensions.width / (float)mCurDimensions.height;
    const uint32_t geometry_mode = mRsp->geometry_mode;
    const float fog_mul = mRsp->fog_mul, fog_offset = mRsp->fog_offset;
    const uint16_t scale_s = mRsp->texture_scaling_factor.s, scale_t = mRsp->texture_scaling_factor.t;
    // These slots are loaded now, so what a static run would have left in them doesn't matter any more.
    if (mSkippedVertices != 0 && n_vertices != 0) {
        mSkippedVertices &= ~(~0ull >> (MAX_VERTICES - std::min<size_t>(n_vertices, MAX_VERTICES)) << dest_index);
    }
    // Menus have a camera of their own.
    const bool painted = IsPaintedActor(mRsp->extra_geometry_mode, geometry_mode, mRdp->other_mode_l);
    const bool in_scene = (mSunShadows == SunShadows::On || mPointLights == PointLights::On) &&
                          ((geometry_mode & G_LIGHTING) != 0 || painted) &&
                          memcmp(mRsp->P_matrix, mShadowViewProjection, sizeof(mShadowViewProjection)) == 0;
    const bool in_sun = in_scene && mSunShadows == SunShadows::On && !painted;
    const bool room_lights = in_scene && mPointLights == PointLights::On;
    const bool mirrored = IsMirrored();
    uint32_t lights = 0;
    float to_world[3][3]; // for normals, which all have about the same length
    if ((mRecordShadows || room_lights) && n_vertices != 0) {
        const float(*mtx)[4] = mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1];
        float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
        for (size_t i = 0; i < n_vertices; i++) {
            const auto& ob = vertices[i].v.ob;
            for (int j = 0; j < 3; j++) {
                const float at = ob[0] * mtx[0][j] + ob[1] * mtx[1][j] + ob[2] * mtx[2][j] + mtx[3][j];
                mRsp->loaded_vertices[dest_index + i].lit.world[j] = at;
                lo[j] = std::min(lo[j], at);
                hi[j] = std::max(hi[j], at);
            }
        }
        if (room_lights) {
            lights = PointLightsReaching(lo, hi, false);
            for (int j = 0; j < 3; j++) {
                const float scale = 127.0f * std::hypot(mtx[j][0], mtx[j][1], mtx[j][2]);
                for (int k = 0; k < 3; k++) {
                    to_world[j][k] = mtx[j][k] / std::max(scale, 0.000001f);
                }
            }
        }
    }
    for (size_t i = 0; i < n_vertices; i++, dest_index++) {
        mPackedVertices[dest_index].generation = 0; // a new vertex, so its packed form is out of date
        const F3DVtx_t* v = &vertices[i].v;
        const F3DVtx_tn* vn = &vertices[i].n;
        struct LoadedVertex* d = &mRsp->loaded_vertices[dest_index];

        if (v == nullptr) {
            return;
        }

        float x = v->ob[0] * mp[0][0] + v->ob[1] * mp[1][0] + v->ob[2] * mp[2][0] + mp[3][0];
        float y = v->ob[0] * mp[0][1] + v->ob[1] * mp[1][1] + v->ob[2] * mp[2][1] + mp[3][1];
        float z = v->ob[0] * mp[0][2] + v->ob[1] * mp[1][2] + v->ob[2] * mp[2][2] + mp[3][2];
        float w = v->ob[0] * mp[0][3] + v->ob[1] * mp[1][3] + v->ob[2] * mp[2][3] + mp[3][3];

        d->in_sun = in_sun;
        d->lights = lights;
        std::fill_n(d->lit.sun, 3, 0.0f);

        float world_pos[3] = { 0.0 };
        if (geometry_mode & G_LIGHTING_POSITIONAL) {
            float(*mtx)[4] = mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1];
            world_pos[0] = v->ob[0] * mtx[0][0] + v->ob[1] * mtx[1][0] + v->ob[2] * mtx[2][0] + mtx[3][0];
            world_pos[1] = v->ob[0] * mtx[0][1] + v->ob[1] * mtx[1][1] + v->ob[2] * mtx[2][1] + mtx[3][1];
            world_pos[2] = v->ob[0] * mtx[0][2] + v->ob[1] * mtx[1][2] + v->ob[2] * mtx[2][2] + mtx[3][2];
        }

        if (!keep_aspect) {
            x = x * (4.0f / 3.0f) / aspect_ratio;
        }

        short U = v->tc[0] * scale_s >> 16;
        short V = v->tc[1] * scale_t >> 16;

        if (geometry_mode & G_LIGHTING) {
            UpdateLightCoeffs();

            int r = mRsp->current_lights[mRsp->current_num_lights - 1].l.col[0];
            int g = mRsp->current_lights[mRsp->current_num_lights - 1].l.col[1];
            int b = mRsp->current_lights[mRsp->current_num_lights - 1].l.col[2];
            float sun = 0.0f;  // how much of the light with shadows it gets
            int lamps[3] = {}; // what the game's point lights add

            for (int i = 0; i < mRsp->current_num_lights - 1; i++) {
                float intensity = 0;
                if ((geometry_mode & G_LIGHTING_POSITIONAL) && (mRsp->current_lights[i].p.unk3 != 0)) {
                    // Calculate distance from the light to the vertex
                    float dist_vec[3] = { mRsp->current_lights[i].p.pos[0] - world_pos[0],
                                          mRsp->current_lights[i].p.pos[1] - world_pos[1],
                                          mRsp->current_lights[i].p.pos[2] - world_pos[2] };
                    float dist_sq =
                        dist_vec[0] * dist_vec[0] + dist_vec[1] * dist_vec[1] +
                        dist_vec[2] * dist_vec[2] * 2; // The *2 comes from GLideN64, unsure of why it does it
                    float dist = sqrt(dist_sq);

                    // Transform distance vector (which acts as a direction light vector) into model's space
                    float light_model[3];
                    TransposedMatrixMul(light_model, dist_vec,
                                        mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1]);

                    // Calculate intensity for each axis using standard formula for intensity
                    float light_intensity[3];
                    for (int light_i = 0; light_i < 3; light_i++) {
                        light_intensity[light_i] = 4.0f * light_model[light_i] / dist_sq;
                        light_intensity[light_i] = std::clamp(light_intensity[light_i], -1.0f, 1.0f);
                    }

                    // Adjust intensity based on surface normal and sum up total
                    float total_intensity =
                        light_intensity[0] * vn->n[0] + light_intensity[1] * vn->n[1] + light_intensity[2] * vn->n[2];
                    total_intensity = std::clamp(total_intensity, -1.0f, 1.0f);

                    // Attenuate intensity based on attenuation values.
                    // Example formula found at https://ogldev.org/www/tutorial20/tutorial20.html
                    // Specific coefficients for MM's microcode sourced from GLideN64
                    // https://github.com/gonetz/GLideN64/blob/3b43a13a80dfc2eb6357673440b335e54eaa3896/src/gSP.cpp#L636
                    float distf = floorf(dist);
                    float attenuation = (distf * mRsp->current_lights[i].p.unk7 * 2.0f +
                                         distf * distf * mRsp->current_lights[i].p.unkE / 8.0f) /
                                            (float)0xFFFF +
                                        1.0f;
                    intensity = total_intensity / attenuation;
                } else {
                    intensity += vn->n[0] * mRsp->current_lights_coeffs[i][0];
                    intensity += vn->n[1] * mRsp->current_lights_coeffs[i][1];
                    intensity += vn->n[2] * mRsp->current_lights_coeffs[i][2];
                    intensity /= 127.0f;
                }
                if (intensity > 0.0f) {
                    if (room_lights && mRsp->current_lights[i].l.pad3 == POINT_LIGHT_MARK) {
                        for (int j = 0; j < 3; j++) {
                            lamps[j] += intensity * mRsp->current_lights[i].l.col[j];
                        }
                        continue;
                    }
                    sun = i == mCurrentShadowLight ? intensity : sun;
                    r += intensity * mRsp->current_lights[i].l.col[0];
                    g += intensity * mRsp->current_lights[i].l.col[1];
                    b += intensity * mRsp->current_lights[i].l.col[2];
                }
            }

            d->color.r = r > 255 ? 255 : r;
            d->color.g = g > 255 ? 255 : g;
            d->color.b = b > 255 ? 255 : b;
            if (in_sun) {
                const int color[3] = { r, g, b };
                for (int j = 0; j < 3; j++) {
                    const float lost = sun * mRsp->current_lights[std::max(mCurrentShadowLight, 0)].l.col[j];
                    d->lit.sun[j] = (std::min(color[j], 255) - std::clamp(color[j] - lost, 0.0f, 255.0f)) / 255.0f *
                                    mShadowStrength;
                }
            }

            if (room_lights) {
                uint8_t* color[3] = { &d->color.r, &d->color.g, &d->color.b };
                for (int j = 0; j < 3; j++) {
                    d->lit.shade[j] = *color[j] / 255.0f;
                    // Until the shader for the lights of the room is ready, it shows the colour with the game's lights.
                    *color[j] = lights != 0 ? std::min(*color[j] + lamps[j], 255) : *color[j];
                    d->lit.lamps[j] = *color[j] / 255.0f - d->lit.shade[j];
                    d->lit.facing[j] =
                        vn->n[0] * to_world[0][j] + vn->n[1] * to_world[1][j] + vn->n[2] * to_world[2][j];
                }
            }

            if (geometry_mode & G_TEXTURE_GEN) {
                float dotx = 0, doty = 0;
                dotx += vn->n[0] * mRsp->current_lookat_coeffs[0][0];
                dotx += vn->n[1] * mRsp->current_lookat_coeffs[0][1];
                dotx += vn->n[2] * mRsp->current_lookat_coeffs[0][2];
                doty += vn->n[0] * mRsp->current_lookat_coeffs[1][0];
                doty += vn->n[1] * mRsp->current_lookat_coeffs[1][1];
                doty += vn->n[2] * mRsp->current_lookat_coeffs[1][2];

                dotx /= 127.0f;
                doty /= 127.0f;

                dotx = Ship::Math::clamp(dotx, -1.0f, 1.0f);
                doty = Ship::Math::clamp(doty, -1.0f, 1.0f);

                if (geometry_mode & G_TEXTURE_GEN_LINEAR) {
                    // Not sure exactly what formula we should use to get accurate values
                    /*dotx = (2.906921f * dotx * dotx + 1.36114f) * dotx;
                    doty = (2.906921f * doty * doty + 1.36114f) * doty;
                    dotx = (dotx + 1.0f) / 4.0f;
                    doty = (doty + 1.0f) / 4.0f;*/
                    dotx = acosf(-dotx) /* M_PI */ * 0.159155f;
                    doty = acosf(-doty) /* M_PI */ * 0.159155f;
                } else {
                    dotx = (dotx + 1.0f) / 4.0f;
                    doty = (doty + 1.0f) / 4.0f;
                }

                U = (int32_t)(dotx * mRsp->texture_scaling_factor.s);
                V = (int32_t)(doty * mRsp->texture_scaling_factor.t);
            }
        } else {
            d->color.r = v->cn[0];
            d->color.g = v->cn[1];
            d->color.b = v->cn[2];
            const bool room = (mRsp->extra_geometry_mode & G_EX_STATIC_GEOMETRY) != 0;
            if ((sAmbientBoost > 0.0f || sSceneBrightness != 0.0f) && (room || painted)) {
                AdjustPaintedLight(d->color, room);
            }
        }

        if (mPointLights == PointLights::On && (!room_lights || painted)) {
            // It has no normal, or no lights reach it and it shares a triangle with others that they do reach.
            const uint8_t color[3] = { d->color.r, d->color.g, d->color.b };
            for (int j = 0; j < 3; j++) {
                d->lit.shade[j] = color[j] / 255.0f;
                d->lit.lamps[j] = d->lit.facing[j] = 0.0f;
            }
        }

        d->u = U;
        d->v = V;

        d->clip_rej = ClipRejection(x, y, z, w);
        d->mirrored = mirrored;
        if (mirrored) {
            const float* h = mMirror.height;
            const float* up = mMirror.up;
            const float height = x * h[0] + y * h[1] + z * h[2] + w * h[3], down = 2.0f * height;
            d->mirror[0] = x - down * up[0];
            d->mirror[1] = y - down * up[1];
            d->mirror[2] = w - down * up[3];
            d->mirror_rej = ClipRejection(d->mirror[0], d->mirror[1], z - down * up[2], d->mirror[2]) |
                            (height < mMirror.lowest - mMirror.lowestAway * w ? 64 : 0); // below the floor
        }

        d->x = x;
        d->y = y;
        d->z = z;
        d->w = w;

        if (geometry_mode & G_FOG) {
            if (fabsf(w) < 0.001f) {
                // To avoid division by zero
                w = 0.001f;
            }

            float winv = 1.0f / w;
            if (winv < 0.0f) {
                winv = std::numeric_limits<int16_t>::max();
            }

            float fog_z = z * winv * fog_mul + fog_offset;
            fog_z = std::clamp(fog_z, 0.0f, 255.0f);
            d->color.a = fog_z; // Use alpha variable to store fog factor
        } else {
            d->color.a = v->cn[3];
        }
    }
}

void Interpreter::GfxSpModifyVertex(uint16_t vtx_idx, uint8_t where, uint32_t val) {
    SUPPORT_CHECK(where == G_MWO_POINT_ST);
    LoadSkippedVertices(1ull << vtx_idx);

    int16_t s = (int16_t)(val >> 16);
    int16_t t = (int16_t)val;

    LoadedVertex* v = &mRsp->loaded_vertices[vtx_idx];
    v->u = s;
    v->v = t;
    mPackedVertices[vtx_idx].generation = 0;
}

// Colour times alpha on top of what is in the picture, for fire and other light, in the first or the second cycle. The
// render mode for it is in docs/SCENE_EFFECTS.md, "Light that is added".
static bool AddsToPicture(uint32_t mode) {
    constexpr uint32_t mask = GBL_c2(3, 3, 3, 3);
    constexpr uint32_t adds = GBL_c2(G_BL_CLR_IN, G_BL_A_IN, G_BL_CLR_MEM, G_BL_1);
    return (mode & mask) == adds || (mode & (mask << 2)) == adds << 2;
}

// In the first or the second cycle
static bool BlendsIntoPicture(uint32_t mode) {
    return ((mode & (3 << 20)) == (G_BL_CLR_MEM << 20) && (mode & (3 << 16)) == (G_BL_1MA << 16)) ||
           ((mode & (3 << 22)) == (G_BL_CLR_MEM << 22) && (mode & (3 << 18)) == (G_BL_1MA << 18)) ||
           AddsToPicture(mode);
}

void Interpreter::ApplyViewportAndScissor() {
    if (!mRdp->viewport_or_scissor_changed) {
        return;
    }
    if (memcmp(&mRdp->viewport, &mRenderingState.viewport, sizeof(mRdp->viewport)) != 0) {
        Flush();
        mRapi->SetViewport(mRdp->viewport.x, mRdp->viewport.y, mRdp->viewport.width, mRdp->viewport.height);
        mRenderingState.viewport = mRdp->viewport;
    }
    if (memcmp(&mRdp->scissor, &mRenderingState.scissor, sizeof(mRdp->scissor)) != 0) {
        Flush();
        mRapi->SetScissor(mRdp->scissor.x, mRdp->scissor.y, mRdp->scissor.width, mRdp->scissor.height);
        mRenderingState.scissor = mRdp->scissor;
    }
    mRdp->viewport_or_scissor_changed = false;
}

// Works out everything a triangle needs from the RDP and RSP state, and passes changes on to the backend: depth, decal
// mode, viewport, scissor, textures, samplers, shader and blending. This used to be the first part of GfxSpTri1 and ran
// for every triangle. Now it runs once after the state may have changed (see gfx_step).
void Interpreter::PrepareTriState(bool is_rect) {
    TriState& ts = mTriState;
    // depth_test is set when the fragment has a depth value to compare (either from vertex Z via
    // RSP G_ZBUFFER, or from the prim-depth register via G_ZS_PRIM) and Z_CMP is requested.
    bool zbuffer_enabled = (mRsp->geometry_mode & G_ZBUFFER) == G_ZBUFFER;
    bool prim_depth_enabled = (mRdp->other_mode_l & G_ZS_PRIM) != 0;
    bool depth_test = (zbuffer_enabled || prim_depth_enabled) && (mRdp->other_mode_l & Z_CMP) == Z_CMP;
    bool depth_mask = (mRdp->other_mode_l & Z_UPD) == Z_UPD;
    uint8_t depth_test_and_mask = (depth_test ? 1 : 0) | (depth_mask ? 2 : 0);
    if (depth_test_and_mask != mRenderingState.depth_test_and_mask) {
        Flush();
        mRapi->SetDepthTestAndMask(depth_test, depth_mask);
        mRenderingState.depth_test_and_mask = depth_test_and_mask;
    }

    bool zmode_decal = (mRdp->other_mode_l & ZMODE_DEC) == ZMODE_DEC;
    if (zmode_decal != mRenderingState.decal_mode) {
        Flush();
        mRapi->SetZmodeDecal(zmode_decal);
        mRenderingState.decal_mode = zmode_decal;
    }

    ApplyViewportAndScissor();

    uint64_t cc_id = mRdp->combine_mode;
    uint64_t cc_options = 0;
    bool use_alpha = BlendsIntoPicture(mRdp->other_mode_l);
    uint8_t blend_src = mRdp->other_mode_l >> 30;
    bool use_blend_color = blend_src == G_BL_CLR_BL;
    bool use_fog = blend_src == G_BL_CLR_FOG || use_blend_color;
    bool texture_edge = (mRdp->other_mode_l & CVG_X_ALPHA) == CVG_X_ALPHA;
    bool use_noise = (mRdp->other_mode_l & (3U << G_MDSFT_ALPHACOMPARE)) == G_AC_DITHER;
    bool use_2cyc = (mRdp->other_mode_h & (3U << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    bool alpha_threshold = (mRdp->other_mode_l & (3U << G_MDSFT_ALPHACOMPARE)) == G_AC_THRESHOLD;
    bool invisible =
        (mRdp->other_mode_l & (3 << 24)) == (G_BL_0 << 24) && (mRdp->other_mode_l & (3 << 20)) == (G_BL_CLR_MEM << 20);
    bool use_grayscale = mRdp->grayscale;
    bool use_prim_depth = (mRdp->other_mode_l & G_ZS_PRIM) != 0;

    if (texture_edge) {
        if (use_alpha) {
            alpha_threshold = true;
            texture_edge = false;
        }
        use_alpha = true;
    }

    if (use_alpha) {
        cc_options |= SHADER_OPT(ALPHA);
    }
    if (use_fog) {
        cc_options |= SHADER_OPT(FOG);
    }
    if (texture_edge) {
        cc_options |= SHADER_OPT(TEXTURE_EDGE);
    }
    if (use_noise) {
        cc_options |= SHADER_OPT(NOISE);
    }
    if (use_2cyc) {
        cc_options |= SHADER_OPT(_2CYC);
    }
    if (alpha_threshold) {
        cc_options |= SHADER_OPT(ALPHA_THRESHOLD);
    }
    if (invisible) {
        cc_options |= SHADER_OPT(INVISIBLE);
    }
    if (use_grayscale) {
        cc_options |= SHADER_OPT(GRAYSCALE);
    }
    if (use_prim_depth) {
        cc_options |= SHADER_OPT(PRIM_DEPTH);
    }

    if (!mShaderStack.empty()) {
        cc_options |= (mShaderStack.top() << SHADER_ID_SHIFT);
    } else {
        cc_options |= -1 << SHADER_ID_SHIFT;
    }

    if (mRdp->loaded_texture[0].masked) {
        cc_options |= SHADER_OPT(TEXEL0_MASK);
    }
    if (mRdp->loaded_texture[1].masked) {
        cc_options |= SHADER_OPT(TEXEL1_MASK);
    }
    if (mRdp->loaded_texture[0].blended) {
        cc_options |= SHADER_OPT(TEXEL0_BLEND);
    }
    if (mRdp->loaded_texture[1].blended) {
        cc_options |= SHADER_OPT(TEXEL1_BLEND);
    }

    ColorCombinerKey key;
    key.combine_mode = mRdp->combine_mode;
    key.options = cc_options;

    ColorCombiner* comb = LookupOrCreateColorCombiner(key);
    ts.comb = comb;

    uint32_t tm = 0;
    auto& tex_width = ts.tex_width;
    auto& tex_height = ts.tex_height;
    auto& tex_width2 = ts.tex_width2;
    auto& tex_height2 = ts.tex_height2;
    auto& effective_tile = ts.effective_tile;

    for (int i = 0; i < 2; i++) {
        uint32_t tile = mRdp->first_tile_index + i;

        // No LOD support: force both slots to the base mip level.
        if (i == 1 && mRdp->first_tile_index >= 2) {
            tile = mRdp->first_tile_index;
        }
        effective_tile[i] = tile;

        if (comb->usedTextures[i]) {
            if (mRdp->textures_changed[i]) {
                Flush();
                ImportTexture(i, tile, false);
                if (mRdp->loaded_texture[i].masked) {
                    ImportTextureMask(SHADER_FIRST_MASK_TEXTURE + i, tile);
                }
                if (mRdp->loaded_texture[i].blended) {
                    ImportTexture(SHADER_FIRST_REPLACEMENT_TEXTURE + i, tile, true);
                }
                mRdp->textures_changed[i] = false;
            }

            uint8_t cms = mRdp->texture_tile[tile].cms;
            uint8_t cmt = mRdp->texture_tile[tile].cmt;

            uint32_t loaded_line_size = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes;
            uint32_t loaded_size = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes;
            uint32_t loaded_full_line =
                mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes;
            uint32_t tex_size_bytes;
            uint32_t line_size;
            if ((loaded_line_size != loaded_size || loaded_full_line != loaded_size) && loaded_line_size > 0) {
                line_size = loaded_line_size;
                tex_size_bytes = loaded_size;
            } else {
                line_size = mRdp->texture_tile[tile].line_size_bytes;
                tex_size_bytes = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].orig_size_bytes;
                // RGBA32: texture_tile stores TMEM-interleaved stride (half of actual DRAM stride).
                if (mRdp->texture_tile[tile].siz == G_IM_SIZ_32b) {
                    line_size *= 2;
                }
            }

            if (line_size == 0) {
                line_size = 1;
            }

            tex_height[i] = tex_size_bytes / line_size;
            switch (mRdp->texture_tile[tile].siz) {
                case G_IM_SIZ_4b:
                    line_size <<= 1;
                    break;
                case G_IM_SIZ_8b:
                    break;
                case G_IM_SIZ_16b:
                    line_size /= G_IM_SIZ_16b_LINE_BYTES;
                    break;
                case G_IM_SIZ_32b:
                    line_size /= 4; // RGBA32: 4 bytes per pixel (line_size is now actual DRAM stride)
                    break;
            }
            tex_width[i] = line_size;

            tex_width2[i] = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].uls, mRdp->texture_tile[tile].lrs);
            tex_height2[i] = GetTileSizeFromCoordinates(mRdp->texture_tile[tile].ult, mRdp->texture_tile[tile].lrt);

            // Same pyramid-like ratio gate as ImportTexture: only clamp when loaded pixels
            // are close to rendered pixels (mipmap), not when much bigger (window scroll).
            const RawTexMetadata& triMeta = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata;
            bool pyrLike = IsPyramidLike(tex_width[i], tex_height[i], tex_width2[i], tex_height2[i],
                                         triMeta.h_byte_scale, triMeta.v_pixel_scale);
            // Same wrap-period trim as the import paths. The >= tex_width2 guard skips a stale
            // mask left by an FB blit (the pause background), which would otherwise tile the FB.
            uint32_t maskW = mRdp->texture_tile[tile].masks;
            uint32_t maskH = mRdp->texture_tile[tile].maskt;
            if (maskW != 0 && (1u << maskW) >= tex_width2[i] && (1u << maskW) < tex_width[i]) {
                tex_width[i] = 1u << maskW;
            }
            if (maskH != 0 && (1u << maskH) >= tex_height2[i] && (1u << maskH) < tex_height[i]) {
                tex_height[i] = 1u << maskH;
            }
            if ((pyrLike || (cms & G_TX_CLAMP)) && tex_width2[i] > 0 && tex_width2[i] < tex_width[i]) {
                tex_width[i] = tex_width2[i];
            }
            if ((pyrLike || (cmt & G_TX_CLAMP)) && tex_height2[i] > 0 && tex_height2[i] < tex_height[i]) {
                tex_height[i] = tex_height2[i];
            }

            uint32_t tex_width1 = tex_width[i] << (cms & G_TX_MIRROR);
            uint32_t tex_height1 = tex_height[i] << (cmt & G_TX_MIRROR);

            if ((cms & G_TX_CLAMP) && ((cms & G_TX_MIRROR) || tex_width1 != tex_width2[i])) {
                tm |= 1 << 2 * i;
                cms &= ~G_TX_CLAMP;
            }
            if ((cmt & G_TX_CLAMP) && ((cmt & G_TX_MIRROR) || tex_height1 != tex_height2[i])) {
                tm |= 1 << 2 * i + 1;
                cmt &= ~G_TX_CLAMP;
            }

            if (mRenderingState.mTextures[i] == nullptr) {
                continue;
            }

            bool linear_filter = (mRdp->other_mode_h & (3U << G_MDSFT_TEXTFILT)) != G_TF_POINT;
            if (linear_filter != mRenderingState.mTextures[i]->second.linear_filter ||
                cms != mRenderingState.mTextures[i]->second.cms || cmt != mRenderingState.mTextures[i]->second.cmt) {
                Flush();

                // Set the same sampler params on the blended texture. Needed for opengl.
                if (mRdp->loaded_texture[i].blended) {
                    mRapi->SetSamplerParameters(SHADER_FIRST_REPLACEMENT_TEXTURE + i, linear_filter, cms, cmt);
                }

                mRapi->SetSamplerParameters(i, linear_filter, cms, cmt);
                mRenderingState.mTextures[i]->second.linear_filter = linear_filter;
                mRenderingState.mTextures[i]->second.cms = cms;
                mRenderingState.mTextures[i]->second.cmt = cmt;
            }
        }
    }

    struct ShaderProgram* prg = comb->prg[tm];
    if (prg == NULL) {
        comb->prg[tm] = prg =
            LookupOrCreateShaderProgram(comb->shader_id0, comb->shader_id1 | tm * SHADER_OPT(TEXEL0_CLAMP_S));
    }
    if (prg != mRenderingState.mShaderProgram) {
        Flush();
        mRapi->UnloadShader(mRenderingState.mShaderProgram);
        mRapi->LoadShader(prg);
        mRenderingState.mShaderProgram = prg;
    }
    if (use_alpha != mRenderingState.alpha_blend) {
        Flush();
        mRapi->SetUseAlpha(use_alpha);
        mRenderingState.alpha_blend = use_alpha;
    }
    const bool addsLight = AddsToPicture(mRdp->other_mode_l);
    if (addsLight != mRenderingState.adds_light) {
        Flush();
        mRapi->SetAddsLight(addsLight);
        mRenderingState.adds_light = addsLight;
    }
    mRapi->ShaderGetInfo(prg, &ts.numInputs, ts.usedTextures);
    ts.clip = mRapi->GetClipParameters();
    ts.tm = tm;
    ts.use_alpha = use_alpha;
    ts.use_fog = use_fog;
    ts.use_blend_color = use_blend_color;
    ts.use_grayscale = use_grayscale;
    ts.is_rect = is_rect;
    ts.per_triangle_input = false;
    ts.shade_inputs = 0;
    for (int j = 0; j < ts.numInputs; j++) {
        ts.shade_inputs |= comb->shader_input_mapping[0][j] == G_CCMUX_SHADE ? 1 << j : 0;
        for (int k = 0; k < 1 + (use_alpha ? 1 : 0); k++) {
            ts.per_triangle_input |=
                comb->shader_input_mapping[k][j] == G_CCMUX_LOD_FRACTION && (mRdp->other_mode_l & G_TL_LOD);
        }
    }
    ts.water = GetWaterKind();
    ts.waterTextures = FollowWaterTextures();
    ts.generation++;
    ts.valid = true;
}

// The colour behind a shader input. A colour that has to be put together goes in tmp.
const RGBA* Interpreter::SelectInputColor(uint8_t input, const RGBA& shade, float w, RGBA& tmp) const {
    switch (input) {
        // Note: CCMUX constants and ACMUX constants used here have same value, which is why this works
        // (except LOD fraction).
        case G_CCMUX_PRIMITIVE:
            return &mRdp->prim_color;
        case G_CCMUX_SHADE:
            return &shade;
        case G_CCMUX_ENVIRONMENT:
            return &mRdp->env_color;
        case G_CCMUX_PRIMITIVE_ALPHA: {
            tmp.r = tmp.g = tmp.b = mRdp->prim_color.a;
            return &tmp;
        }
        case G_CCMUX_ENV_ALPHA: {
            tmp.r = tmp.g = tmp.b = mRdp->env_color.a;
            return &tmp;
        }
        case G_CCMUX_PRIM_LOD_FRAC: {
            tmp.r = tmp.g = tmp.b = mRdp->prim_lod_fraction;
            return &tmp;
        }
        case G_CCMUX_LOD_FRACTION: {
            if (mRdp->other_mode_l & G_TL_LOD) {
                // "Hack" that works for Bowser - Peach painting
                float distance_frac = (w - 3000.0f) / 3000.0f;
                if (distance_frac < 0.0f) {
                    distance_frac = 0.0f;
                }
                if (distance_frac > 1.0f) {
                    distance_frac = 1.0f;
                }
                tmp.r = tmp.g = tmp.b = tmp.a = distance_frac * 255.0f;
            } else {
                tmp.r = tmp.g = tmp.b = tmp.a = 255.0f;
            }
            return &tmp;
        }
        case G_CCMUX_KEY_CENTER:
            return &mRdp->key_center;
        case G_CCMUX_KEY_SCALE:
            return &mRdp->key_scale;
        case G_CCMUX_CONVERT_K4: {
            tmp.r = tmp.g = tmp.b = mRdp->convert_k[4];
            return &tmp;
        }
        case G_CCMUX_CONVERT_K5: {
            tmp.r = tmp.g = tmp.b = mRdp->convert_k[5];
            return &tmp;
        }
        case G_ACMUX_PRIM_LOD_FRAC:
            tmp.a = mRdp->prim_lod_fraction;
            return &tmp;
        default:
            memset(&tmp, 0, sizeof(tmp));
            return &tmp;
    }
}

// Writes one vertex in the layout the current shader expects, and returns the number of floats. v1 is the first vertex
// of the triangle, which one of the shader inputs depends on (see per_triangle_input).
size_t Interpreter::PackVertex(const TriState& ts, const LoadedVertex* vtx, const LoadedVertex* v1, float* out) const {
    size_t len = 0;
    float z = vtx->z, w = vtx->w;
    if (ts.clip.z_is_from_0_to_1) {
        z = (z + w) / 2.0f;
    }

    out[len++] = vtx->x;
    out[len++] = ts.clip.invertY ? -vtx->y : vtx->y;
    out[len++] = z;
    out[len++] = w;

    for (int t = 0; t < 2; t++) {
        if (!ts.usedTextures[t]) {
            continue;
        }
        float u = vtx->u / 32.0f;
        float v = vtx->v / 32.0f;

        uint32_t uv_tile = ts.effective_tile[t];
        int shifts = mRdp->texture_tile[uv_tile].shifts;
        int shiftt = mRdp->texture_tile[uv_tile].shiftt;
        if (shifts != 0) {
            if (shifts <= 10) {
                u /= 1 << shifts;
            } else {
                u *= 1 << (16 - shifts);
            }
        }
        if (shiftt != 0) {
            if (shiftt <= 10) {
                v /= 1 << shiftt;
            } else {
                v *= 1 << (16 - shiftt);
            }
        }

        u -= mRdp->texture_tile[uv_tile].uls / 4.0f;
        v -= mRdp->texture_tile[uv_tile].ult / 4.0f;

        if ((mRdp->other_mode_h & (3U << G_MDSFT_TEXTFILT)) != G_TF_POINT) {
            // Linear filter adds 0.5f to the coordinates
            if (!ts.is_rect) {
                u += 0.5f;
                v += 0.5f;
            }
        }

        out[len++] = u / ts.tex_width[t];
        out[len++] = v / ts.tex_height[t];

        bool clampS = ts.tm & (1 << 2 * t);
        bool clampT = ts.tm & (1 << 2 * t + 1);

        if (clampS) {
            out[len++] = (ts.tex_width2[t] - 0.5f) / ts.tex_width[t];
        }

        if (clampT) {
            out[len++] = (ts.tex_height2[t] - 0.5f) / ts.tex_height[t];
        }
    }

    if (ts.use_fog) {
        if (ts.use_blend_color) {
            // Shroud/blend mode: blend toward blend_color using fog alpha as factor
            out[len++] = mRdp->blend_color.r / 255.0f;
            out[len++] = mRdp->blend_color.g / 255.0f;
            out[len++] = mRdp->blend_color.b / 255.0f;
            out[len++] = mRdp->fog_color.a / 255.0f;
        } else {
            out[len++] = mRdp->fog_color.r / 255.0f;
            out[len++] = mRdp->fog_color.g / 255.0f;
            out[len++] = mRdp->fog_color.b / 255.0f;
            out[len++] = vtx->color.a / 255.0f; // fog factor (not alpha)
        }
    }

    if (ts.use_grayscale) {
        out[len++] = mRdp->grayscale_color.r / 255.0f;
        out[len++] = mRdp->grayscale_color.g / 255.0f;
        out[len++] = mRdp->grayscale_color.b / 255.0f;
        out[len++] = mRdp->grayscale_color.a / 255.0f; // lerp interpolation factor (not alpha)
    }

    for (int j = 0; j < ts.numInputs; j++) {
        const RGBA* color;
        RGBA tmp;
        for (int k = 0; k < 1 + (ts.use_alpha ? 1 : 0); k++) {
            color = SelectInputColor(ts.comb->shader_input_mapping[k][j], vtx->color, v1->w, tmp);
            if (k == 0) {
                out[len++] = color->r / 255.0f;
                out[len++] = color->g / 255.0f;
                out[len++] = color->b / 255.0f;
            } else {
                if (ts.use_fog && !ts.use_blend_color && color == &vtx->color) {
                    // Shade alpha is 100% for standard fog, blend color mode preserves
                    // it since fog alpha is the blend factor
                    out[len++] = 1.0f;
                } else {
                    out[len++] = color->a / 255.0f;
                }
            }
        }
    }

    // struct RGBA *color = &vtx->color;
    // out[len++] = color->r / 255.0f;
    // out[len++] = color->g / 255.0f;
    // out[len++] = color->b / 255.0f;
    // out[len++] = color->a / 255.0f;
    return len;
}

void Interpreter::GfxSpTri1(uint8_t vtx1_idx, uint8_t vtx2_idx, uint8_t vtx3_idx, bool is_rect) {
    if (mSkippedVertices != 0 && !is_rect) {
        LoadSkippedVertices(1ull << vtx1_idx | 1ull << vtx2_idx | 1ull << vtx3_idx);
    }

    struct LoadedVertex* v1 = &mRsp->loaded_vertices[vtx1_idx];
    struct LoadedVertex* v2 = &mRsp->loaded_vertices[vtx2_idx];
    struct LoadedVertex* v3 = &mRsp->loaded_vertices[vtx3_idx];
    struct LoadedVertex* v_arr[3] = { v1, v2, v3 };

    if (mRecordShadows && !is_rect) {
        RecordShadowTriangle(v_arr);
    }

    // if (rand()%2) return;

    // If not, the whole triangle lies outside the visible area
    bool visible = (v1->clip_rej & v2->clip_rej & v3->clip_rej) == 0;
    bool mirrored = mMirror.on && !is_rect && v1->mirrored && v2->mirrored && v3->mirrored;
    bool in_mirror = mirrored && ((v1->mirror_rej & v2->mirror_rej & v3->mirror_rej) == 0 || mMirror.sky);
    if (!visible && !in_mirror) {
        return;
    }

    const uint32_t cull_both = get_attr(CULL_BOTH);
    const uint32_t cull_front = get_attr(CULL_FRONT);
    const uint32_t cull_back = get_attr(CULL_BACK);
    const uint32_t cull_type = mRsp->geometry_mode & cull_both;

    if (cull_type != 0) {
        if (cull_type == cull_both) {
            // Why is this even an option?
            return;
        }
        // G_EX_INVERT_CULLING is a LUS extension, not tied to a specific ucode,
        // so apply it regardless of the active microcode handler.
        const bool inverted = (mRsp->extra_geometry_mode & G_EX_INVERT_CULLING) != 0;
        if (visible) {
            float dx1 = v1->x / (v1->w) - v2->x / (v2->w);
            float dy1 = v1->y / (v1->w) - v2->y / (v2->w);
            float dx2 = v3->x / (v3->w) - v2->x / (v2->w);
            float dy2 = v3->y / (v3->w) - v2->y / (v2->w);
            float cross = dx1 * dy2 - dy1 * dx2;

            if ((v1->w < 0) ^ (v2->w < 0) ^ (v3->w < 0)) {
                // If one vertex lies behind the eye, negating cross will give the correct result.
                // If all vertices lie behind the eye, the triangle will be rejected anyway.
                cross = -cross;
            }
            if (inverted) {
                cross = -cross;
            }
            visible = cull_type == cull_front ? cross > 0 : cross < 0;
        }
        if (in_mirror && !mMirror.sky) {
            // The same without dividing by w. In a mirror everything turns the other way round.
            const float *a = v1->mirror, *b = v2->mirror, *c = v3->mirror;
            const float cross = a[0] * (b[1] * c[2] - c[1] * b[2]) - a[1] * (b[0] * c[2] - c[0] * b[2]) +
                                a[2] * (b[0] * c[1] - c[0] * b[1]);
            in_mirror = (cull_type == cull_front) != inverted ? cross > 0 : cross < 0;
        }
        if (!visible && !in_mirror) {
            return;
        }
    }

    TriState& ts = mTriState;
    if (!ts.valid || is_rect) {
        PrepareTriState(is_rect);
        ts.valid = !is_rect;
    }

    if (ts.water == WaterKind::Moving && KeepWaterTriangle(v_arr, visible)) {
        // What the water covers shows in it, but not the water itself.
        if (!visible) {
            return;
        }
        mirrored = false;
    }

    if ((ts.waterTextures.on || mBufWaterTextures.on) && ts.waterTextures != mBufWaterTextures) {
        Flush();
        mBufWaterTextures = ts.waterTextures;
    }

    const bool in_sun = !is_rect && (v1->in_sun || v2->in_sun || v3->in_sun);
    uint32_t lights = is_rect ? 0 : v1->lights | v2->lights | v3->lights;
    const uint8_t shade_inputs = in_sun || lights != 0 ? ts.shade_inputs : 0;
    lights = shade_inputs != 0 ? lights : 0;
    if (shade_inputs != mBufShadeInputs || (lights != 0) != (mBufLights != 0)) {
        Flush();
        mBufShadeInputs = shade_inputs;
        mBufLights = 0;
    }
    if (mirrored || mBufMirrored.has_value()) {
        // What only one of them shows is left out by the graphics card.
        const auto cull = mirrored ? std::optional(CullMode()) : std::nullopt;
        if (cull != mBufMirrored) {
            Flush();
            mBufMirrored = cull;
        }
    }
    if (shade_inputs != 0) {
        mBufSun |= in_sun;
        mBufLights |= lights;
        static_assert(sizeof(LoadedVertex::lit) == ShadowedTriangles::LIT_FLOATS * sizeof(float));
        mBufShadows.resize(MAX_TRI_BUFFER * 3 * ShadowedTriangles::LIT_FLOATS);
        const size_t floats = lights != 0 ? ShadowedTriangles::LIT_FLOATS : ShadowedTriangles::SUN_FLOATS;
        for (const LoadedVertex* vtx : v_arr) {
            memcpy(&mBufShadows[mBufShadowsLen], &vtx->lit, floats * sizeof(float));
            mBufShadowsLen += floats;
        }
    }

    if (ts.per_triangle_input) {
        for (const LoadedVertex* vtx : v_arr) {
            mBufVboLen += PackVertex(ts, vtx, v1, mBufVbo + mBufVboLen);
        }
    } else {
        // Vertices are shared by several triangles: pack each once per load and state, then copy.
        for (LoadedVertex* vtx : v_arr) {
            PackedVertex& pv = mPackedVertices[vtx - mRsp->loaded_vertices];
            if (pv.generation != ts.generation) {
                pv.len = PackVertex(ts, vtx, v1, pv.data);
                pv.generation = ts.generation;
            }
            memcpy(mBufVbo + mBufVboLen, pv.data, pv.len * sizeof(float));
            mBufVboLen += pv.len;
        }
    }

    if (++mBufVboNumTris == MAX_TRI_BUFFER) {
        // if (++mBufVbo_num_tris == 1) {
        Flush();
    }
}

void Interpreter::GfxSpGeometryMode(uint32_t clear, uint32_t set) {
    mRsp->geometry_mode &= ~clear;
    mRsp->geometry_mode |= set;
}

void Interpreter::GfxSpExtraGeometryMode(uint32_t clear, uint32_t set) {
    mRsp->extra_geometry_mode &= ~clear;
    mRsp->extra_geometry_mode |= set;
}

void Interpreter::AdjustVIewportOrScissor(XYWidthHeight* area) {
    if (!mFbActive) {
        // Adjust the y origin based on the y-inversion for the active framebuffer
        GfxClipParameters clipParameters = mRapi->GetClipParameters();
        if (clipParameters.invertY) {
            area->y -= area->height;
        } else {
            area->y = mNativeDimensions.height - area->y;
        }

        area->width *= RATIO_X(mActiveFrameBuffer, mCurDimensions);
        area->height *= RATIO_Y(mActiveFrameBuffer, mCurDimensions);
        area->x *= RATIO_X(mActiveFrameBuffer, mCurDimensions);
        area->y *= RATIO_Y(mActiveFrameBuffer, mCurDimensions);

        if (!mRendersToFb || (mMsaaLevel > 1 && mCurDimensions.width == mGameWindowViewport.width &&
                              mCurDimensions.height == mGameWindowViewport.height)) {
            area->x += mGameWindowViewport.x;
            area->y += mGfxCurrentWindowDimensions.height - (mGameWindowViewport.y + mGameWindowViewport.height);
        }
    } else {
        area->y = mActiveFrameBuffer->second.orig_height - area->y;

        if (mActiveFrameBuffer->second.resize) {
            area->width *= RATIO_X(mActiveFrameBuffer, mCurDimensions);
            area->height *= RATIO_Y(mActiveFrameBuffer, mCurDimensions);
            area->x *= RATIO_X(mActiveFrameBuffer, mCurDimensions);
            area->y *= RATIO_Y(mActiveFrameBuffer, mCurDimensions);
        }
    }
}

void Interpreter::CalcAndSetViewport(const F3DVp_t* viewport) {
    // 2 bits fraction
    float width = 2.0f * viewport->vscale[0] / 4.0f;
    float height = 2.0f * viewport->vscale[1] / 4.0f;
    float x = (viewport->vtrans[0] / 4.0f) - width / 2.0f;
    float y = ((viewport->vtrans[1] / 4.0f) + height / 2.0f);

    mRdp->viewport.x = x;
    mRdp->viewport.y = y;
    mRdp->viewport.width = width;
    mRdp->viewport.height = height;

    AdjustVIewportOrScissor(&mRdp->viewport);

    mRdp->viewport_or_scissor_changed = true;
}

void Interpreter::GfxSpMovememF3dex2(uint8_t index, uint8_t offset, const void* data) {
    switch (index) {
        case F3DEX2_G_MV_VIEWPORT:
            CalcAndSetViewport((const F3DVp_t*)data);
            break;
        case F3DEX2_G_MV_LIGHT: {
            int lightidx = offset / 24 - 2;
            if (lightidx >= 0 && lightidx <= MAX_LIGHTS) { // skip lookat
                // NOTE: reads out of bounds if it is an ambient light
                memcpy(mRsp->current_lights + lightidx, data, sizeof(F3DLight));
            } else if (lightidx < 0) {
                memcpy(mRsp->lookat + offset / 24, data, sizeof(F3DLight_t)); // TODO Light?
            }
            break;
        }
    }
}

void Interpreter::GfxSpMovememF3d(uint8_t index, uint8_t offset, const void* data) {
    switch (index) {
        case F3DEX_G_MV_VIEWPORT:
            CalcAndSetViewport((const F3DVp_t*)data);
            break;
        case F3DEX_G_MV_LOOKATY:
        case F3DEX_G_MV_LOOKATX:
            memcpy(mRsp->lookat + (index - F3DEX_G_MV_LOOKATY) / 2, data, sizeof(F3DLight_t));
            break;
        case F3DEX_G_MV_L0:
        case F3DEX_G_MV_L1:
        case F3DEX_G_MV_L2:
        case F3DEX_G_MV_L3:
        case F3DEX_G_MV_L4:
        case F3DEX_G_MV_L5:
        case F3DEX_G_MV_L6:
        case F3DEX_G_MV_L7:
            // NOTE: reads out of bounds if it is an ambient light
            memcpy(mRsp->current_lights + (index - F3DEX_G_MV_L0) / 2, data, sizeof(F3DLight_t));
            break;
    }
}

void Interpreter::GfxSpMovewordF3dex2(uint8_t index, uint16_t offset, uintptr_t data) {
    switch (index) {
        case G_MW_NUMLIGHT:
            mRsp->current_num_lights = data / 24 + 1; // add ambient light
            mRsp->lights_changed = true;
            break;
        case G_MW_FOG:
            mRsp->fog_mul = (int16_t)(data >> 16);
            mRsp->fog_offset = (int16_t)data;
            break;
        case G_MW_SEGMENT: {
            int segNumber = offset / 4;
            mSegmentPointers[segNumber] = data;
        } break;
        case G_MW_SEGMENT_INTERP: {
            int segNumber = offset % 16;
            int segIndex = offset / 16;

            if (segIndex == mInterpolationIndex)
                mSegmentPointers[segNumber] = data;
        } break;
    }
}

void Interpreter::GfxSpMovewordF3d(uint8_t index, uint16_t offset, uintptr_t data) {
    switch (index) {
        case G_MW_NUMLIGHT:
            // Ambient light is included
            // The 31st bit is a flag that lights should be recalculated
            mRsp->current_num_lights = (data - 0x80000000U) / 32;
            mRsp->lights_changed = true;
            break;
        case G_MW_FOG:
            mRsp->fog_mul = (int16_t)(data >> 16);
            mRsp->fog_offset = (int16_t)data;
            break;
        case G_MW_SEGMENT: {
            int segNumber = offset / 4;
            mSegmentPointers[segNumber] = data;
        } break;
        case G_MW_SEGMENT_INTERP: {
            int segNumber = offset % 16;
            int segIndex = offset / 16;

            if (segIndex == mInterpolationIndex)
                mSegmentPointers[segNumber] = data;
        } break;
    }
}

void Interpreter::GfxSpTexture(uint16_t sc, uint16_t tc, uint8_t level, uint8_t tile, uint8_t on) {
    mRsp->texture_scaling_factor.s = sc;
    mRsp->texture_scaling_factor.t = tc;
    if (mRdp->first_tile_index != tile) {
        mRdp->textures_changed[0] = true;
        mRdp->textures_changed[1] = true;
    }

    mRdp->first_tile_index = tile;
}

void Interpreter::GfxDpSetScissor(uint32_t mode, uint32_t ulx, uint32_t uly, uint32_t lrx, uint32_t lry) {
    float x = ulx / 4.0f;
    float y = lry / 4.0f;
    float width = (lrx - ulx) / 4.0f;
    float height = (lry - uly) / 4.0f;

    mRdp->scissor.x = x;
    mRdp->scissor.y = y;
    mRdp->scissor.width = width;
    mRdp->scissor.height = height;

    AdjustVIewportOrScissor(&mRdp->scissor);

    mRdp->viewport_or_scissor_changed = true;
}

void Interpreter::GfxDpSetTextureImage(uint32_t format, uint32_t size, uint32_t width, const char* texPath,
                                       uint32_t texFlags, RawTexMetadata rawTexMetdata, const void* addr) {
    // fprintf(stderr, "GfxDpSetTextureImage: %s (width=%d; size=0x%X)\n",
    //         rawTexMetdata.resource ? rawTexMetdata.resource->GetInitData()->Path.c_str() : nullptr, width, size);
    mRdp->texture_to_load.addr = (const uint8_t*)addr;
    mRdp->texture_to_load.siz = size;
    mRdp->texture_to_load.width = width;
    mRdp->texture_to_load.tex_flags = texFlags;
    mRdp->texture_to_load.raw_tex_metadata = rawTexMetdata;
}

void Interpreter::GfxDpSetTile(uint8_t fmt, uint32_t siz, uint32_t line, uint32_t tmem, uint8_t tile, uint32_t palette,
                               uint32_t cmt, uint32_t maskt, uint32_t shiftt, uint32_t cms, uint32_t masks,
                               uint32_t shifts) {
    // OTRTODO:
    // SUPPORT_CHECK(tmem == 0 || tmem == 256);

    if (cms == G_TX_WRAP && masks == G_TX_NOMASK) {
        cms = G_TX_CLAMP;
    }
    if (cmt == G_TX_WRAP && maskt == G_TX_NOMASK) {
        cmt = G_TX_CLAMP;
    }

    mRdp->texture_tile[tile].palette = palette; // palette should set upper 4 bits of color index in 4b mode
    mRdp->texture_tile[tile].fmt = fmt;
    mRdp->texture_tile[tile].siz = siz;
    mRdp->texture_tile[tile].cms = cms;
    mRdp->texture_tile[tile].cmt = cmt;
    mRdp->texture_tile[tile].masks = masks;
    mRdp->texture_tile[tile].maskt = maskt;
    mRdp->texture_tile[tile].shifts = shifts;
    mRdp->texture_tile[tile].shiftt = shiftt;
    mRdp->texture_tile[tile].line_size_bytes = line * 8;

    mRdp->texture_tile[tile].tmem = tmem;
    // mRdp->texture_tile[tile].tmem_index = tmem / 256; // tmem is the 64-bit word offset, so 256 words means 2 kB

    mRdp->texture_tile[tile].tmem_index =
        tmem != 0; // assume one texture is loaded at address 0 and another texture at any other address

    mRdp->textures_changed[0] = true;
    mRdp->textures_changed[1] = true;
}

void Interpreter::GfxDpSetTileSize(uint8_t tile, uint16_t uls, uint16_t ult, uint16_t lrs, uint16_t lrt) {
    mRdp->texture_tile[tile].uls = uls;
    mRdp->texture_tile[tile].ult = ult;
    mRdp->texture_tile[tile].lrs = lrs;
    mRdp->texture_tile[tile].lrt = lrt;
    mRdp->texture_tile[tile].moves = false;
    mRdp->texture_tile[tile].steps = mRdp->texture_tile[tile].stept = 0.0f;
    mRdp->textures_changed[0] = true;
    mRdp->textures_changed[1] = true;
}

void Interpreter::GfxDpLoadTlut(uint8_t tile, uint32_t high_index) {
    SUPPORT_CHECK(mRdp->texture_to_load.siz == G_IM_SIZ_16b);

    uint16_t tmem = mRdp->texture_tile[tile].tmem;
    const uint8_t* src = mRdp->texture_to_load.addr;
    uint32_t entryCount = high_index + 1;
    uint32_t byteCount = entryCount * 2;

    if (tmem >= 256) {
        // N64 TMEM palette area starts at tmem word 256. Each CI4 palette = 16 entries = 16 tmem words.
        uint32_t paletteByteOffset = (tmem - 256) * 2;

        if (high_index == 255 && paletteByteOffset == 0) {
            // CI8: full 256-entry palette spanning both halves
            memcpy(mRdp->palette_staging[0], src, 256);
            memcpy(mRdp->palette_staging[1], src + 256, 256);
            mRdp->palettes[0] = mRdp->palette_staging[0];
            mRdp->palettes[1] = mRdp->palette_staging[1];
            mRdp->palette_dram_addr[0] = src;
            mRdp->palette_dram_addr[1] = src + 256;
        } else if (paletteByteOffset < 256) {
            // Palettes 0-7 range
            uint32_t copyLen = (paletteByteOffset + byteCount <= 256) ? byteCount : (256 - paletteByteOffset);
            memcpy(mRdp->palette_staging[0] + paletteByteOffset, src, copyLen);
            mRdp->palettes[0] = mRdp->palette_staging[0];
            mRdp->palette_dram_addr[0] = src;
        } else {
            // Palettes 8-15 range
            uint32_t offset = paletteByteOffset - 256;
            uint32_t copyLen = (offset + byteCount <= 256) ? byteCount : (256 - offset);
            memcpy(mRdp->palette_staging[1] + offset, src, copyLen);
            mRdp->palettes[1] = mRdp->palette_staging[1];
            mRdp->palette_dram_addr[1] = src;
        }
    } else {
        // tmem < 256: non-standard location, fall back to direct pointer
        mRdp->palettes[1] = src;
        mRdp->palette_dram_addr[1] = src;
    }
}

void Interpreter::GfxDpLoadBlock(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t dxt) {
    SUPPORT_CHECK(uls == 0);
    SUPPORT_CHECK(ult == 0);

    // The lrs field rather seems to be number of pixels to load
    uint32_t word_size_shift = 0;
    switch (mRdp->texture_to_load.siz) {
        case G_IM_SIZ_4b:
            word_size_shift = -1;
            break;
        case G_IM_SIZ_8b:
            word_size_shift = 0;
            break;
        case G_IM_SIZ_16b:
            word_size_shift = 1;
            break;
        case G_IM_SIZ_32b:
            word_size_shift = 2;
            break;
    }
    uint32_t orig_size_bytes =
        word_size_shift > 0 ? (lrs + 1) << word_size_shift : (lrs + 1) >> (-(int64_t)word_size_shift);
    uint32_t size_bytes = orig_size_bytes;
    if (mRdp->texture_to_load.raw_tex_metadata.h_byte_scale != 1 ||
        mRdp->texture_to_load.raw_tex_metadata.v_pixel_scale != 1) {
        size_bytes *= mRdp->texture_to_load.raw_tex_metadata.h_byte_scale;
        size_bytes *= mRdp->texture_to_load.raw_tex_metadata.v_pixel_scale;
    }
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].orig_size_bytes = orig_size_bytes;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes = size_bytes;
    // Compute actual per-line DRAM stride from SetTextureImage width when available.
    // The standard gDPLoadTextureBlock macro sets width=1, but manually-built DL
    // commands may set the real pixel width.
    uint32_t actual_line_bytes = size_bytes;
    const RawTexMetadata& blkMeta = mRdp->texture_to_load.raw_tex_metadata;
    bool blkHd = blkMeta.h_byte_scale != 1 || blkMeta.v_pixel_scale != 1;
    if (mRdp->texture_to_load.width > 1 && blkHd && blkMeta.height > 0 && size_bytes % blkMeta.height == 0) {
        // HD-upscaled textures report a sentinel SetTextureImage width, so the per-line stride
        // derived from it is bogus. The resource's stored height is authoritative.
        actual_line_bytes = size_bytes / blkMeta.height;
    } else if (mRdp->texture_to_load.width > 1) {
        uint32_t candidate;
        switch (mRdp->texture_to_load.siz) {
            case G_IM_SIZ_4b:
                candidate = (mRdp->texture_to_load.width + 1) / 2;
                break;
            case G_IM_SIZ_8b:
                candidate = mRdp->texture_to_load.width;
                break;
            case G_IM_SIZ_16b:
                candidate = mRdp->texture_to_load.width * 2;
                break;
            case G_IM_SIZ_32b:
                candidate = mRdp->texture_to_load.width * 4;
                break;
            default:
                candidate = mRdp->texture_to_load.width;
                break;
        }
        if (candidate > 0 && candidate < size_bytes && size_bytes % candidate == 0) {
            actual_line_bytes = candidate;
        }
    }
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes = actual_line_bytes;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes = actual_line_bytes;
    // assert(size_bytes <= 4096 && "bug: too big texture");
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].tex_flags = mRdp->texture_to_load.tex_flags;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata = mRdp->texture_to_load.raw_tex_metadata;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr = mRdp->texture_to_load.addr;
    // fprintf(stderr, "GfxDpLoadBlock: line_size = 0x%x; orig = 0x%x; bpp=%d; lrs=%d\n", size_bytes,
    // orig_size_bytes,
    //         mRdp->texture_to_load.siz, lrs);

    const std::string_view texPath =
        mRdp->texture_to_load.raw_tex_metadata.resource != nullptr
            ? GetBaseTexturePath(mRdp->texture_to_load.raw_tex_metadata.resource->GetInitData()->Path)
            : std::string_view{};
    auto maskedTextureIter = mMaskedTextures.find(texPath);
    if (maskedTextureIter != mMaskedTextures.end()) {
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].masked = true;
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].blended =
            maskedTextureIter->second.replacementData != nullptr;
    } else {
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].masked = false;
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].blended = false;
    }

    mRdp->textures_changed[mRdp->texture_tile[tile].tmem_index] = true;
}

void Interpreter::GfxDpLoadTile(uint8_t tile, uint32_t uls, uint32_t ult, uint32_t lrs, uint32_t lrt) {
    SUPPORT_CHECK(tile == G_TX_LOADTILE);

    uint32_t word_size_shift = 0;
    switch (mRdp->texture_to_load.siz) {
        case G_IM_SIZ_4b:
            word_size_shift = 0;
            break;
        case G_IM_SIZ_8b:
            word_size_shift = 0;
            break;
        case G_IM_SIZ_16b:
            word_size_shift = 1;
            break;
        case G_IM_SIZ_32b:
            word_size_shift = 2;
            break;
    }

    uint32_t offset_x = uls >> G_TEXTURE_IMAGE_FRAC;
    uint32_t offset_y = ult >> G_TEXTURE_IMAGE_FRAC;
    uint32_t tile_width = ((lrs - uls) >> G_TEXTURE_IMAGE_FRAC) + 1;
    uint32_t tile_height = ((lrt - ult) >> G_TEXTURE_IMAGE_FRAC) + 1;
    uint32_t full_image_width = mRdp->texture_to_load.width;

    uint32_t offset_x_in_bytes = offset_x << word_size_shift;
    uint32_t tile_line_size_bytes = tile_width << word_size_shift;
    uint32_t full_image_line_size_bytes = full_image_width << word_size_shift;

    uint32_t orig_size_bytes = tile_line_size_bytes * tile_height;
    uint32_t size_bytes = orig_size_bytes;
    uint32_t start_offset_bytes = full_image_line_size_bytes * offset_y + offset_x_in_bytes;

    float h_byte_scale = mRdp->texture_to_load.raw_tex_metadata.h_byte_scale;
    float v_pixel_scale = mRdp->texture_to_load.raw_tex_metadata.v_pixel_scale;

    if (h_byte_scale != 1 || v_pixel_scale != 1) {
        start_offset_bytes = h_byte_scale * (v_pixel_scale * offset_y * full_image_line_size_bytes + offset_x_in_bytes);
        size_bytes *= h_byte_scale * v_pixel_scale;
        full_image_line_size_bytes *= h_byte_scale;
        tile_line_size_bytes *= h_byte_scale;
    }

    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].orig_size_bytes = orig_size_bytes;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].size_bytes = size_bytes;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].full_image_line_size_bytes = full_image_line_size_bytes;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].line_size_bytes = tile_line_size_bytes;

    //    assert(size_bytes <= 4096 && "bug: too big texture");
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].tex_flags = mRdp->texture_to_load.tex_flags;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].raw_tex_metadata = mRdp->texture_to_load.raw_tex_metadata;
    mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].addr = mRdp->texture_to_load.addr + start_offset_bytes;

    const std::string_view texPath =
        mRdp->texture_to_load.raw_tex_metadata.resource != nullptr
            ? GetBaseTexturePath(mRdp->texture_to_load.raw_tex_metadata.resource->GetInitData()->Path)
            : std::string_view{};
    auto maskedTextureIter = mMaskedTextures.find(texPath);
    if (maskedTextureIter != mMaskedTextures.end()) {
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].masked = true;
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].blended =
            maskedTextureIter->second.replacementData != nullptr;
    } else {
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].masked = false;
        mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index].blended = false;
    }

    mRdp->texture_tile[tile].uls = uls;
    mRdp->texture_tile[tile].ult = ult;
    mRdp->texture_tile[tile].lrs = lrs;
    mRdp->texture_tile[tile].lrt = lrt;

    mRdp->textures_changed[mRdp->texture_tile[tile].tmem_index] = true;
}

/*static uint8_t color_comb_component(uint32_t v) {
    switch (v) {
        case G_CCMUX_TEXEL0:
            return CC_TEXEL0;
        case G_CCMUX_TEXEL1:
            return CC_TEXEL1;
        case G_CCMUX_PRIMITIVE:
            return CC_PRIM;
        case G_CCMUX_SHADE:
            return CC_SHADE;
        case G_CCMUX_ENVIRONMENT:
            return CC_ENV;
        case G_CCMUX_TEXEL0_ALPHA:
            return CC_TEXEL0A;
        case G_CCMUX_LOD_FRACTION:
            return CC_LOD;
        default:
            return CC_0;
    }
}

static inline uint32_t color_comb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return color_comb_component(a) |
           (color_comb_component(b) << 3) |
           (color_comb_component(c) << 6) |
           (color_comb_component(d) << 9);
}

static void GfxDpSetCombineMode(uint32_t rgb, uint32_t alpha) {
    mRdp->combine_mode = rgb | (alpha << 12);
}*/

void Interpreter::GfxDpSetCombineMode(uint32_t rgb, uint32_t alpha, uint32_t rgb_cyc2, uint32_t alpha_cyc2) {
    mRdp->combine_mode = rgb | (alpha << 16) | ((uint64_t)rgb_cyc2 << 28) | ((uint64_t)alpha_cyc2 << 44);
}

static inline uint32_t color_comb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a & 0xf) | ((b & 0xf) << 4) | ((c & 0x1f) << 8) | ((d & 7) << 13);
}

static inline uint32_t alpha_comb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return (a & 7) | ((b & 7) << 3) | ((c & 7) << 6) | ((d & 7) << 9);
}

// Sign-extend a 9-bit value (used for G_SETCONVERT K0..K5).
static inline int16_t sign_extend_9(uint32_t v) {
    return (int16_t)((v & 0x100) ? (int32_t)(v | 0xFFFFFE00u) : (int32_t)v);
}

void Interpreter::GfxDpSetGrayscaleColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    mRdp->grayscale_color.r = r;
    mRdp->grayscale_color.g = g;
    mRdp->grayscale_color.b = b;
    mRdp->grayscale_color.a = a;
}

void Interpreter::GfxDpSetEnvColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    mRdp->env_color.r = r;
    mRdp->env_color.g = g;
    mRdp->env_color.b = b;
    mRdp->env_color.a = a;
}

void Interpreter::GfxDpSetPrimColor(uint8_t m, uint8_t l, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    mRdp->prim_lod_fraction = l;
    mRdp->prim_color.r = r;
    mRdp->prim_color.g = g;
    mRdp->prim_color.b = b;
    mRdp->prim_color.a = a;
}

void Interpreter::GfxDpSetFogColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    mRdp->fog_color.r = r;
    mRdp->fog_color.g = g;
    mRdp->fog_color.b = b;
    mRdp->fog_color.a = a;
}

void Interpreter::GfxDpSetBlendColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    mRdp->blend_color.r = r;
    mRdp->blend_color.g = g;
    mRdp->blend_color.b = b;
    mRdp->blend_color.a = a;
}

void Interpreter::GfxDpSetFillColor(uint32_t packed_color) {
    uint16_t col16 = (uint16_t)packed_color;
    uint32_t r = col16 >> 11;
    uint32_t g = (col16 >> 6) & 0x1f;
    uint32_t b = (col16 >> 1) & 0x1f;
    uint32_t a = col16 & 1;
    mRdp->fill_color.r = SCALE_5_8(r);
    mRdp->fill_color.g = SCALE_5_8(g);
    mRdp->fill_color.b = SCALE_5_8(b);
    mRdp->fill_color.a = a * 255;
}

void Interpreter::GfxDrawRectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry) {
    uint32_t saved_other_mode_h = mRdp->other_mode_h;
    uint32_t cycle_type = (mRdp->other_mode_h & (3U << G_MDSFT_CYCLETYPE));

    if (cycle_type == G_CYC_COPY) {
        mRdp->other_mode_h = (mRdp->other_mode_h & ~(3U << G_MDSFT_TEXTFILT)) | G_TF_POINT;
    }

    // U10.2 coordinates
    float ulxf = ulx;
    float ulyf = uly;
    float lrxf = lrx;
    float lryf = lry;

    ulxf = ulxf / (4.0f * HALF_SCREEN_WIDTH(mActiveFrameBuffer)) - 1.0f;
    ulyf = -(ulyf / (4.0f * HALF_SCREEN_HEIGHT(mActiveFrameBuffer))) + 1.0f;
    lrxf = lrxf / (4.0f * HALF_SCREEN_WIDTH(mActiveFrameBuffer)) - 1.0f;
    lryf = -(lryf / (4.0f * HALF_SCREEN_HEIGHT(mActiveFrameBuffer))) + 1.0f;

    ulxf = AdjXForAspectRatio(ulxf);
    lrxf = AdjXForAspectRatio(lrxf);

    struct LoadedVertex* ul = &mRsp->loaded_vertices[MAX_VERTICES + 0];
    struct LoadedVertex* ll = &mRsp->loaded_vertices[MAX_VERTICES + 1];
    struct LoadedVertex* lr = &mRsp->loaded_vertices[MAX_VERTICES + 2];
    struct LoadedVertex* ur = &mRsp->loaded_vertices[MAX_VERTICES + 3];

    ul->x = ulxf;
    ul->y = ulyf;
    ul->z = -1.0f;
    ul->w = 1.0f;

    ll->x = ulxf;
    ll->y = lryf;
    ll->z = -1.0f;
    ll->w = 1.0f;

    lr->x = lrxf;
    lr->y = lryf;
    lr->z = -1.0f;
    lr->w = 1.0f;

    ur->x = lrxf;
    ur->y = ulyf;
    ur->z = -1.0f;
    ur->w = 1.0f;

    // The coordinates for texture rectangle shall bypass the viewport setting
    struct XYWidthHeight default_viewport;
    if (!mFbActive) {
        default_viewport = { 0, (int16_t)mNativeDimensions.height, mNativeDimensions.width, mNativeDimensions.height };
    } else {
        default_viewport = { 0, (int16_t)mActiveFrameBuffer->second.orig_height, mActiveFrameBuffer->second.orig_width,
                             mActiveFrameBuffer->second.orig_height };
    }

    struct XYWidthHeight viewport_saved = mRdp->viewport;
    uint32_t geometry_mode_saved = mRsp->geometry_mode;

    AdjustVIewportOrScissor(&default_viewport);

    mRdp->viewport = default_viewport;
    mRdp->viewport_or_scissor_changed = true;
    mRsp->geometry_mode = 0;

    GfxSpTri1(MAX_VERTICES + 0, MAX_VERTICES + 1, MAX_VERTICES + 3, true);
    GfxSpTri1(MAX_VERTICES + 1, MAX_VERTICES + 2, MAX_VERTICES + 3, true);

    mRsp->geometry_mode = geometry_mode_saved;
    mRdp->viewport = viewport_saved;
    mRdp->viewport_or_scissor_changed = true;

    if (cycle_type == G_CYC_COPY) {
        mRdp->other_mode_h = saved_other_mode_h;
    }
}

void Interpreter::GfxDpTextureRectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry, uint8_t tile, int16_t uls,
                                        int16_t ult, int16_t dsdx, int16_t dtdy, bool flip) {
    // printf("render %d at %d\n", tile, lrx);
    uint64_t saved_combine_mode = mRdp->combine_mode;
    if ((mRdp->other_mode_h & (3U << G_MDSFT_CYCLETYPE)) == G_CYC_COPY) {
        // Per RDP Command Summary Set Tile's shift s and this dsdx should be set to 4 texels
        // Divide by 4 to get 1 instead
        dsdx >>= 2;

        // Color combiner is turned off in copy mode
        GfxDpSetCombineMode(color_comb(0, 0, 0, G_CCMUX_TEXEL0), alpha_comb(0, 0, 0, G_ACMUX_TEXEL0), 0, 0);

        // Per documentation one extra pixel is added in this modes to each edge
        lrx += 1 << 2;
        lry += 1 << 2;
    }

    // uls and ult are S10.5
    // dsdx and dtdy are S5.10
    // lrx, lry, ulx, uly are U10.2
    // lrs, lrt are S10.5
    if (flip) {
        dsdx = -dsdx;
        dtdy = -dtdy;
    }
    int16_t width = !flip ? lrx - ulx : lry - uly;
    int16_t height = !flip ? lry - uly : lrx - ulx;
    float lrs = ((uls << 7) + dsdx * width) >> 7;
    float lrt = ((ult << 7) + dtdy * height) >> 7;

    LoadedVertex* ul = &mRsp->loaded_vertices[MAX_VERTICES + 0];
    LoadedVertex* ll = &mRsp->loaded_vertices[MAX_VERTICES + 1];
    LoadedVertex* lr = &mRsp->loaded_vertices[MAX_VERTICES + 2];
    LoadedVertex* ur = &mRsp->loaded_vertices[MAX_VERTICES + 3];
    ul->u = uls;
    ul->v = ult;
    lr->u = lrs;
    lr->v = lrt;
    if (!flip) {
        ll->u = uls;
        ll->v = lrt;
        ur->u = lrs;
        ur->v = ult;
    } else {
        ll->u = lrs;
        ll->v = ult;
        ur->u = uls;
        ur->v = lrt;
    }

    uint8_t saved_tile = mRdp->first_tile_index;
    if (saved_tile != tile) {
        mRdp->textures_changed[0] = true;
        mRdp->textures_changed[1] = true;
    }
    mRdp->first_tile_index = tile;

    GfxDrawRectangle(ulx, uly, lrx, lry);
    if (saved_tile != tile) {
        mRdp->textures_changed[0] = true;
        mRdp->textures_changed[1] = true;
    }
    mRdp->first_tile_index = saved_tile;
    mRdp->combine_mode = saved_combine_mode;
}

void Interpreter::GfxDpImageRectangle(int32_t tile, int32_t w, int32_t h, int32_t ulx, int32_t uly, int16_t uls,
                                      int16_t ult, int32_t lrx, int32_t lry, int16_t lrs, int16_t lrt) {

    LoadedVertex* ul = &mRsp->loaded_vertices[MAX_VERTICES + 0];
    LoadedVertex* ll = &mRsp->loaded_vertices[MAX_VERTICES + 1];
    LoadedVertex* lr = &mRsp->loaded_vertices[MAX_VERTICES + 2];
    LoadedVertex* ur = &mRsp->loaded_vertices[MAX_VERTICES + 3];
    ul->u = uls * 32;
    ul->v = ult * 32;
    lr->u = lrs * 32;
    lr->v = lrt * 32;
    ll->u = uls * 32;
    ll->v = lrt * 32;
    ur->u = lrs * 32;
    ur->v = ult * 32;

    // ensure we have the correct texture size, format and starting position
    mRdp->texture_tile[tile].siz = G_IM_SIZ_8b;
    mRdp->texture_tile[tile].fmt = G_IM_FMT_RGBA;
    mRdp->texture_tile[tile].cms = 0;
    mRdp->texture_tile[tile].cmt = 0;
    mRdp->texture_tile[tile].shifts = 0;
    mRdp->texture_tile[tile].shiftt = 0;
    mRdp->texture_tile[tile].uls = 0 * 4;
    mRdp->texture_tile[tile].ult = 0 * 4;
    mRdp->texture_tile[tile].lrs = w * 4;
    mRdp->texture_tile[tile].lrt = h * 4;
    mRdp->texture_tile[tile].line_size_bytes = w << (mRdp->texture_tile[tile].siz >> 1);

    auto& loadtex = mRdp->loaded_texture[mRdp->texture_tile[tile].tmem_index];
    loadtex.full_image_line_size_bytes = loadtex.line_size_bytes = mRdp->texture_tile[tile].line_size_bytes;
    loadtex.size_bytes = loadtex.orig_size_bytes = loadtex.line_size_bytes * h;

    uint8_t saved_tile = mRdp->first_tile_index;
    if (saved_tile != tile) {
        mRdp->textures_changed[0] = true;
        mRdp->textures_changed[1] = true;
    }
    mRdp->first_tile_index = tile;

    GfxDrawRectangle(ulx, uly, lrx, lry);
    if (saved_tile != tile) {
        mRdp->textures_changed[0] = true;
        mRdp->textures_changed[1] = true;
    }
    mRdp->first_tile_index = saved_tile;
}

void Interpreter::GfxDpFillRectangle(int32_t ulx, int32_t uly, int32_t lrx, int32_t lry) {
    if (mRdp->color_image_address == mRdp->z_buf_address) {
        // Fullscreen Z clears are redundant — already done by glClear at frame start.
        bool isFullScreen = (ulx <= 0 && uly <= 0 && lrx >= (int32_t)(mNativeDimensions.width - 1) * 4 &&
                             lry >= (int32_t)(mNativeDimensions.height - 1) * 4);
        if (isFullScreen) {
            return;
        }

        // Partial depth clear (e.g. HUD model regions): clear the actual depth buffer
        // via a scissored depth clear instead of drawing a colored rect to the color buffer.
        Flush();

        // Convert U10.2 coords to pixel coords and add +1 pixel for fill mode
        int32_t expanded_lrx = lrx + (1 << 2);
        int32_t expanded_lry = lry + (1 << 2);
        float x = ulx / 4.0f;
        float y = expanded_lry / 4.0f;
        float w = (expanded_lrx - ulx) / 4.0f;
        float h = (expanded_lry - uly) / 4.0f;
        float halfNativeWidth = (float)HALF_SCREEN_WIDTH(mActiveFrameBuffer);
        x = halfNativeWidth + AdjXForAspectRatio(x - halfNativeWidth);
        w = AdjXForAspectRatio(w);

        struct XYWidthHeight area;
        area.x = (int16_t)x;
        area.y = (int16_t)y;
        area.width = (uint32_t)w;
        area.height = (uint32_t)h;
        AdjustVIewportOrScissor(&area);

        mRapi->ClearDepthRegion(area.x, area.y, area.width, area.height);
        return;
    }
    uint32_t mode = (mRdp->other_mode_h & (3U << G_MDSFT_CYCLETYPE));

    // Expand fullscreen fill rects to cover widescreen viewports.
    // Without this, screen clears and fades only cover the native 4:3 area.
    if (ulx == 0 && uly == 0) {
        bool isFullScreen = (lrx == ((int32_t)(mNativeDimensions.width - 1) * 4) &&
                             lry == ((int32_t)(mNativeDimensions.height - 1) * 4));
        if (isFullScreen) {
            ulx = -1024;
            uly = -1024;
            lrx = 2048;
            lry = 2048;
        }
    }

    if (mode == G_CYC_COPY || mode == G_CYC_FILL) {
        // Per documentation one extra pixel is added in this modes to each edge
        lrx += 1 << 2;
        lry += 1 << 2;
    }

    for (int i = MAX_VERTICES; i < MAX_VERTICES + 4; i++) {
        LoadedVertex* v = &mRsp->loaded_vertices[i];
        v->color = mRdp->fill_color;
    }

    uint64_t saved_combine_mode = mRdp->combine_mode;

    if (mode == G_CYC_FILL) {
        GfxDpSetCombineMode(color_comb(0, 0, 0, G_CCMUX_SHADE), alpha_comb(0, 0, 0, G_ACMUX_SHADE), 0, 0);
    }

    GfxDrawRectangle(ulx, uly, lrx, lry);
    mRdp->combine_mode = saved_combine_mode;
}

void Interpreter::GfxDpSetZImage(void* zBufAddr) {
    mRdp->z_buf_address = zBufAddr;
}

void Interpreter::GfxDpSetColorImage(uint32_t format, uint32_t size, uint32_t width, void* address) {
    mRdp->color_image_address = address;
}

void Interpreter::GfxSpSetOtherMode(uint32_t shift, uint32_t num_bits, uint64_t mode) {
    uint64_t mask = (((uint64_t)1 << num_bits) - 1) << shift;
    uint64_t om = mRdp->other_mode_l | ((uint64_t)mRdp->other_mode_h << 32);
    om = (om & ~mask) | mode;
    mRdp->other_mode_l = (uint32_t)om;
    mRdp->other_mode_h = (uint32_t)(om >> 32);
}

void Interpreter::GfxDpSetOtherMode(uint32_t h, uint32_t l) {
    mRdp->other_mode_h = h;
    mRdp->other_mode_l = l;
}

void Interpreter::Gfxs2dexBgCopy(F3DuObjBg* bg) {
    /*
    bg->b.imageX = 0;
    bg->b.imageW = width * 4;
    bg->b.frameX = frameX * 4;
    bg->b.imageY = 0;
    bg->b.imageH = height * 4;
    bg->b.frameY = frameY * 4;
    bg->b.imagePtr = source;
    bg->b.imageLoad = G_BGLT_LOADTILE;
    bg->b.imageFmt = fmt;
    bg->b.imageSiz = siz;
    bg->b.imagePal = 0;
    bg->b.imageFlip = 0;
    */

    uintptr_t data = (uintptr_t)bg->b.imagePtr;

    uint32_t texFlags = 0;
    RawTexMetadata rawTexMetadata = {};

    if ((bool)gfx_check_image_signature((char*)data)) {
        std::shared_ptr<Fast::Texture> tex = std::static_pointer_cast<Fast::Texture>(LoadForPicture((char*)data));
        texFlags = tex->Flags;
        rawTexMetadata.width = tex->Width;
        rawTexMetadata.height = tex->Height;
        rawTexMetadata.h_byte_scale = tex->HByteScale;
        rawTexMetadata.v_pixel_scale = tex->VPixelScale;
        rawTexMetadata.type = tex->Type;
        rawTexMetadata.resource = tex;
        data = (uintptr_t) reinterpret_cast<char*>(tex->ImageData);
    }

    s16 dsdx = 4 << 10;
    s16 uls = bg->b.imageX << 3;
    // Flip flag only flips horizontally
    if (bg->b.imageFlip == G_BG_FLAG_FLIPS) {
        dsdx = -dsdx;
        uls = (bg->b.imageW - bg->b.imageX) << 3;
    }

    SUPPORT_CHECK(bg->b.imageSiz == G_IM_SIZ_16b);
    GfxDpSetTextureImage(G_IM_FMT_RGBA, G_IM_SIZ_16b, 0, nullptr, texFlags, rawTexMetadata, (void*)data);
    GfxDpSetTile(G_IM_FMT_RGBA, G_IM_SIZ_16b, 0, 0, G_TX_LOADTILE, 0, 0, 0, 0, 0, 0, 0);
    GfxDpLoadBlock(G_TX_LOADTILE, 0, 0, (bg->b.imageW * bg->b.imageH >> 4) - 1, 0);
    GfxDpSetTile(bg->b.imageFmt, G_IM_SIZ_16b, bg->b.imageW >> 4, 0, G_TX_RENDERTILE, bg->b.imagePal, 0, 0, 0, 0, 0, 0);
    GfxDpSetTileSize(G_TX_RENDERTILE, 0, 0, bg->b.imageW, bg->b.imageH);
    GfxDpTextureRectangle(bg->b.frameX, bg->b.frameY, bg->b.frameX + bg->b.imageW - 4, bg->b.frameY + bg->b.imageH - 4,
                          G_TX_RENDERTILE, uls, bg->b.imageY << 3, dsdx, 1 << 10, false);
}

void Interpreter::Gfxs2dexBg1cyc(F3DuObjBg* bg) {
    uintptr_t data = (uintptr_t)bg->b.imagePtr;

    uint32_t texFlags = 0;
    RawTexMetadata rawTexMetadata = {};

    if ((bool)gfx_check_image_signature((char*)data)) {
        std::shared_ptr<Fast::Texture> tex = std::static_pointer_cast<Fast::Texture>(LoadForPicture((char*)data));
        texFlags = tex->Flags;
        rawTexMetadata.width = tex->Width;
        rawTexMetadata.height = tex->Height;
        rawTexMetadata.h_byte_scale = tex->HByteScale;
        rawTexMetadata.v_pixel_scale = tex->VPixelScale;
        rawTexMetadata.type = tex->Type;
        rawTexMetadata.resource = tex;
        data = (uintptr_t) reinterpret_cast<char*>(tex->ImageData);
    }

    // TODO: Implement bg scaling correctly
    s16 uls = bg->b.imageX >> 2;
    s16 lrs = bg->b.imageW >> 2;

    s16 dsdxRect = 1 << 10;
    s16 ulsRect = bg->b.imageX << 3;
    // Flip flag only flips horizontally
    if (bg->b.imageFlip == G_BG_FLAG_FLIPS) {
        dsdxRect = -dsdxRect;
        ulsRect = (bg->b.imageW - bg->b.imageX) << 3;
    }

    GfxDpSetTextureImage(bg->b.imageFmt, bg->b.imageSiz, bg->b.imageW >> 2, nullptr, texFlags, rawTexMetadata,
                         (void*)data);
    GfxDpSetTile(bg->b.imageFmt, bg->b.imageSiz, 0, 0, G_TX_LOADTILE, 0, 0, 0, 0, 0, 0, 0);
    GfxDpLoadBlock(G_TX_LOADTILE, 0, 0, (bg->b.imageW * bg->b.imageH >> 4) - 1, 0);
    GfxDpSetTile(bg->b.imageFmt, bg->b.imageSiz, (((lrs - uls) * bg->b.imageSiz) + 7) >> 3, 0, G_TX_RENDERTILE,
                 bg->b.imagePal, 0, 0, 0, 0, 0, 0);
    GfxDpSetTileSize(G_TX_RENDERTILE, 0, 0, bg->b.imageW, bg->b.imageH);

    GfxDpTextureRectangle(bg->b.frameX, bg->b.frameY, bg->b.frameW, bg->b.frameH, G_TX_RENDERTILE, ulsRect,
                          bg->b.imageY << 3, dsdxRect, 1 << 10, false);
}

void Interpreter::Gfxs2dexRecyCopy(F3DuObjSprite* spr) {
    s16 dsdx = 4 << 10;
    [[maybe_unused]] s16 uls = spr->s.objX << 3;
    // Flip flag only flips horizontally
    if (spr->s.imageFlags == G_BG_FLAG_FLIPS) {
        dsdx = -dsdx;
        uls = (spr->s.imageW - spr->s.objX) << 3;
    }

    int realX = spr->s.objX >> 2;
    int realY = spr->s.objY >> 2;
    int realW = (((spr->s.imageW)) >> 5);
    int realH = (((spr->s.imageH)) >> 5);
    float realSW = spr->s.scaleW / 1024.0f;
    float realSH = spr->s.scaleH / 1024.0f;

    int testX = (realX + (realW / realSW));
    int testY = (realY + (realH / realSH));

    GfxDpTextureRectangle(realX << 2, realY << 2, testX << 2, testY << 2, G_TX_RENDERTILE,
                          (s32)mRdp->texture_tile[0].uls << 3, (s32)mRdp->texture_tile[0].ult << 3,
                          (float)(1 << 10) * realSW, (float)(1 << 10) * realSH, false);
}

void* Interpreter::SegAddr(uintptr_t w1) {
    // Segmented?
    if (w1 & 1) {
        uint32_t segNum = (uint32_t)(w1 >> 24);

        uint32_t offset = w1 & 0x00FFFFFE;

        if (mSegmentPointers[segNum] != 0) {
            return (void*)(mSegmentPointers[segNum] + offset);
        } else {
            return (void*)w1;
        }
    } else {
        return (void*)w1;
    }
}

// Vertices reached through a segment (a runtime vertex buffer, e.g. the Skin system's segment 8) are addressed
// by a BYTE offset that was encoded when a vertex was 16 bytes. sizeof(F3DVtx) is larger under GBI_S32_VTX,
// so the offset must be converted to an element index and re-scaled, or every vertex past the first is
// misaligned. Identical to SegAddr when the two sizes agree.
// Only correct for offsets authored in 16-byte units, i.e. every ROM-exported display list. A runtime-built
// segmented address computed with sizeof(Vtx) (e.g. the unused z_fbdemo.c TransitionTile) would be rescaled
// wrongly; such code must reference its vertices by raw pointer instead.
F3DVtx* Interpreter::SegAddrVtx(uintptr_t w1) {
    if (w1 & 1) {
        uint32_t segNum = (uint32_t)(w1 >> 24);

        uint32_t offset = w1 & 0x00FFFFFE;

        if (mSegmentPointers[segNum] != 0) {
            return (F3DVtx*)(mSegmentPointers[segNum] +
                             (size_t)(offset / OTR_EXPORTED_VTX_SIZE) * sizeof(F3DVtx));
        }
    }
    return (F3DVtx*)w1;
}

#define C0(pos, width) ((cmd->words.w0 >> (pos)) & ((1U << width) - 1))
#define C1(pos, width) ((cmd->words.w1 >> (pos)) & ((1U << width) - 1))

void GfxExecStack::start(F3DGfx* dlist) {
    while (!cmd_stack.empty())
        cmd_stack.pop();
    gfx_path.clear();
    cmd_stack.push(dlist);
    disp_stack.clear();
}

void GfxExecStack::stop() {
    while (!cmd_stack.empty())
        cmd_stack.pop();
    gfx_path.clear();
}

F3DGfx*& GfxExecStack::currCmd() {
    return cmd_stack.top();
}

void GfxExecStack::openDisp(const char* file, int line) {
    disp_stack.push_back({ file, line });
}
void GfxExecStack::closeDisp() {
    disp_stack.pop_back();
}
const std::vector<GfxExecStack::CodeDisp>& GfxExecStack::getDisp() const {
    return disp_stack;
}

void GfxExecStack::branch(F3DGfx* caller) {
    F3DGfx* old = cmd_stack.top();
    cmd_stack.pop();
    cmd_stack.push(nullptr);
    cmd_stack.push(old);

    gfx_path.push_back(caller);
}

void GfxExecStack::call(F3DGfx* caller, F3DGfx* callee) {
    cmd_stack.push(callee);
    gfx_path.push_back(caller);
}

F3DGfx* GfxExecStack::ret() {
    F3DGfx* cmd = cmd_stack.top();

    cmd_stack.pop();
    if (!gfx_path.empty()) {
        gfx_path.pop_back();
    }

    while (cmd_stack.size() > 0 && cmd_stack.top() == nullptr) {
        cmd_stack.pop();
        if (!gfx_path.empty()) {
            gfx_path.pop_back();
        }
    }
    return cmd;
}

void gfx_set_framebuffer(int fb, float noise_scale);
void gfx_reset_framebuffer();
void gfx_copy_framebuffer(int fb_dst_id, int fb_src_id, bool copyOnce, bool* hasCopiedPtr);

// The main type of the handler function. These function will take a pointer to a pointer to a Gfx. It needs to be a
// double pointer because we sometimes need to increment and decrement the underlying pointer Returns false if the
// current opcode should be incremented after the handler ends.
typedef bool (*GfxOpcodeHandlerFunc)(F3DGfx** gfx);

bool gfx_load_ucode_handler_f3dex2(F3DGfx** cmd) {
    Interpreter* gfx = mInstance.lock().get();
    gfx->mRsp->fog_mul = 0;
    gfx->mRsp->fog_offset = 0;
    return false;
}

bool gfx_cull_dl_handler_f3dex2(F3DGfx** cmd) {
    // TODO:
    return false;
}

bool gfx_marker_handler_otr(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    (*cmd0)++;
    F3DGfx* cmd = (*cmd0);
    gfx->mMarkerOn = true;
    return false;
}

bool gfx_invalidate_tex_cache_handler_f3dex2(F3DGfx** cmd) {
    Interpreter* gfx = mInstance.lock().get();
    const uintptr_t texAddr = (*cmd)->words.w1;

    if (texAddr == 0) {
        gfx->TextureCacheClear();
    } else {
        gfx->TextureCacheDelete((const uint8_t*)texAddr);
    }
    return false;
}

bool gfx_noop_handler_f3dex2(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    const char* filename = (const char*)(cmd)->words.w1;
    uint32_t p = C0(16, 8);
    uint32_t l = C0(0, 16);
    if (p == 7) {
        g_exec_stack.openDisp(filename, l);
    } else if (p == 8) {
        if (g_exec_stack.disp_stack.size() == 0) {
            SPDLOG_WARN("CLOSE_DISPS without matching open {}:{}", p, l);
        } else {
            g_exec_stack.closeDisp();
        }
    }
    return false;
}

bool gfx_mtx_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    uintptr_t mtxAddr = cmd->words.w1;

    gfx->GfxSpMatrix(C0(0, 8) ^ F3DEX2_G_MTX_PUSH, (const int32_t*)gfx->SegAddr(mtxAddr));
    return false;
}
// Seems to be the same for all other non F3DEX2 microcodes...
bool gfx_mtx_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    uintptr_t mtxAddr = cmd->words.w1;

    gfx->GfxSpMatrix(C0(16, 8), (const int32_t*)gfx->SegAddr(cmd->words.w1));
    return false;
}

bool gfx_mtx_otr_filepath_handler_custom_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    const char* fileName = (const char*)cmd->words.w1;
    const int32_t* mtx = (const int32_t*)PointerForPicture((const char*)fileName);

    if (mtx != NULL) {
        gfx->GfxSpMatrix(C0(0, 8) ^ F3DEX2_G_MTX_PUSH, mtx);
    }

    return false;
}

bool gfx_mtx_otr_filepath_handler_custom_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    const char* fileName = (const char*)cmd->words.w1;
    const int32_t* mtx = (const int32_t*)PointerForPicture((const char*)fileName);

    if (mtx != NULL) {
        gfx->GfxSpMatrix(C0(16, 8), mtx);
    }

    return false;
}

bool gfx_mtx_otr_filepath_handler_custom(F3DGfx** cmd0) {
    if (ucode_handler_index == ucode_f3dex2) {
        return gfx_mtx_otr_filepath_handler_custom_f3dex2(cmd0);
    } else {
        return gfx_mtx_otr_filepath_handler_custom_f3d(cmd0);
    }
}

bool gfx_mtx_otr_handler_custom_f3dex2(F3DGfx** cmd0) {
    (*cmd0)++;
    F3DGfx* cmd = *cmd0;

    const uint64_t hash = ((uint64_t)cmd->words.w0 << 32) + cmd->words.w1;
    const int32_t* mtx = (const int32_t*)PointerForPicture(hash);

    if (mtx != NULL) {
        Interpreter* gfx = mInstance.lock().get();
        cmd--;
        gfx->GfxSpMatrix(C0(0, 8) ^ F3DEX2_G_MTX_PUSH, mtx);
        cmd++;
    }

    return false;
}

bool gfx_mtx_otr_handler_custom_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    (*cmd0)++;
    F3DGfx* cmd = *cmd0;

    const uint64_t hash = ((uint64_t)cmd->words.w0 << 32) + cmd->words.w1;
    const int32_t* mtx = (const int32_t*)PointerForPicture(hash);
    if (mtx != nullptr) {
        cmd--;
        gfx->GfxSpMatrix(C0(16, 8), mtx);
        cmd++;
    }
    return false;
}

bool gfx_mtx_otr_handler_custom(F3DGfx** cmd0) {
    if (ucode_handler_index == ucode_f3dex2) {
        return gfx_mtx_otr_handler_custom_f3dex2(cmd0);
    } else {
        return gfx_mtx_otr_handler_custom_f3d(cmd0);
    }
}

bool gfx_pop_mtx_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpPopMatrix((uint32_t)(cmd->words.w1 / 64));

    return false;
}

bool gfx_pop_mtx_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpPopMatrix(1);

    return false;
}

bool gfx_movemem_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpMovememF3dex2(C0(0, 8), C0(8, 8) * 8, gfx->SegAddr(cmd->words.w1));

    return false;
}

bool gfx_movemem_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpMovememF3d(C0(16, 8), 0, gfx->SegAddr(cmd->words.w1));

    return false;
}

bool gfx_movemem_handler_otr(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    const uint8_t index = C1(24, 8);
    const uint8_t offset = C1(16, 8);
    const uint8_t hasOffset = C1(8, 8);

    (*cmd0)++;

    const uint64_t hash = ((uint64_t)(*cmd0)->words.w0 << 32) + (*cmd0)->words.w1;

    if (ucode_handler_index == ucode_f3dex2) {
        gfx->GfxSpMovememF3dex2(index, offset, PointerForPicture(hash));
    } else {
        auto light = (Fast::LightEntry*)PointerForPicture(hash);
        uintptr_t data = (uintptr_t)&light->Ambient;
        gfx->GfxSpMovememF3d(index, offset, (void*)(data + (hasOffset == 1 ? 0x8 : 0)));
    }
    return false;
}

bool gfx_push_shader(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    const char* path = (const char*)gfx->SegAddr(cmd->words.w1);

    if (!gfx_check_image_signature(path)) {
        SPDLOG_ERROR("G_PUSH_SHADER: Shader is not a valid OTR resource name, unable to register push shader");
        return false;
    }

    path = &path[7];

    size_t shaderId = static_cast<size_t>(-1);
    for (const auto& shader : gfx->mShaders) {
        if (strcmp(shader.second, path) == 0) {
            shaderId = shader.first;
            break;
        }
    }

    if (shaderId == static_cast<size_t>(-1)) {
        shaderId = gfx->mShadersIndex++;
        gfx->mShaders[shaderId] = path;
    }

    gfx->mShaderStack.push(shaderId);

    return false;
}

bool gfx_pop_shader(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->mShaderStack.pop();

    return false;
}

const char* gfx_get_shader(int16_t id) {
    Interpreter* gfx = mInstance.lock().get();

    for (const std::pair<size_t, const char*>& shader : gfx->mShaders) {
        if (shader.first == id) {
            return shader.second;
        }
    }

    return nullptr; // Use no shader
}

bool gfx_moveword_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpMovewordF3dex2(C0(16, 8), C0(0, 16), cmd->words.w1);

    return false;
}

bool gfx_moveword_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpMovewordF3d(C0(0, 8), C0(8, 16), cmd->words.w1);

    return false;
}

bool gfx_texture_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTexture(C1(16, 16), C1(0, 16), C0(11, 3), C0(8, 3), C0(1, 7));

    return false;
}

// Seems to be the same for all other non F3DEX2 microcodes...
bool gfx_texture_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTexture(C1(16, 16), C1(0, 16), C0(11, 3), C0(8, 3), C0(0, 8));

    return false;
}

// Almost all versions of the microcode have their own version of this opcode
bool gfx_vtx_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = sHotInstance;
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpVertex(C0(12, 8), C0(1, 7) - C0(12, 8), gfx->SegAddrVtx(cmd->words.w1));

    return false;
}

bool gfx_vtx_handler_f3dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    gfx->GfxSpVertex(C0(10, 6), C0(17, 7), gfx->SegAddrVtx(cmd->words.w1));

    return false;
}

bool gfx_vtx_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    // The packed length is a byte count over the archive's vertex size, not the runtime struct's.
    gfx->GfxSpVertex((C0(0, 16)) / OTR_EXPORTED_VTX_SIZE, C0(16, 4), gfx->SegAddrVtx(cmd->words.w1));

    return false;
}

// The vertices of a G_VTX_OTR_HASH command, which takes two words. Null if the resource is missing.
static F3DVtx* ResolveHashVertices(F3DGfx* cmd) {
    // Offset added to the start of the vertices
    const uintptr_t offset = cmd[0].words.w1;

    // We need to know if the offset is a cached pointer or not. An offset greater than one million is not a
    // real offset, so it must be a real pointer
    if (offset > 0xFFFFF) {
        return (F3DVtx*)offset;
    }

    // The CRC64 hash is in the second part of the command
    const uint64_t hash = ((uint64_t)cmd[1].words.w0 << 32) + cmd[1].words.w1;
    const FirstTimeWorkTimer timer(gFirstTimeWorks.files, LOADED_ALREADY_MS);
    auto resourceMgr = Ship::Context::GetRawInstance()->GetResourceManager();
    auto res = resourceMgr->LoadResource(hash);
    F3DVtx* vtx = (F3DVtx*)resourceMgr->GetResourceRawPointer(res);
    if (vtx == nullptr) {
        return nullptr;
    }

    // The exported offset is a BYTE offset into the vertex resource. Its unit is that resource's own
    // on-disk record size (16 for vanilla v0, 22 for the s32 v1 form) - never sizeof(F3DVtx), which is
    // the padded runtime struct. Ask the resource rather than assuming.
    // dynamic_cast, not static: a hash that resolved to some other resource type would otherwise be
    // undefined behaviour. Falls back to the vanilla record size, which is what this assumed before.
    auto vertexRes = std::dynamic_pointer_cast<Fast::Vertex>(res);
    const uint32_t recordSize =
        (vertexRes != nullptr && vertexRes->RecordSize != 0) ? vertexRes->RecordSize : OTR_EXPORTED_VTX_SIZE;
    vtx += offset / recordSize;
    // Keep the pointer in the command, so the next frame skips the lookup.
    cmd[0].words.w1 = (uintptr_t)vtx;
    return vtx;
}

bool gfx_vtx_hash_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = sHotInstance;
    // True means that the whole run is drawn and cmd0 already points behind it.
    if ((gfx->mRsp->extra_geometry_mode & G_EX_STATIC_GEOMETRY) != 0 && gfx->DrawStaticRun(cmd0)) {
        return true;
    }

    F3DGfx* cmd = *cmd0;
    F3DVtx* vtx = ResolveHashVertices(cmd);
    if (vtx != nullptr) {
        gfx->GfxSpVertex(C0(12, 8), C0(1, 7) - C0(12, 8), vtx);
    }
    // This is a two-part display list command
    (*cmd0)++;
    return false;
}

static F3DVtx* ResolveFilepathVertices(const F3DGfx* cmd) {
    F3DVtx* vtx = (F3DVtx*)PointerForPicture((const char*)cmd[0].words.w1);
    return vtx != nullptr ? vtx + (cmd[1].words.w1 & 0xFFFF) : nullptr;
}

bool gfx_vtx_otr_filepath_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = sHotInstance;
    if ((gfx->mRsp->extra_geometry_mode & G_EX_STATIC_GEOMETRY) != 0 && gfx->DrawStaticRun(cmd0)) {
        return true;
    }
    const F3DVtx* vtx = ResolveFilepathVertices(*cmd0);
    (*cmd0)++;
    F3DGfx* cmd = *cmd0;
    if (vtx != nullptr) {
        gfx->GfxSpVertex(cmd->words.w0, cmd->words.w1 >> 16, vtx);
    }
    return false;
}

// ---- Static geometry -------------------------------------------------------------------------------------------
//
// The longer explanation is in docs/STATIC_GEOMETRY.md. In short:
//
// Rooms are drawn from display lists that never change. Under G_EX_STATIC_GEOMETRY each run of vertex loads and
// triangles between two state changes is uploaded once, in model space, and drawn with a single call from then on.
// The commands in between still run every frame, so animated textures, colours and matrices keep working.
//
//   gfx_vtx_*_handler_custom   a run always starts with a vertex load, so these ask DrawStaticRun first
//   DrawStaticRun              finds the run in mStaticRuns, or has it built, and draws it
//   BuildStaticRun             reads the commands of the run and uploads its mesh, once
//   FillStaticConstants        collects the matrix, lights, fog, colours and texture scales of this frame
//   LoadSkippedVertices        for the rare triangle that uses a vertex from an earlier run
//   DropChangedStaticRuns      frees runs whose resources were unloaded or patched, at the start of a frame
//
// Whatever does not fit returns false from DrawStaticRun and takes the usual way through GfxSpVertex and GfxSpTri1.
//
// The CPU and the GPU round depth a little differently, so layers that lie exactly on each other only stay in order if
// both are drawn the same way. That is why even the smallest run is kept on the GPU.

// Memory that was freed or changed since the last frame, as begin and end addresses. Resources can be freed on other
// threads, but meshes can only be freed on the render thread, so the ranges wait here for DropChangedStaticRuns.
static std::mutex sChangedMutex;
static std::vector<std::pair<uintptr_t, uintptr_t>> sChangedRanges;
static std::atomic<bool> sTrackChanges = false; // set once there is anything to drop

void Interpreter::StaticGeometryChanged(const void* data, size_t size) {
    if (sTrackChanges && size != 0) {
        std::lock_guard<std::mutex> lock(sChangedMutex);
        sChangedRanges.emplace_back((uintptr_t)data, (uintptr_t)data + size);
    }
}

// Off: every run takes the usual way. The meshes stay, so switching back costs nothing.
void Interpreter::SetStaticGeometryEnabled(bool enabled) {
    mStaticGeometryEnabled = enabled;
}

void Interpreter::ClearStaticRuns() {
    for (auto& [key, run] : mStaticRuns) {
        if (run.mesh != 0) {
            mRapi->DeleteStaticMesh(run.mesh);
        }
    }
    mStaticRuns.clear();
}

// Called at the start of a frame. A run is dropped if its commands or any of its vertices lie in memory that was
// reported. This has to happen before the next lookup: new resources may reuse the same addresses, which are the key.
void Interpreter::DropChangedStaticRuns() {
    std::vector<std::pair<uintptr_t, uintptr_t>> changed;
    {
        std::lock_guard<std::mutex> lock(sChangedMutex);
        changed.swap(sChangedRanges);
    }
    if (mStaticRunsStale) {
        mStaticRunsStale = false;
        ClearStaticRuns();
        return;
    }
    if (changed.empty() || mStaticRuns.empty()) {
        return;
    }

    std::sort(changed.begin(), changed.end());
    const auto overlaps = [&changed](const void* begin, const void* end) {
        // The ranges are separate blocks of memory, so only the last one that starts before end can overlap.
        auto it = std::lower_bound(changed.begin(), changed.end(), std::make_pair((uintptr_t)end, (uintptr_t)0));
        return it != changed.begin() && std::prev(it)->second > (uintptr_t)begin;
    };
    for (auto it = mStaticRuns.begin(); it != mStaticRuns.end();) {
        const StaticRun& run = it->second;
        bool drop = overlaps(it->first.start, std::max(run.end, it->first.start + 1));
        for (const auto& [vertices, count] : run.sources) {
            drop = drop || overlaps(vertices, vertices + count);
        }
        if (drop) {
            if (run.mesh != 0) {
                mRapi->DeleteStaticMesh(run.mesh);
            }
            it = mStaticRuns.erase(it);
        } else {
            ++it;
        }
    }
}

// The normals of the surfaces themselves. Triangles that touch share them, unless they meet in an edge of more than 45
// degrees.
static void AddNormals(std::vector<StaticMeshVertex>& vertices, const std::vector<uint32_t>& indices) {
    using Vector = std::array<float, 3>;
    const auto dot = [](const Vector& a, const Vector& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const auto add = [](Vector& to, const Vector& v) {
        for (int i = 0; i < 3; i++) {
            to[i] += v[i];
        }
    };
    std::vector<Vector> faces(indices.size() / 3), own(vertices.size());
    for (size_t f = 0; f < faces.size(); f++) {
        const float* p[3];
        for (int i = 0; i < 3; i++) {
            p[i] = vertices[indices[f * 3 + i]].pos;
        }
        for (int i = 0; i < 3; i++) {
            const int j = (i + 1) % 3, k = (i + 2) % 3;
            faces[f][i] = (p[1][j] - p[0][j]) * (p[2][k] - p[0][k]) - (p[1][k] - p[0][k]) * (p[2][j] - p[0][j]);
        }
        for (int i = 0; i < 3; i++) {
            add(own[indices[f * 3 + i]], faces[f]);
        }
    }

    // Vertices in the same place get the same number. The table has a slot for every number and at least as many empty
    // ones, which is several times faster than sorting.
    constexpr uint32_t EMPTY = UINT32_MAX;
    std::vector<uint32_t> table(std::bit_ceil(vertices.size() * 2), EMPTY), place(vertices.size());
    uint32_t places = 0;
    for (size_t v = 0; v < vertices.size(); v++) {
        const float* p = vertices[v].pos;
        uint64_t hash = 0;
        for (int i = 0; i < 3; i++) {
            hash = (hash ^ std::bit_cast<uint32_t>(p[i] + 0.0f)) * 0x9E3779B97F4A7C15ull; // + 0 makes -0 the same as 0
            hash ^= hash >> 32;
        }
        size_t slot = hash & (table.size() - 1);
        while (table[slot] != EMPTY && !std::equal(p, p + 3, vertices[table[slot]].pos)) {
            slot = (slot + 1) & (table.size() - 1);
        }
        if (table[slot] == EMPTY) {
            table[slot] = (uint32_t)v;
            place[v] = places++;
        } else {
            place[v] = place[table[slot]];
        }
    }

    // The faces around every place: those of place n are touching[first[n]] to touching[first[n + 1] - 1].
    std::vector<uint32_t> first(places + 1), touching(indices.size());
    for (const uint32_t v : indices) {
        first[place[v] + 1]++;
    }
    std::partial_sum(first.begin(), first.end(), first.begin());
    std::vector<uint32_t> next(first.begin(), first.end() - 1);
    for (size_t corner = 0; corner < indices.size(); corner++) {
        touching[next[place[indices[corner]]]++] = (uint32_t)(corner / 3);
    }

    for (size_t v = 0; v < vertices.size(); v++) {
        const Vector& mine = own[v];
        const float needed = 0.5f * dot(mine, mine);
        Vector sum{};
        for (uint32_t t = first[place[v]]; t < first[place[v] + 1]; t++) {
            const Vector& face = faces[touching[t]];
            const float along = dot(face, mine);
            if (along > 0.0f && along * along >= needed * dot(face, face)) {
                add(sum, face);
            }
        }
        const float length = std::sqrt(dot(sum, sum));
        for (int i = 0; i < 3; i++) {
            vertices[v].normal[i] = length > 0.0f ? (int8_t)std::lround(sum[i] / length * 127.0f) : 0;
        }
    }
}

// Reads the run that starts at cmd. It ends at the first command that is neither a vertex load nor a triangle, which is
// where the state could change. The vertices stay as they are in the resource: position in model space, colour or
// normal, and texture coordinates after the RSP texture scale. Everything that depends on the frame is left to the
// vertex shader.
// False: the run isn't suitable. run.mesh, lo and hi aren't set.
bool Interpreter::ReadStaticRun(F3DGfx* cmd, StaticRun& run, std::vector<StaticMeshVertex>& vertices,
                                std::vector<uint32_t>& indices) const {
    std::array<uint32_t, MAX_VERTICES> slot_index{}; // for each slot of the RSP vertex buffer: its place in vertices
    bool suitable = true;

    // One vertex load. A slot can be loaded several times in a run, so every load adds new vertices.
    const auto load = [&](size_t count, size_t dest, const F3DVtx* source) {
        if (source == nullptr || dest + count > MAX_VERTICES) {
            suitable = false;
            return;
        }
        run.sources.emplace_back(source, count);
        for (size_t i = 0; i < count; i++) {
            const F3DVtx_t& v = source[i].v;
            // Same rounding as GfxSpVertex.
            const short u = v.tc[0] * mRsp->texture_scaling_factor.s >> 16;
            const short t = v.tc[1] * mRsp->texture_scaling_factor.t >> 16;
            run.slots[dest + i] = &source[i];
            slot_index[dest + i] = (uint32_t)vertices.size();
            vertices.push_back({ { (float)v.ob[0], (float)v.ob[1], (float)v.ob[2] },
                                 { (float)u, (float)t },
                                 { v.cn[0], v.cn[1], v.cn[2], v.cn[3] } });
        }
    };
    // One triangle, given by its three slots.
    const auto triangle = [&](uint32_t a, uint32_t b, uint32_t c) {
        for (uint32_t slot : { a, b, c }) {
            if (slot >= MAX_VERTICES || run.slots[slot] == nullptr) {
                suitable = false; // uses a vertex from before the run
                return;
            }
        }
        indices.insert(indices.end(), { slot_index[a], slot_index[b], slot_index[c] });
    };

    for (bool more = true; more && suitable;) {
        switch ((int8_t)(cmd->words.w0 >> 24)) {
            case OTR_G_VTX_OTR_HASH:
                load(C0(12, 8), C0(1, 7) - C0(12, 8), ResolveHashVertices(cmd));
                cmd += 2;
                break;
            case OTR_G_VTX_OTR_FILEPATH:
                load(cmd[1].words.w0, cmd[1].words.w1 >> 16, ResolveFilepathVertices(cmd));
                cmd += 2;
                break;
            case F3DEX2_G_TRI1:
                triangle(C0(16, 8) / 2, C0(8, 8) / 2, C0(0, 8) / 2);
                cmd++;
                break;
            case F3DEX2_G_TRI2:
                triangle(C0(17, 7), C0(9, 7), C0(1, 7));
                triangle(C1(17, 7), C1(9, 7), C1(1, 7));
                cmd++;
                break;
            case OTR_G_TRI1_OTR:
                triangle((uint8_t)cmd->words.w0, (uint8_t)(cmd->words.w1 >> 16), (uint8_t)cmd->words.w1);
                cmd++;
                break;
            default:
                more = false;
                break;
        }
    }

    // An unsuitable run ends after the command that made it so: the rest may be suitable by itself.
    run.end = cmd;
    if (!suitable || indices.empty()) {
        return false;
    }
    AddNormals(vertices, indices);
    return true;
}

// Reads a run and uploads it.
StaticRun Interpreter::BuildStaticRun(F3DGfx* cmd) {
    StaticRun run;
    std::vector<StaticMeshVertex> vertices;
    std::vector<uint32_t> indices;
    if (!ReadStaticRun(cmd, run, vertices, indices)) {
        return run;
    }
    // The bounds let DrawStaticRun skip runs that are out of view.
    std::fill(std::begin(run.lo), std::end(run.lo), std::numeric_limits<float>::max());
    std::fill(std::begin(run.hi), std::end(run.hi), std::numeric_limits<float>::lowest());
    for (const StaticMeshVertex& v : vertices) {
        for (int i = 0; i < 3; i++) {
            run.lo[i] = std::min(run.lo[i], v.pos[i]);
            run.hi[i] = std::max(run.hi[i], v.pos[i]);
        }
    }
    run.mesh = mRapi->CreateStaticMesh(vertices.data(), vertices.size(), indices.data(), indices.size());
    return run;
}

// Scale and offset from the coordinates of the vertices to those of the texture, and the largest s and t
void Interpreter::FillTextureCoordinates(int t, float uv[4], float texClamp[4]) const {
    const TriState& ts = mTriState;
    const auto& tile = mRdp->texture_tile[ts.effective_tile[t]];
    const auto shift_scale = [](int shift) {
        return shift == 0 ? 1.0f : shift <= 10 ? 1.0f / (1 << shift) : (float)(1 << (16 - shift));
    };
    // Linear filter adds 0.5f to the coordinates
    const float half = (mRdp->other_mode_h & (3U << G_MDSFT_TEXTFILT)) != G_TF_POINT ? 0.5f : 0.0f;
    uv[0] = shift_scale(tile.shifts) / 32.0f / ts.tex_width[t];
    uv[1] = shift_scale(tile.shiftt) / 32.0f / ts.tex_height[t];
    uv[2] = (half - tile.uls / 4.0f) / ts.tex_width[t];
    uv[3] = (half - tile.ult / 4.0f) / ts.tex_height[t];
    texClamp[0] = (ts.tex_width2[t] - 0.5f) / ts.tex_width[t];
    texClamp[1] = (ts.tex_height2[t] - 0.5f) / ts.tex_height[t];
}

// The parts of GfxSpVertex and PackVertex that are the same for every vertex of a draw. The static vertex shaders do
// the rest with them, so a change to the formulas in those two functions has to be made here and in the shaders too.
void Interpreter::FillStaticConstants(StaticMeshConstants& c) const {
    const TriState& ts = mTriState;

    // The matrix, turned so that the shader needs one dot product for each of x, y, z and w. The aspect ratio, a
    // flipped framebuffer and the depth range of the backend are already in it.
    const float aspect = AdjXForAspectRatio(1.0f);
    for (int i = 0; i < 4; i++) {
        const float* row = mRsp->MP_matrix[i];
        c.clip[0][i] = row[0] * aspect;
        c.clip[1][i] = ts.clip.invertY ? -row[1] : row[1];
        c.clip[2][i] = ts.clip.z_is_from_0_to_1 ? (row[2] + row[3]) / 2.0f : row[2];
        c.clip[3][i] = row[3];
        c.fogZ[i] = row[2];
    }

    const auto set = [](float out[4], const RGBA& color) {
        out[0] = color.r / 255.0f;
        out[1] = color.g / 255.0f;
        out[2] = color.b / 255.0f;
        out[3] = color.a / 255.0f;
    };

    // Fog: with G_FOG the RSP replaces the alpha of each vertex by its fog value.
    const bool alpha_from_fog = (mRsp->geometry_mode & G_FOG) != 0;
    c.fogParams[0] = mRsp->fog_mul;
    c.fogParams[1] = mRsp->fog_offset;
    c.fogParams[2] = alpha_from_fog ? 1.0f : 0.0f;
    c.fogParams[3] = ts.use_blend_color ? 0.0f : 1.0f;
    set(c.fogColor, ts.use_blend_color ? mRdp->blend_color : mRdp->fog_color);
    c.fogColor[3] = mRdp->fog_color.a / 255.0f;
    set(c.grayscale, mRdp->grayscale_color);

    // Texture coordinates: tile shift, tile offset and texture size of PackVertex as one scale and one offset. They can
    // change every frame (scrolling water), which is why they are not part of the mesh.
    for (int t = 0; t < 2; t++) {
        if (!ts.usedTextures[t]) {
            continue;
        }
        FillTextureCoordinates(t, c.uv[t], c.texClamp[t]);
    }

    // Lights: the last one is the ambient light. Their directions are in model space already (UpdateLightCoeffs).
    if ((mRsp->geometry_mode & G_LIGHTING) != 0) {
        const int num_lights = mRsp->current_num_lights - 1;
        const auto set_color = [](float out[4], const F3DLight& light) {
            for (int i = 0; i < 3; i++) {
                out[i] = light.l.col[i];
            }
        };
        set_color(c.ambient, mRsp->current_lights[num_lights]);
        c.ambient[3] = 1.0f + num_lights;
        for (int j = 0; j < num_lights; j++) {
            for (int i = 0; i < 3; i++) {
                c.lightDir[j][i] = mRsp->current_lights_coeffs[j][i] / 127.0f;
            }
            set_color(c.lightColor[j], mRsp->current_lights[j]);
        }
    } else {
        c.ambient[0] = sAmbientBoost;
        c.ambient[1] = sSceneBrightness;
    }

    // Inputs of the colour combiner: the shader works out input + inputShade * shade. An input is either the same for
    // the whole draw (primitive colour, environment colour, ...) or the shade of the vertex, separately for colour
    // (k = 0) and alpha (k = 1). SelectInputColor returns the address of this dummy for shade.
    const RGBA shade{};
    for (int j = 0; j < ts.numInputs; j++) {
        for (int k = 0; k < 1 + (ts.use_alpha ? 1 : 0); k++) {
            RGBA tmp{};
            const RGBA* color = SelectInputColor(ts.comb->shader_input_mapping[k][j], shade, 0.0f, tmp);
            const bool is_shade = color == &shade;
            float value[4];
            set(value, *color);
            for (int i = k == 0 ? 0 : 3; i < (k == 0 ? 3 : 4); i++) {
                c.input[j][i] = is_shade ? 0.0f : value[i];
                c.inputShade[j][i] = is_shade ? 1.0f : 0.0f;
            }
            if (k == 1 && is_shade && ts.use_fog && !ts.use_blend_color) {
                // Shade alpha is 100% for standard fog, see PackVertex
                c.input[j][3] = 1.0f;
                c.inputShade[j][3] = 0.0f;
            }
        }
    }
}

// The static vertex shaders know directional lights, which is all that rooms use. Point lights of the microcode,
// texture coordinates made from normals and more than eight lights take the usual way.
bool Interpreter::CanLightStaticRuns() const {
    const int num_lights = mRsp->current_num_lights - 1;
    if ((mRsp->geometry_mode & G_TEXTURE_GEN) != 0 || num_lights < 0 || num_lights > MAX_STATIC_MESH_LIGHTS) {
        return false;
    }
    return (mRsp->geometry_mode & G_LIGHTING_POSITIONAL) == 0 ||
           std::none_of(mRsp->current_lights, mRsp->current_lights + num_lights,
                        [](const F3DLight& light) { return light.p.unk3 != 0; });
}

// ---- Shadows of the sun or moon ----------------------------------------------------------------------------------

constexpr float SHADOW_DISTANCE[SHADOW_CASCADES] = { 400.0f, 1300.0f, 4000.0f, 12000.0f }; // how far each map reaches
constexpr int SHADOW_MAP_STEP = 256; // texels that a map is larger than what it has to hold
constexpr size_t MOVING_BOUNDS_CORNERS = 3 * 64;
constexpr size_t MAX_SHADOW_TRIANGLES = 60000;     // of shapes that move
static std::atomic<float> sShownSunShadows = 0.0f; // strength in the last frame, 0 = none

// A shadow map takes much longer to draw than to look at. So it stays as it is until the sun has turned by this angle
// (radians), and this long (seconds) at least. In each map that moves the shadow of something high by about a pixel,
// far away by more units than close by. The shadows glide, and the cost doesn't grow with the frame rate.
constexpr float SUN_MAP_ANGLE[SHADOW_CASCADES] = { 0.00015f, 0.00035f, 0.0012f, 0.0035f };
constexpr float SUN_MAP_SECONDS[SHADOW_CASCADES] = { 1.0f / 120, 1.0f / 90, 1.0f / 60, 1.0f / 30 };
constexpr float SUN_MAP_JUMP = 0.02f;           // further than this, all maps follow at once
constexpr float SUN_MAP_QUICK_PICTURE = 0.008f; // seconds. With less than that, only one map is turned in a picture

static bool InvertMatrix(const float in[4][4], float out[4][4]) {
    double m[4][8];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            m[i][j] = in[i][j];
            m[i][j + 4] = i == j;
        }
    }
    for (int i = 0; i < 4; i++) {
        int pivot = i;
        for (int j = i + 1; j < 4; j++) {
            pivot = std::abs(m[j][i]) > std::abs(m[pivot][i]) ? j : pivot;
        }
        if (std::abs(m[pivot][i]) < 1e-12) {
            return false;
        }
        std::swap(m[i], m[pivot]);
        for (int j = 0; j < 4; j++) {
            const double f = j == i ? 0.0 : m[j][i] / m[i][i];
            for (int k = i; k < 8; k++) {
                m[j][k] -= f * m[i][k];
            }
        }
    }
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            out[i][j] = (float)(m[i][j + 4] / m[i][i]);
        }
    }
    return true;
}

static void Cross(float out[3], const float a[3], const float b[3]) {
    for (int i = 0; i < 3; i++) {
        out[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
    }
}

// The size of a texel in the world, for a map that holds a ball of this radius
static float SunMapTexel(float radius) {
    return 2.0f * radius / (SHADOW_MAP_SIZE - SHADOW_MAP_STEP - 8);
}

// Lets the maps follow the camera and the sun, as few of them as possible in one picture. centers and radii are the
// balls that they have to hold.
void Interpreter::PlaceSunMaps(const float (&centers)[SHADOW_CASCADES][3], const float (&radii)[SHADOW_CASCADES]) {
    const auto now = std::chrono::steady_clock::now();
    const auto since = [now](std::chrono::steady_clock::time_point then) {
        return std::chrono::duration<float>(now - then).count();
    };
    const float* to_light = mShadowDirection;
    // The lower the sun, the faster its shadows move.
    const float height = std::clamp(to_light[1] * to_light[1], 0.1f, 1.0f);

    float angles[SHADOW_CASCADES], late[SHADOW_CASCADES];
    int latest = 0;
    for (int cascade = 0; cascade < SHADOW_CASCADES; cascade++) {
        const SunMap& map = mSunMaps[cascade];
        const float turned[3] = { to_light[0] - map.axis[2][0], to_light[1] - map.axis[2][1],
                                  to_light[2] - map.axis[2][2] };
        angles[cascade] = std::sqrt(Dot(turned, turned));
        late[cascade] =
            angles[cascade] > SUN_MAP_ANGLE[cascade] * height ? since(map.turned) / SUN_MAP_SECONDS[cascade] : 0.0f;
        latest = late[cascade] > late[latest] ? cascade : latest;
    }
    const bool only_latest = since(mSunMapsTime) < SUN_MAP_QUICK_PICTURE;
    mSunMapsTime = now;

    for (int cascade = 0; cascade < SHADOW_CASCADES; cascade++) {
        SunMap& map = mSunMaps[cascade];
        const float* center = centers[cascade];
        const float texel = SunMapTexel(radii[cascade]);
        float way[3]; // from the middle of the map to where it should be
        for (int i = 0; i < 3; i++) {
            const float moved[3] = { center[0] - map.middle[0], center[1] - map.middle[1], center[2] - map.middle[2] };
            way[i] = Dot(moved, map.axis[i]);
        }
        constexpr float ROOM = SHADOW_MAP_STEP / 2; // texels
        const bool leaves = std::abs(way[0]) > ROOM * texel || std::abs(way[1]) > ROOM * texel;
        const bool anew = map.radius != radii[cascade] || angles[cascade] > 0.5f;
        if (!anew && !leaves && angles[cascade] < SUN_MAP_JUMP &&
            (late[cascade] < 1.0f || (only_latest && cascade != latest))) {
            continue;
        }

        if (anew) {
            map.radius = radii[cascade];
            memcpy(map.axis[2], to_light, sizeof(map.axis[2]));
            const bool high = std::abs(to_light[1]) > 0.9f;
            const float up[3] = { high ? 1.0f : 0.0f, high ? 0.0f : 1.0f, 0.0f };
            Cross(map.axis[0], up, map.axis[2]);
            NormalizeVector(map.axis[0]);
            Cross(map.axis[1], map.axis[2], map.axis[0]);
            memset(map.middle, 0, sizeof(map.middle));
            for (int i = 0; i < 3; i++) {
                way[i] = Dot(center, map.axis[i]);
            }
        }
        for (int i = 0; i < 2; i++) {
            // A little further than needed: the camera will most likely go on that way. By whole texels, or the edges
            // of the shadows would crawl
            const float ahead = !anew && std::abs(way[i]) > ROOM * texel ? std::copysign(ROOM / 2, way[i]) : 0.0f;
            way[i] = std::round(way[i] / texel + ahead) * texel;
        }
        for (int i = 0; i < 3; i++) {
            map.middle[i] += way[0] * map.axis[0][i] + way[1] * map.axis[1][i] + way[2] * map.axis[2][i];
        }
        if (!anew && angles[cascade] > 0.0f) {
            // Around the middle and without a twist, so that the texels slide over the ground as little as possible
            const float along = Dot(map.axis[0], to_light);
            for (int i = 0; i < 3; i++) {
                map.axis[0][i] -= along * to_light[i];
            }
            NormalizeVector(map.axis[0]);
            Cross(map.axis[1], to_light, map.axis[0]);
            memcpy(map.axis[2], to_light, sizeof(map.axis[2]));
        }
        map.turned = now;
    }
}

// Called for the first lit run of a frame, when the camera and the lights are known: draws the shadow maps.
bool Interpreter::PrepareSunShadows() {
    mSunShadows = SunShadows::Off;
    if (!mRapi->SupportsSunShadows()) {
        return false;
    }

    // The game keeps the view in the projection matrix, so the lights and the modelview matrix are in world space.
    // The sun and the moon stand opposite each other. The one above the horizon casts the shadows.
    float to_light[3];
    float best = 0.0f;
    for (int i = 0; i < mRsp->current_num_lights - 1; i++) {
        const F3DLight_t& light = mRsp->current_lights[i].l;
        float dir[3];
        GetLightDirection(light, dir);
        if (dir[0] == 0 && dir[1] == 0 && dir[2] == 0) {
            continue;
        }
        NormalizeVector(dir);
        const float weight = dir[1] * (light.col[0] + light.col[1] + light.col[2]);
        if (weight > best) {
            best = weight;
            mShadowLight = i;
            memcpy(mShadowLightDir, light.dir, sizeof(mShadowLightDir));
            memcpy(to_light, dir, sizeof(dir));
        }
    }
    float inverse[4][4];
    if (best <= 0.0f || !InvertMatrix(mRsp->P_matrix, inverse)) {
        return false;
    }
    memcpy(mShadowDirection, to_light, sizeof(mShadowDirection));
    // Shadows get endless near the horizon, where one light takes over from the other: fade them out before that.
    mShadowStrength = std::clamp((to_light[1] - 0.08f) / 0.2f, 0.0f, 1.0f);
    if (mShadowStrength == 0.0f) {
        return false;
    }
    memcpy(mShadowViewProjection, mRsp->P_matrix, sizeof(mShadowViewProjection));
    mSunShadows = SunShadows::On;
    mRecordShadows = true;
    mRsp->lights_changed = true; // UpdateLightCoeffs looks for the one with shadows

    // The corners of what the camera sees, at the near and the far plane
    float corners[2][4][3], depth[2];
    const float half_width = 1.0f / AdjXForAspectRatio(1.0f);
    for (int far_plane = 0; far_plane < 2; far_plane++) {
        for (int i = 0; i < 4; i++) {
            const float clip[4] = { i & 1 ? half_width : -half_width, i & 2 ? 1.0f : -1.0f, far_plane ? 1.0f : -1.0f,
                                    1.0f };
            float p[4];
            for (int j = 0; j < 4; j++) {
                p[j] = clip[0] * inverse[0][j] + clip[1] * inverse[1][j] + clip[2] * inverse[2][j] +
                       clip[3] * inverse[3][j];
            }
            for (int j = 0; j < 3; j++) {
                corners[far_plane][i][j] = p[j] / p[3];
            }
            depth[far_plane] = 1.0f / p[3];
        }
    }

    // A ball around each map's part of the view keeps its size when the camera turns. The map is a little larger than
    // that: it can stay as it is for as long as possible.
    float centers[SHADOW_CASCADES][3] = {}, radii[SHADOW_CASCADES] = {};
    for (int cascade = 0; cascade < SHADOW_CASCADES; cascade++) {
        const float from = cascade == 0 ? depth[0] : SHADOW_DISTANCE[cascade - 1] * 0.9f;
        float points[8][3];
        for (int i = 0; i < 8; i++) {
            const float t = ((i < 4 ? from : SHADOW_DISTANCE[cascade]) - depth[0]) / (depth[1] - depth[0]);
            for (int j = 0; j < 3; j++) {
                points[i][j] = corners[0][i & 3][j] + (corners[1][i & 3][j] - corners[0][i & 3][j]) * t;
                centers[cascade][j] += points[i][j] / 8.0f;
            }
        }
        for (const auto& p : points) {
            const float d[3] = { p[0] - centers[cascade][0], p[1] - centers[cascade][1], p[2] - centers[cascade][2] };
            radii[cascade] = std::max(radii[cascade], std::sqrt(Dot(d, d)));
        }
        radii[cascade] = std::ceil(radii[cascade] / 16.0f) * 16.0f;
    }
    PlaceSunMaps(centers, radii);

    // How far a box reaches in this direction
    const auto along = [](const float direction[3], const auto& box) {
        std::pair<float, float> result{};
        for (int i = 0; i < 3; i++) {
            const float a0 = direction[i] * box.lo[i], a1 = direction[i] * box.hi[i];
            result.first += std::min(a0, a1);
            result.second += std::max(a0, a1);
        }
        return result;
    };
    constexpr float MOST = std::numeric_limits<float>::max();

    ShadowConstants c{};
    std::vector<const ShadowCaster*> casters[SHADOW_CASCADES];
    memcpy(c.toLight, to_light, sizeof(to_light));
    c.toLight[3] = (float)SHADOW_MAP_SIZE;
    for (int cascade = 0; cascade < SHADOW_CASCADES; cascade++) {
        const auto& [axis, middle, radius, turned] = mSunMaps[cascade];
        const float texel = SunMapTexel(radius);
        const float size = texel * SHADOW_MAP_SIZE;
        const float x = Dot(middle, axis[0]) - size / 2;
        const float y = Dot(middle, axis[1]) - size / 2;

        // Every map holds the whole height of the scene.
        float highest = -MOST, lowest = MOST;
        for (const ShadowCaster& caster : mLastShadowCasters) {
            if (!caster.sun) {
                continue;
            }
            const auto [low, high] = along(axis[2], caster);
            lowest = std::min(lowest, low);
            highest = std::max(highest, high);
            const auto [left, right] = along(axis[0], caster);
            const auto [bottom, top] = along(axis[1], caster);
            if (right > x && left < x + size && top > y && bottom < y + size) {
                casters[cascade].push_back(&caster);
            }
        }
        if (highest < lowest) {
            highest = lowest = 0.0f;
        }
        const float back = lowest - 1.0f;
        const float front = highest + 1.0f;
        for (int j = 0; j < 3; j++) {
            c.toMap[cascade][0][j] = axis[0][j] / size;
            c.toMap[cascade][1][j] = -axis[1][j] / size;
            c.toMap[cascade][2][j] = -axis[2][j] / (front - back);
        }
        c.toMap[cascade][0][3] = -x / size;
        c.toMap[cascade][1][3] = 1.0f + y / size;
        c.toMap[cascade][2][3] = front / (front - back);
        c.texel[cascade] = texel;

        if (cascade < MOVING_SHADOW_CASCADES) {
            Bounds moving = { { MOST, MOST }, { -MOST, -MOST } };
            for (const Bounds& box : mLastMovingBounds) {
                for (int i = 0; i < 2; i++) {
                    const auto [lo, hi] = along(axis[i], box);
                    moving.lo[i] = std::min(moving.lo[i], lo);
                    moving.hi[i] = std::max(moving.hi[i], hi);
                }
            }
            // A few texels more than the triangles need, for the soft edge
            const float border = 4.0f * texel;
            float* part = c.moving[cascade];
            part[0] = std::max((moving.lo[0] - border - x) / size, 0.0f);
            part[1] = std::max(1.0f - (moving.hi[1] + border - y) / size, 0.0f);
            part[2] = std::min((moving.hi[0] + border - x) / size, 1.0f);
            part[3] = std::min(1.0f - (moving.lo[1] - border - y) / size, 1.0f);
        }
    }
    Flush();
    mRapi->DrawShadowMaps(c, casters, mLastMovingShadows);
    return true;
}

// ---- Torches and other lights on static runs --------------------------------------------------------------------

struct PointLight {
    float position[3];
    float reach;
    float color[3];
    int id;         // stays the same while the light exists
    bool shadows;   // may have some
    int beam = -1;  // in sLightBeams, if the light comes through a window
    int number = 0; // 1 + number in PointLightConstants::shadows, 0 = casts none in this frame
};
static std::vector<PointLight> sPointLights;

// Light that comes through a window and goes on in one direction
struct LightBeam {
    float toBeam[3][4]; // see PointLightConstants::beams
    float direction[3];
    float length;
    LightBeamShape shape;
    float lo[3], hi[3]; // what the beam lies in
};
static std::vector<LightBeam> sLightBeams;

// Across and up the window, -1 to 1, and the way from there
static std::array<float, 3> PlaceInBeam(const LightBeam& beam, const float position[3]) {
    std::array<float, 3> at;
    for (int i = 0; i < 3; i++) {
        const float* row = beam.toBeam[i];
        at[i] = position[0] * row[0] + position[1] * row[1] + position[2] * row[2] + row[3];
    }
    return at;
}
static std::vector<PointLight> sShownPointShadows; // those that cast shadows in the last frame, as strong as these were
static bool sPointShadows = true;

constexpr float SHADOW_LIGHT_FADE = 0.3f;

// Whether something moves in the beam, or close to it. The shadows of the room itself are painted into it, so without
// such a thing it needs no shadow map.
bool Interpreter::MovesInBeam(int number) const {
    constexpr float MARGIN = 60.0f; // so that the shadow is there before Link steps into the light
    const LightBeam& beam = sLightBeams[number];
    return std::any_of(mLastMovingBounds.begin(), mLastMovingBounds.end(), [&](const Bounds& box) {
        float middle[3];
        for (int i = 0; i < 3; i++) {
            middle[i] = (box.lo[i] + box.hi[i]) / 2.0f;
        }
        const std::array<float, 3> at = PlaceInBeam(beam, middle);
        for (int i = 0; i < 3; i++) {
            float size = 0.0f;
            for (int j = 0; j < 3; j++) {
                size += std::abs(beam.toBeam[i][j]) * ((box.hi[j] - box.lo[j]) / 2.0f + MARGIN);
            }
            if (at[i] + size < (i == 2 ? 0.0f : -1.0f) || at[i] - size > (i == 2 ? beam.length : 1.0f)) {
                return false;
            }
        }
        return true;
    });
}

// The brightest and nearest lights get shadows. They keep them until another one is clearly more important.
void Interpreter::ChooseShadowLights(const float eye[3], float seconds) {
    std::vector<std::pair<float, const PointLight*>> best;
    for (const PointLight& light : sPointLights) {
        if (!light.shadows || !sPointShadows || (light.beam >= 0 && !MovesInBeam(light.beam))) {
            continue;
        }
        float distance = std::hypot(light.position[0] - eye[0], light.position[1] - eye[1], light.position[2] - eye[2]);
        if (light.beam >= 0) {
            distance = 0.0f; // What matters is that somebody stands in it.
        }
        float weight = std::max({ light.color[0], light.color[1], light.color[2] }) * light.reach / (200.0f + distance);
        if (std::any_of(mShadowLights.begin(), mShadowLights.end(), [&](const ShadowLight& shadows) {
                return shadows.strength > 0.0f && shadows.id == light.id;
            })) {
            weight *= 1.5f;
        }
        best.emplace_back(weight, &light);
    }
    std::sort(best.begin(), best.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    best.resize(std::min(best.size(), mShadowLights.size()));

    for (ShadowLight& shadows : mShadowLights) {
        if (shadows.strength == 0.0f) {
            continue;
        }
        const auto light = std::find_if(sPointLights.begin(), sPointLights.end(),
                                        [&](const PointLight& light) { return light.id == shadows.id; });
        if (light == sPointLights.end()) {
            shadows.strength = 0.0f; // it is gone
            continue;
        }
        std::copy_n(light->position, 3, shadows.position);
        const auto it =
            std::find_if(best.begin(), best.end(), [&](const auto& b) { return b.second->id == shadows.id; });
        if (it != best.end()) {
            shadows.strength = std::min(shadows.strength + seconds / SHADOW_LIGHT_FADE, 1.0f);
            best.erase(it);
        } else {
            shadows.strength = std::max(shadows.strength - seconds / SHADOW_LIGHT_FADE, 0.0f);
        }
    }
    for (const auto& b : best) {
        const auto free = std::find_if(mShadowLights.begin(), mShadowLights.end(),
                                       [](const ShadowLight& shadows) { return shadows.strength == 0.0f; });
        if (free == mShadowLights.end()) {
            break; // until another one has faded out
        }
        free->id = b.second->id;
        std::copy_n(b.second->position, 3, free->position);
        free->reach = 0.0f;
        free->strength = std::clamp(seconds / SHADOW_LIGHT_FADE, 0.001f, 1.0f);
    }
}

// Called for the first static run of a frame, when the camera is known: draws the shadow maps and sends the lights.
void Interpreter::PreparePointLights() {
    mPointLights = PointLights::Off;
    sShownPointShadows.clear();
    if (sPointLights.empty() || !mRapi->SupportsPointLights()) {
        return;
    }
    PointLightConstants c{};
    // The game keeps the view in the projection matrix. The camera is the one point with x, y and w = 0.
    float inverse[4][4];
    if (!InvertMatrix(mRsp->P_matrix, inverse) || inverse[2][3] == 0.0f) {
        return;
    }
    for (int i = 0; i < 3; i++) {
        c.eye[i] = inverse[2][i] / inverse[2][3];
    }
    mPointLights = PointLights::On;
    memcpy(mShadowViewProjection, mRsp->P_matrix, sizeof(mShadowViewProjection));
    mRecordShadows |= sPointShadows;

    const auto now = std::chrono::steady_clock::now();
    ChooseShadowLights(c.eye, std::min(std::chrono::duration<float>(now - mShadowLightsTime).count(), 0.5f));
    mShadowLightsTime = now;

    for (size_t i = 0; i < sPointLights.size(); i++) {
        std::copy_n(sPointLights[i].position, 3, c.position[i]);
        c.position[i][3] = sPointLights[i].reach;
        std::copy_n(sPointLights[i].color, 3, c.color[i]);
        c.color[i][3] = 16.0f * (float)(sPointLights[i].beam + 1);
        sPointLights[i].number = 0;
    }
    for (size_t b = 0; b < sLightBeams.size(); b++) {
        const LightBeam& beam = sLightBeams[b];
        memcpy(c.beams[b], beam.toBeam, sizeof(beam.toBeam));
        std::copy_n(beam.direction, 3, c.beams[b][3]);
        c.beams[b][3][3] = (float)beam.shape;
    }

    std::vector<PointShadowMap> maps;
    for (size_t number = 0; number < mShadowLights.size(); number++) {
        ShadowLight& shadows = mShadowLights[number];
        for (size_t i = 0; i < sPointLights.size() && shadows.strength > 0.0f; i++) {
            if (shadows.id != sPointLights[i].id) {
                continue;
            }
            sPointLights[i].number = (int)number + 1;
            c.color[i][3] += (float)(number + 1);
            // The reach of a flame flickers. The maps shouldn't be drawn again for that.
            if (sPointLights[i].reach > shadows.reach || sPointLights[i].reach < shadows.reach * 0.6f) {
                shadows.reach = sPointLights[i].reach * 1.2f;
            }
        }
        if (shadows.strength > 0.0f) {
            const auto light = std::find_if(sPointLights.begin(), sPointLights.end(),
                                            [&](const PointLight& light) { return light.id == shadows.id; });
            PointLight& shown = sShownPointShadows.emplace_back(*light);
            std::for_each_n(shown.color, 3, [&](float& color) { color *= shadows.strength; });
            c.shadows[number][0] = shadows.strength;
            c.shadows[number][1] = (float)AddPointShadowMaps(shadows, (int)number * 6, maps);
        }
    }
    if (!maps.empty()) {
        Flush();
        mRapi->DrawPointShadowMaps(maps, mLastMovingShadows);
    }
    mRapi->SetPointLights(c);
}

// Adds the six maps of a light, and returns which of them have moving things, as bits.
uint32_t Interpreter::AddPointShadowMaps(const ShadowLight& light, int first, std::vector<PointShadowMap>& maps) const {
    // Half the width of a map at distance 1
    constexpr float HALF = POINT_SHADOW_MAP_SIZE / (POINT_SHADOW_MAP_SIZE - 2.0f * POINT_SHADOW_BORDER);
    uint32_t moving = 0;
    for (int side = 0; side < 6; side++) {
        PointShadowMap& map = maps.emplace_back();
        map.map = first + side;
        map.reach = light.reach;
        map.firstMoving = map.numMoving = 0;
        const int axis = side / 2, across = (axis + 1) % 3, down = (axis + 2) % 3;
        const float sign = side & 1 ? -1.0f : 1.0f;
        memset(map.toClip, 0, sizeof(map.toClip));
        map.toClip[0][across] = 1.0f / HALF;
        map.toClip[0][3] = -light.position[across] / HALF;
        map.toClip[1][down] = -1.0f / HALF;
        map.toClip[1][3] = light.position[down] / HALF;
        map.toClip[2][3] = POINT_SHADOW_NEAR;
        map.toClip[3][axis] = sign;
        map.toClip[3][3] = -sign * light.position[axis];

        // Whether something in this box can cast a shadow on this side
        const auto reaches = [&](const auto& box) {
            float lo[3], hi[3], distance = 0.0f;
            for (int i = 0; i < 3; i++) {
                lo[i] = box.lo[i] - light.position[i];
                hi[i] = box.hi[i] - light.position[i];
                const float d = std::max({ lo[i], -hi[i], 0.0f });
                distance += d * d;
            }
            const float deepest = (sign > 0.0f ? hi[axis] : -lo[axis]) * HALF;
            return distance < light.reach * light.reach && deepest > 0.0f && lo[across] < deepest &&
                   -hi[across] < deepest && lo[down] < deepest && -hi[down] < deepest;
        };
        for (const ShadowCaster& caster : mLastShadowCasters) {
            if (reaches(caster)) {
                map.casters.push_back(&caster);
            }
        }
        size_t end = 0;
        for (size_t i = 0; i < mLastMovingBounds.size(); i++) {
            if (reaches(mLastMovingBounds[i])) {
                map.firstMoving = end == 0 ? i * MOVING_BOUNDS_CORNERS : map.firstMoving;
                end = std::min((i + 1) * MOVING_BOUNDS_CORNERS, mLastMovingShadows.NumCorners());
            }
        }
        if (end != 0) {
            map.numMoving = end - map.firstMoving;
            moving |= 1u << side;
        }
    }
    return moving;
}

// One bit per light that reaches something in these bounds. room: it belongs to a room, and there the light of windows
// is already painted on. So a beam only matters where something casts a shadow into it.
uint32_t Interpreter::PointLightsReaching(const float lo[3], const float hi[3], bool room) const {
    uint32_t reaching = 0;
    for (size_t i = 0; i < sPointLights.size(); i++) {
        const PointLight& light = sPointLights[i];
        if (light.beam >= 0) {
            const LightBeam& beam = sLightBeams[light.beam];
            bool apart = room && light.number == 0;
            for (int j = 0; j < 3; j++) {
                apart |= hi[j] < beam.lo[j] || lo[j] > beam.hi[j];
            }
            reaching |= apart ? 0 : 1u << i;
            continue;
        }
        float distance = 0.0f;
        for (int j = 0; j < 3; j++) {
            const float d = std::max({ lo[j] - light.position[j], light.position[j] - hi[j], 0.0f });
            distance += d * d;
        }
        reaching |= distance < light.reach * light.reach ? 1u << i : 0;
    }
    return reaching;
}

// ---- Fog on the floor ---------------------------------------------------------------------------------------------

// How much brighter the fog is than such light on a floor of middle grey, and how much of a lamp's light stays in it
constexpr float FLOOR_FOG_BRIGHTNESS = 0.78f;
constexpr float FLOOR_FOG_LAMP_LIGHT = 0.12f;

static struct {
    FloorFogArea areas[FLOOR_FOG_AREAS];
    FloorFogGround grounds[FLOOR_FOG_AREAS];
    double seconds;
    float here[2];
    std::vector<FloorFogBody> bodies;
} sFloorFog;

void Interpreter::DrawFloorFog(size_t area) {
    if (area >= FLOOR_FOG_AREAS || sFloorFog.grounds[area].cells.empty() || mFbActive || !mRapi->SupportsFloorFog()) {
        return;
    }
    // The game keeps the view in the projection matrix. The camera is the one point with x, y and w = 0.
    float inverse[4][4];
    if (!InvertMatrix(mRsp->P_matrix, inverse) || inverse[2][3] == 0.0f) {
        return;
    }
    const FloorFogArea& fog = sFloorFog.areas[area];
    FloorFogDraw draw{ (int)area, &fog, &sFloorFog.grounds[area] };
    const float aspect = AdjXForAspectRatio(1.0f);
    for (int i = 0; i < 4; i++) { // The depth in the picture goes from 0 to 1.
        draw.toWorld[i][0] = inverse[0][i] / aspect;
        draw.toWorld[i][1] = inverse[1][i];
        draw.toWorld[i][2] = 2.0f * inverse[2][i];
        draw.toWorld[i][3] = inverse[3][i] - inverse[2][i];
    }
    for (int i = 0; i < 3; i++) {
        draw.eye[i] = inverse[2][i] / inverse[2][3];
    }
    // Small fogs only cost what they cover.
    draw.part[0] = draw.part[1] = 1.0f;
    draw.part[2] = draw.part[3] = 0.0f;
    for (int corner = 0; corner < 8; corner++) {
        const float at[4] = { fog.x + (corner & 1 ? fog.width : 0.0f),
                              corner & 2 ? fog.highest + fog.height * 1.5f : fog.lowest - 2.0f,
                              fog.z + (corner & 4 ? fog.depth : 0.0f), 1.0f };
        float seen[4] = {};
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                seen[j] += at[i] * mRsp->P_matrix[i][j];
            }
        }
        if (seen[3] < 1.0f) { // beside or behind the camera
            draw.part[0] = draw.part[1] = 0.0f;
            draw.part[2] = draw.part[3] = 1.0f;
            break;
        }
        const float place[2] = { 0.5f + 0.5f * aspect * seen[0] / seen[3], 0.5f - 0.5f * seen[1] / seen[3] };
        for (int i = 0; i < 2; i++) {
            draw.part[i] = std::clamp(place[i], 0.0f, draw.part[i]);
            draw.part[i + 2] = std::clamp(place[i], draw.part[i + 2], 1.0f);
        }
    }
    // As bright as a white floor with the light that rooms usually have painted on them
    RGBA painted = { 128, 128, 128, 255 };
    AdjustPaintedLight(painted, true);
    for (int i = 0; i < 3; i++) {
        draw.light[i] = fog.light[i] * painted.r / 255.0f * FLOOR_FOG_BRIGHTNESS;
    }

    // The lamps that matter most here. The light of windows isn't one of them.
    std::vector<std::pair<float, const PointLight*>> lamps;
    for (const PointLight& light : sPointLights) {
        const float x = std::max({ fog.x - light.position[0], light.position[0] - fog.x - fog.width, 0.0f });
        const float y =
            std::max({ fog.lowest - light.position[1], light.position[1] - fog.highest - fog.height, 0.0f });
        const float z = std::max({ fog.z - light.position[2], light.position[2] - fog.z - fog.depth, 0.0f });
        if (light.beam < 0 && std::hypot(x, y, z) < light.reach) {
            const float distance = std::hypot(light.position[0] - draw.eye[0], light.position[1] - draw.eye[1],
                                              light.position[2] - draw.eye[2]);
            const float brightness = std::max({ light.color[0], light.color[1], light.color[2] });
            lamps.emplace_back(brightness * light.reach / (distance + 200.0f), &light);
        }
    }
    draw.numLamps = (int)std::min(lamps.size(), (size_t)FLOOR_FOG_LAMPS);
    std::partial_sort(lamps.begin(), lamps.begin() + draw.numLamps, lamps.end(),
                      [](const auto& a, const auto& b) { return a.first > b.first; });
    for (int i = 0; i < draw.numLamps; i++) {
        const PointLight& light = *lamps[i].second;
        std::copy_n(light.position, 3, draw.lamps[i]);
        draw.lamps[i][3] = light.reach;
        // Paler than the lamp, or cold fog looks like dust by a torch
        const float white = (light.color[0] + light.color[1] + light.color[2]) / 3.0f;
        constexpr float COLD[3] = { 0.85f, 1.0f, 1.15f };
        for (int j = 0; j < 3; j++) {
            draw.lampColors[i][j] = (light.color[j] + white * COLD[j]) * 0.5f * FLOOR_FOG_LAMP_LIGHT;
        }
    }

    draw.seconds = sFloorFog.seconds;
    std::copy_n(sFloorFog.here, 2, draw.here);
    draw.bodies = &sFloorFog.bodies;
    Flush();
    ApplyViewportAndScissor();
    mRapi->DrawFloorFog(draw);
}

// ---- Mirror images on floors --------------------------------------------------------------------------------------

static std::optional<IceMirror> sIceMirror;
static struct {
    std::vector<WaterArea> areas; // empty: water shows no reflections
    WaterLook look;
    uint32_t version = 1; // of the areas, as far as static runs depend on them
    uint32_t place = 1;   // goes up when there are other areas
    int calm = 0;         // so many pictures ago the height of an area changed, 0 = it was longer ago
} sWater;
static std::optional<float> sWaterMirror; // height of the image in this picture

static bool ShowsReflections() {
    return !sWater.areas.empty() && sWater.look.strength > 0.0f;
}

// Whether anything is laid over the water
static bool CoversWater() {
    return ShowsReflections() || (!sWater.areas.empty() && gWaterWaves.on);
}

// When the camera of the scene is set, before anything is drawn
void Interpreter::StartIceMirror() {
    Flush();
    mMirror.on = mMirror.ice = mMirror.scene = false;
    mGroundLight.known = false;
    sWaterMirror.reset();
    float inverse[4][4];
    if ((!sIceMirror.has_value() && sWater.areas.empty() && !gGrass.Grows()) || mFbActive ||
        !InvertMatrix(mRsp->P_matrix, inverse) || inverse[2][3] == 0.0f) {
        return;
    }
    // The game keeps the view in the projection matrix. The camera is the one point with x, y and w = 0.
    IceMirrorDraw draw = {};
    const float aspect = AdjXForAspectRatio(1.0f);
    for (int i = 0; i < 3; i++) {
        draw.eye[i] = inverse[2][i] / inverse[2][3];
    }
    // For places as in LoadedVertex: x is adjusted to the shape of the window.
    float up[4];
    for (int i = 0; i < 4; i++) {
        const float to = i == 0 ? 1.0f / aspect : 1.0f;
        draw.overEye[i] = (inverse[i][1] - draw.eye[1] * inverse[i][3]) * to;
        up[i] = mRsp->P_matrix[1][i] * (i == 0 ? aspect : 1.0f);
        for (int j = 0; j < 4; j++) {
            draw.toWorld[j][i] = inverse[i][j] * to;
            draw.toPicture[i][j] = mRsp->P_matrix[j][i] * (i == 0 ? aspect : 1.0f);
        }
    }
    memcpy(mMirror.up, up, sizeof(up));
    memcpy(mMirror.eye, draw.eye, sizeof(draw.eye));
    memcpy(mMirror.toWorld, draw.toWorld, sizeof(draw.toWorld));
    memcpy(mMirror.viewProjection, mRsp->P_matrix, sizeof(mMirror.viewProjection));
    mMirror.scene = true;
    // In the picture z goes from 0 to w instead of -w to w.
    const auto from = [](float(&plane)[4]) {
        plane[3] -= plane[2];
        plane[2] *= 2.0f;
    };
    from(draw.overEye);
    std::for_each(std::begin(draw.toWorld), std::end(draw.toWorld), from);
    up[2] = (up[2] + up[3]) / 2.0f;
    for (int i = 0; i < 4; i++) {
        draw.toPicture[2][i] = (draw.toPicture[2][i] + draw.toPicture[3][i]) / 2.0f;
    }
    memcpy(draw.up, up, sizeof(up));

    mWaterPicture++;
    if (mWaterPlace != sWater.place) {
        mWaterPlace = sWater.place;
        mWaterMaterials.clear();
    }
    // The image is for the ice, if there is any. The water shows the same one then.
    gWaterWaves.StartPicture();
    std::optional<float> water = CoversWater() ? mRapi->StartWater(draw) : std::nullopt;
    if (!ShowsReflections()) {
        water.reset();
    }
    if (sIceMirror.has_value() && draw.eye[1] >= sIceMirror->y + 1.0f) {
        draw.mirror = *sIceMirror;
        draw.cut = ICE_MIRROR_CUT;
        mMirror.ice = true;
    } else if (water.has_value() && draw.eye[1] >= *water + 1.0f) {
        draw.mirror.y = *water;
        draw.cut = -WATER_CUT;
        draw.cutAway = WATER_CUT_AWAY;
        sWaterMirror = water;
    } else {
        return;
    }
    mMirror.floor = draw.mirror.y;
    mMirror.lowest = std::min(draw.cut, 0.0f);
    mMirror.lowestAway = draw.cutAway;
    for (int i = 0; i < 4; i++) {
        mMirror.height[i] = mMirror.toWorld[1][i] - mMirror.floor * mMirror.toWorld[3][i];
        draw.height[i] = draw.toWorld[1][i] - mMirror.floor * draw.toWorld[3][i];
    }
    mMirror.sky = true;
    mMirror.on = mRapi->StartIceMirror(draw);
}

void Interpreter::LayIceMirror() {
    if (!mMirror.on || !mMirror.ice || mFbActive) {
        return;
    }
    Flush();
    ApplyViewportAndScissor();
    mRapi->LayIceMirror();
}

// Menus and things in front of the camera have a camera of their own.
bool Interpreter::IsInScene() const {
    return mMirror.scene && !mFbActive &&
           memcmp(mRsp->P_matrix, mMirror.viewProjection, sizeof(mMirror.viewProjection)) == 0;
}

bool Interpreter::IsMirrored() const {
    return mMirror.on && IsInScene();
}

// For a draw with the current state
void Interpreter::MirrorNextDraw(StaticMeshCull cull, bool onlyMirrored) {
    // The sky is drawn first, and neither looks at the depth nor leaves any.
    mMirror.sky &= mRenderingState.depth_test_and_mask == 0;
    mRapi->MirrorNextDraw(cull, mMirror.sky, onlyMirrored);
}

// Which side of triangles the current state leaves out, for the graphics card
StaticMeshCull Interpreter::CullMode() const {
    const uint32_t cull = mRsp->geometry_mode & get_attr(CULL_BOTH);
    if (cull == 0) {
        return StaticMeshCull::None;
    }
    const bool inverted = (mRsp->extra_geometry_mode & G_EX_INVERT_CULLING) != 0;
    return (cull == get_attr(CULL_BACK)) != inverted ? StaticMeshCull::Back : StaticMeshCull::Front;
}

// ---- Water ---------------------------------------------------------------------------------------------------------

// What the state says about shapes at the surface of a lake, see water.h
WaterKind Interpreter::GetWaterKind() const {
    const TriState& ts = mTriState;
    const uint32_t mode = mRdp->other_mode_l;
    if (sWater.areas.empty() || ts.is_rect || (mRenderingState.depth_test_and_mask & 1) == 0 ||
        (mode & ZMODE_DEC) == ZMODE_DEC || AddsToPicture(mode)) {
        return WaterKind::None;
    }
    int used = 0, moving = 0;
    for (int t = 0; t < 2; t++) {
        if (ts.usedTextures[t]) {
            used++;
            moving += mRdp->texture_tile[ts.effective_tile[t]].moves ? 1 : 0;
        }
    }
    return used == 0                 ? WaterKind::None
           : moving == used          ? WaterKind::Moving
           : BlendsIntoPicture(mode) ? WaterKind::Still
                                     : WaterKind::None;
}

// By its textures
uint64_t Interpreter::WaterMaterialId() const {
    uint64_t material = 0;
    for (int t = 0; t < 2; t++) {
        if (mTriState.usedTextures[t]) {
            const uint8_t index = mRdp->texture_tile[mTriState.effective_tile[t]].tmem_index;
            material = material * 0x9E3779B97F4A7C15ull + (uintptr_t)mRdp->loaded_texture[index].addr;
        }
    }
    return material;
}

// Whether a triangle lies level at the surface of one of the areas
static bool IsAtSurface(const float (&at)[3][3], WaterKind kind, float above) {
    const auto [lowest, highest] = std::minmax({ at[0][1], at[1][1], at[2][1] });
    if (highest - lowest > WATER_LEVEL) {
        return false;
    }
    const auto [x0, x1] = std::minmax({ at[0][0], at[1][0], at[2][0] });
    const auto [z0, z1] = std::minmax({ at[0][2], at[1][2], at[2][2] });
    const float below = kind == WaterKind::Moving ? WATER_BELOW : WATER_EXACT;
    above = kind == WaterKind::Moving ? above : WATER_EXACT;
    return std::any_of(sWater.areas.begin(), sWater.areas.end(), [&](const WaterArea& area) {
        return x0 >= area.x[0] - WATER_MARGIN && x1 <= area.x[1] + WATER_MARGIN && z0 >= area.z[0] - WATER_MARGIN &&
               z1 <= area.z[1] + WATER_MARGIN && lowest - area.height >= -below && highest - area.height <= above;
    });
}

// The normal of a triangle, on its upper side. Its length is twice the area.
static std::array<float, 3> UpperNormal(const float (&at)[3][3]) {
    std::array<float, 3> normal;
    for (int i = 0; i < 3; i++) {
        const int j = (i + 1) % 3, k = (i + 2) % 3;
        normal[i] = (at[1][j] - at[0][j]) * (at[2][k] - at[0][k]) - (at[1][k] - at[0][k]) * (at[2][j] - at[0][j]);
    }
    if (normal[1] < 0.0f) {
        for (float& n : normal) {
            n = -n;
        }
    }
    return normal;
}

// How far the reflections on a slope reach towards those on level water
static float SlopeStrength(float up) {
    return 0.35f + 0.65f * std::clamp((up - WATER_STEEPEST) / (0.97f - WATER_STEEPEST), 0.0f, 1.0f);
}

// Adds up how long one repeat of a texture is along s and t, for the corners of a triangle, times its size
static void AddRepeat(const float (&at)[3][3], const float (&uv)[3][2], double size, double (&sum)[2]) {
    const double s1 = uv[1][0] - uv[0][0], t1 = uv[1][1] - uv[0][1];
    const double s2 = uv[2][0] - uv[0][0], t2 = uv[2][1] - uv[0][1];
    const double area = std::fabs(s1 * t2 - s2 * t1);
    if (area < 1e-9) {
        return;
    }
    double s = 0.0, t = 0.0;
    for (int i = 0; i < 3; i++) {
        const double a = at[1][i] - at[0][i], b = at[2][i] - at[0][i];
        s += (a * t2 - b * t1) * (a * t2 - b * t1);
        t += (b * s1 - a * s2) * (b * s1 - a * s2);
    }
    sum[0] += std::sqrt(s) / area * size;
    sum[1] += std::sqrt(t) / area * size;
}

constexpr double WATER_TICKS_PER_SECOND = 20.0;
constexpr float WATER_STILL = 30.0f, WATER_FLOWS = 45.0f; // units of the world per second
constexpr float WATER_SAME_SPEED = 0.0002f; // More than what is lost by rounding, less than the slowest scrolling.
constexpr size_t WATER_MOVEMENTS = 32;

// How fast a texture of the current state moves, in repeats per game tick
void Interpreter::GetTextureSpeed(int t, float (&speed)[2]) const {
    const auto& tile = mRdp->texture_tile[mTriState.effective_tile[t]];
    speed[0] = -tile.steps / 4.0f / mTriState.tex_width[t];
    speed[1] = -tile.stept / 4.0f / mTriState.tex_height[t];
}

// Which way the water of a triangle flows, so that its waves can go with it: as its textures move. Both are the same on
// a river, and near to the current that pushes Link. The textures of lakes and ponds move as well, but slower than any
// river, so those stay where they are. uv: of the corners, in repeats
void Interpreter::GetFlow(const float (&at)[3][3], const float (&uv)[2][3][2], float (&flow)[2]) const {
    double sum[2]{};
    int layers = 0;
    for (int t = 0; t < 2; t++) {
        if (!mTriState.usedTextures[t]) {
            continue;
        }
        layers++;
        float speed[2];
        GetTextureSpeed(t, speed);
        const double s1 = uv[t][1][0] - uv[t][0][0], t1 = uv[t][1][1] - uv[t][0][1];
        const double s2 = uv[t][2][0] - uv[t][0][0], t2 = uv[t][2][1] - uv[t][0][1];
        const double area = s1 * t2 - s2 * t1;
        if (std::fabs(area) < 1e-9) {
            continue;
        }
        for (int i = 0; i < 2; i++) {
            const double a = at[1][i * 2] - at[0][i * 2], b = at[2][i * 2] - at[0][i * 2];
            sum[i] -= ((a * t2 - b * t1) * speed[0] + (b * s1 - a * s2) * speed[1]) / area * WATER_TICKS_PER_SECOND;
        }
    }
    const double fast = layers > 0 ? std::hypot(sum[0], sum[1]) / layers : 0.0;
    const double share = std::clamp((fast - WATER_STILL) / (WATER_FLOWS - WATER_STILL), 0.0, 1.0);
    for (int i = 0; i < 2; i++) {
        flow[i] = share > 0.0 ? (float)(sum[i] / layers * share) : 0.0f;
    }
}

// How the textures of the current state have moved, if they are known as those of water, see WaterTextures. The state
// only says where they are now, up to whole repeats. How fast they move is known, too, so the rest follows from where
// they were. Waters with the same textures and different speeds, such as Lake Hylia and the stream that feeds it, meet
// every few seconds, so only the speed can tell them apart.
WaterTextures Interpreter::FollowWaterTextures() {
    if (mTriState.water != WaterKind::Moving || !mMirror.scene || mFbActive) {
        return {};
    }
    const auto known = mWaterMaterials.find(WaterMaterialId());
    if (known == mWaterMaterials.end()) {
        return {};
    }
    float now[2][2]{}, speed[2][2]{};
    for (int t = 0; t < 2; t++) {
        if (mTriState.usedTextures[t]) {
            float uv[4], clamp[4];
            FillTextureCoordinates(t, uv, clamp);
            now[t][0] = uv[2];
            now[t][1] = uv[3];
            GetTextureSpeed(t, speed[t]);
        }
    }
    const double tick = sWater.look.seconds * WATER_TICKS_PER_SECOND;
    // How far it went since then. While the game is paused, some textures move on and the time doesn't.
    const auto way = [&](const WaterMaterial::Movement& movement, int i) {
        return now[i / 2][i % 2] - movement.now[i / 2][i % 2];
    };
    const auto expected = [&](const WaterMaterial::Movement& movement, int i) {
        return (float)(speed[i / 2][i % 2] * (tick - movement.tick));
    };
    auto& movements = known->second.movements;
    WaterMaterial::Movement* nearest = nullptr;
    float least = FLT_MAX;
    for (auto& movement : movements) {
        bool same = true;
        for (int i = 0; i < 4; i++) {
            same &= std::fabs(speed[i / 2][i % 2] - movement.speed[i / 2][i % 2]) < WATER_SAME_SPEED;
        }
        if (!same) {
            continue;
        }
        if (movement.picture == mWaterPicture) {
            if (memcmp(now, movement.now, sizeof(now)) == 0) {
                return movement.textures; // the next part of the same water
            }
            continue;
        }
        float distance = 0.0f;
        for (int i = 0; i < 4; i++) {
            const float off = way(movement, i) - expected(movement, i);
            distance += std::fabs(off - std::round(off));
        }
        if (distance < least) {
            nearest = &movement;
            least = distance;
        }
    }
    if (nearest == nullptr) {
        if (movements.size() >= WATER_MOVEMENTS) { // Something changes its speed all the time.
            std::erase_if(movements, [&](const auto& movement) { return movement.picture != mWaterPicture; });
        }
        nearest = &movements.emplace_back();
        memcpy(nearest->speed, speed, sizeof(speed));
    } else {
        for (int i = 0; i < 4; i++) {
            nearest->textures.moved[i / 2][i % 2] -= (int32_t)std::lround(way(*nearest, i) - expected(*nearest, i));
        }
    }
    memcpy(nearest->now, now, sizeof(now));
    nearest->tick = tick;
    nearest->picture = mWaterPicture;
    nearest->textures.on = sWater.look.varied != 0;
    return nearest->textures;
}

// Whether the current combiner uses the alpha of the vertices, which makes the edges of some water soft
bool Interpreter::UsesVertexAlpha() const {
    const TriState& ts = mTriState;
    return ts.use_alpha && !ts.use_fog &&
           std::any_of(ts.comb->shader_input_mapping[1], ts.comb->shader_input_mapping[1] + ts.numInputs,
                       [](uint8_t input) { return input == G_CCMUX_SHADE; });
}

// Looks for the triangles of a run that are water. The triangle state has to be prepared.
void Interpreter::FindWater(StaticRun& run, F3DGfx* cmd) {
    run.waterChecked = sWater.version;
    run.water.clear();
    run.onlyWater = false;
    const WaterKind kind = mTriState.water;
    if (kind == WaterKind::None) {
        return;
    }
    StaticRun again;
    std::vector<StaticMeshVertex> vertices;
    std::vector<uint32_t> indices;
    if (!ReadStaticRun(cmd, again, vertices, indices)) {
        return;
    }
    const float(*mtx)[4] = mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1];
    const auto turn = [mtx](const float(&v)[3], float move, float(&to)[3]) {
        for (int j = 0; j < 3; j++) {
            to[j] = v[0] * mtx[0][j] + v[1] * mtx[1][j] + v[2] * mtx[2][j] + move * mtx[3][j];
        }
    };
    float uv[2][4]{}, clamp[4];
    for (int t = 0; t < 2; t++) {
        if (mTriState.usedTextures[t]) {
            FillTextureCoordinates(t, uv[t], clamp);
        }
    }

    const bool soft = UsesVertexAlpha();
    const uint64_t material = WaterMaterialId();
    bool known = mWaterMaterials.contains(material);
    double total = 0.0, water = 0.0, repeat[2][2]{}, measured = 0.0;
    std::vector<WaterCorner> slopes;
    for (size_t i = 0; i < indices.size(); i += 3) {
        const StaticMeshVertex* v[3];
        float at[3][3];
        for (int j = 0; j < 3; j++) {
            v[j] = &vertices[indices[i + j]];
            turn(v[j]->pos, 1.0f, at[j]);
        }
        const std::array<float, 3> normal = UpperNormal(at);
        const float size = std::hypot(normal[0], normal[1], normal[2]);
        total += size;
        if (size == 0.0f || normal[1] < WATER_STEEPEST * size) {
            continue;
        }
        const bool level = IsAtSurface(at, kind, WATER_ABOVE);
        if (!level && kind != WaterKind::Moving) {
            continue;
        }
        float place[2][3][2], flow[2]{};
        for (int t = 0; t < 2; t++) {
            for (int j = 0; j < 3; j++) {
                place[t][j][0] = v[j]->uv[0] * uv[t][0];
                place[t][j][1] = v[j]->uv[1] * uv[t][1];
            }
        }
        if (level) {
            measured += size;
            AddRepeat(at, place[0], size, repeat[0]);
            AddRepeat(at, place[1], size, repeat[1]);
        }
        if (kind == WaterKind::Moving) {
            GetFlow(at, place, flow);
        }
        std::vector<WaterCorner>& to = level ? run.water : slopes;
        for (int j = 0; j < 3; j++) {
            WaterCorner& corner = to.emplace_back();
            std::copy_n(at[j], 3, corner.world);
            std::copy_n(v[j]->uv, 2, corner.ripples[0]);
            const float packed[3] = { (float)v[j]->normal[0], (float)v[j]->normal[1], (float)v[j]->normal[2] };
            float smooth[3];
            turn(packed, 0.0f, smooth);
            const float length = std::hypot(smooth[0], smooth[1], smooth[2]);
            for (int k = 0; k < 3; k++) {
                corner.normal[k] = level           ? (k == 1 ? 1.0f : 0.0f)
                                   : length > 0.0f ? (smooth[1] < 0.0f ? -smooth[k] : smooth[k]) / length
                                                   : normal[k] / size;
            }
            corner.strength = SlopeStrength(corner.normal[1]) * (soft ? v[j]->color[3] / 255.0f : 1.0f);
            std::copy_n(flow, 2, corner.flow);
        }
        water += size;
    }
    if (!run.water.empty() && kind == WaterKind::Moving && !known) {
        WaterMaterial& found = mWaterMaterials[material];
        for (int i = 0; i < 4; i++) {
            found.repeat[i / 2][i % 2] = (float)(repeat[i / 2][i % 2] / measured);
        }
        run.waterChecked = ++sWater.version; // for the slopes in other runs
        known = true;
    }
    if (known) {
        run.water.insert(run.water.end(), slopes.begin(), slopes.end());
    }
    run.onlyWater = !run.water.empty() && water > 0.8 * total;
}

// Where the ripples are, for texture coordinates as in LoadedVertex
void Interpreter::PlaceRipples(WaterCorner& corner, const float (&uv)[2][4], const WaterMaterial& material,
                               const WaterTextures& textures, const float (&at)[2]) const {
    for (int t = 0; t < 2; t++) {
        if (mTriState.usedTextures[t]) {
            for (int i = 0; i < 2; i++) {
                corner.ripples[t][i] =
                    (at[i] * uv[t][i] + uv[t][2 + i] + (float)textures.moved[t][i]) * material.repeat[t][i];
            }
        } else {
            const float moved = (float)std::fmod(sWater.look.seconds * 6.0, 1e5);
            corner.ripples[t][0] = corner.world[0] + moved;
            corner.ripples[t][1] = corner.world[2] - moved;
        }
    }
}

// What the current state says about how water is drawn
void Interpreter::FillWaterDraw(WaterDraw& draw) const {
    draw.opaque = !mTriState.use_alpha;
    const bool fog = mTriState.use_fog && !mTriState.use_blend_color && (mRsp->geometry_mode & G_FOG) != 0;
    draw.fog[0] = fog ? (float)mRsp->fog_mul : 0.0f;
    draw.fog[1] = fog ? (float)mRsp->fog_offset : 0.0f;
    draw.look = sWater.look;
}

// After the run itself
void Interpreter::DrawWaterOfRun(const StaticRun& run) {
    float uv[2][4]{}, clamp[4];
    for (int t = 0; t < 2; t++) {
        if (mTriState.usedTextures[t]) {
            FillTextureCoordinates(t, uv[t], clamp);
        }
    }
    static const WaterMaterial unknown{ { { 260.0f, 260.0f }, { 260.0f, 260.0f } } };
    const auto material = mWaterMaterials.find(WaterMaterialId());
    mWaterCorners.clear();
    for (size_t i = 0; i < run.water.size(); i += 3) {
        const WaterCorner* const c = &run.water[i];
        float toEye = 0.0f; // Water isn't seen from below.
        for (int j = 0; j < 3; j++) {
            toEye += (mMirror.eye[j] - c->world[j]) * c->normal[j];
        }
        if (toEye <= 0.0f) {
            continue;
        }
        for (int j = 0; j < 3; j++) {
            WaterCorner& corner = mWaterCorners.emplace_back(c[j]);
            PlaceRipples(corner, uv, material != mWaterMaterials.end() ? material->second : unknown,
                         mTriState.waterTextures, c[j].ripples[0]);
        }
    }
    if (!mWaterCorners.empty()) {
        WaterDraw draw;
        FillWaterDraw(draw);
        draw.corners = mWaterCorners.data();
        draw.count = mWaterCorners.size();
        mRapi->DrawWater(draw);
    }
}

// For water that is an actor or isn't in a static run. Returns whether the triangle is water.
bool Interpreter::KeepWaterTriangle(const LoadedVertex* const v[3], bool visible) {
    if (!IsInScene()) {
        return false;
    }
    float at[3][3];
    for (int i = 0; i < 3; i++) {
        const float place[4] = { v[i]->x, v[i]->y, v[i]->z, v[i]->w };
        float world[4]{};
        for (int j = 0; j < 4; j++) {
            for (int k = 0; k < 4; k++) {
                world[j] += mMirror.toWorld[j][k] * place[k];
            }
        }
        for (int j = 0; j < 3; j++) {
            at[i][j] = world[j] / world[3];
        }
    }
    const std::array<float, 3> normal = UpperNormal(at);
    const float size = std::hypot(normal[0], normal[1], normal[2]);
    if (size == 0.0f || normal[1] < WATER_STEEPEST * size) {
        return false;
    }
    // The heights of the areas change once in a tick, but the shapes move in between, too.
    const bool level = IsAtSurface(at, WaterKind::Moving, WATER_ABOVE + 9.0f);
    const uint64_t material = WaterMaterialId();
    auto known = mWaterMaterials.find(material);
    if (known == mWaterMaterials.end() && !level) {
        return false;
    }
    float uv[2][4]{}, clamp[4];
    for (int t = 0; t < 2; t++) {
        if (mTriState.usedTextures[t]) {
            FillTextureCoordinates(t, uv[t], clamp);
        }
    }
    float place[2][3][2];
    for (int t = 0; t < 2; t++) {
        for (int i = 0; i < 3; i++) {
            place[t][i][0] = v[i]->u * uv[t][0];
            place[t][i][1] = v[i]->v * uv[t][1];
        }
    }
    if (known == mWaterMaterials.end()) {
        known = mWaterMaterials.try_emplace(material).first;
        for (int t = 0; t < 2; t++) {
            double repeat[2]{};
            AddRepeat(at, place[t], 1.0, repeat);
            known->second.repeat[t][0] = (float)repeat[0];
            known->second.repeat[t][1] = (float)repeat[1];
        }
        sWater.version++;
    }
    float toEye = 0.0f;
    for (int i = 0; i < 3; i++) {
        toEye += (mMirror.eye[i] - at[0][i]) * normal[i];
    }
    if (!visible || toEye <= 0.0f || !CoversWater()) {
        return true;
    }
    if (mWater.corners.empty()) {
        FillWaterDraw(mWater.draw);
    }
    const bool soft = UsesVertexAlpha();
    float flow[2];
    GetFlow(at, place, flow);
    for (int i = 0; i < 3; i++) {
        WaterCorner& corner = mWater.corners.emplace_back();
        std::copy_n(flow, 2, corner.flow);
        std::copy_n(at[i], 3, corner.world);
        for (int j = 0; j < 3; j++) {
            corner.normal[j] = level ? (j == 1 ? 1.0f : 0.0f) : normal[j] / size;
        }
        corner.strength = SlopeStrength(corner.normal[1]) * (soft ? v[i]->color.a / 255.0f : 1.0f);
        PlaceRipples(corner, uv, known->second, mTriState.waterTextures, { v[i]->u, v[i]->v });
    }
    return true;
}

// Everything solid is drawn, but nothing see-through.
void Interpreter::LayWater() {
    if (!mMirror.scene || mFbActive || !CoversWater()) {
        return;
    }
    Flush();
    ApplyViewportAndScissor();
    mRapi->DrawOpaqueWater();
}

void Interpreter::DrawWaterDrops() {
    if (!mMirror.scene || mFbActive || gWaterWaves.drops.empty()) {
        return;
    }
    Flush();
    ApplyViewportAndScissor();
    mRapi->DrawWaterDrops();
}

// The triangle state has to be prepared.
void Interpreter::RecordShadowCaster(const StaticRun& run, bool sun) {
    const uint32_t mode = mRdp->other_mode_l;
    const bool cutout = (mode & CVG_X_ALPHA) == CVG_X_ALPHA;
    if ((mode & Z_UPD) == 0 || (mode & ZMODE_DEC) == ZMODE_DEC || (!cutout && BlendsIntoPicture(mode))) {
        return;
    }
    if (cutout && !mTriState.valid) {
        PrepareTriState(false); // for the texture
    }

    ShadowCaster& caster = mShadowCasters.emplace_back();
    caster = {};
    caster.mesh = run.mesh;
    caster.sun = sun;
    caster.texture = cutout ? FillCasterTexture(caster.uv, caster.texClamp) : -1;
    FillWorldMatrix(run, caster.world, caster.lo, caster.hi);
}

// What ShadowCaster needs to know about the texture that cuts out the current shape. Returns the texture or -1.
int64_t Interpreter::FillCasterTexture(float uv[4], float texClamp[4]) const {
    const TriState& ts = mTriState;
    const int t = ts.comb->alphaTexture;
    if (t < 0 || !ts.usedTextures[t] || mRenderingState.mTextures[t] == nullptr) {
        return -1;
    }
    FillTextureCoordinates(t, uv, texClamp);
    for (int i = 0; i < 2; i++) {
        texClamp[2 + i] = ts.tm & (1 << (2 * t + i)) ? 1.0f : 0.0f;
        texClamp[i] = texClamp[2 + i] != 0.0f ? texClamp[i] : 0.0f;
    }
    return mRenderingState.mTextures[t]->second.texture_id;
}

// The current matrix from the model to the world, and the bounds of the run there
void Interpreter::FillWorldMatrix(const StaticRun& run, float world[3][4], float lo[3], float hi[3]) const {
    const float(*mtx)[4] = mRsp->modelview_matrix_stack[mRsp->modelview_matrix_stack_size - 1];
    for (int i = 0; i < 3; i++) {
        lo[i] = hi[i] = world[i][3] = mtx[3][i];
        for (int j = 0; j < 3; j++) {
            world[i][j] = mtx[j][i];
            lo[i] += std::min(run.lo[j] * mtx[j][i], run.hi[j] * mtx[j][i]);
            hi[i] += std::max(run.lo[j] * mtx[j][i], run.hi[j] * mtx[j][i]);
        }
    }
}

// Characters, enemies and other things that go through GfxSpTri1. What blends into the picture is mostly smoke, light
// and water and casts no shadow. The game sets G_EX_SUN_SHADOWS for the rest, such as leaves.
void Interpreter::RecordShadowTriangle(const LoadedVertex* const v[3]) {
    const uint32_t mode = mRdp->other_mode_l;
    const bool solid = (mRsp->extra_geometry_mode & G_EX_SUN_SHADOWS) != 0;
    const bool blends = BlendsIntoPicture(mode);
    if ((mRsp->geometry_mode & G_ZBUFFER) == 0 || (mode & ZMODE_DEC) == ZMODE_DEC ||
        (((mode & Z_UPD) == 0 || blends) && !solid) || mMovingShadows.NumCorners() >= MAX_SHADOW_TRIANGLES * 3 ||
        // Menus and things in front of the camera have their own
        memcmp(mRsp->P_matrix, mShadowViewProjection, sizeof(mShadowViewProjection)) != 0) {
        return;
    }

    std::vector<MovingShadowCasters::Part>& parts = mMovingShadows.parts;
    if (blends || (mode & CVG_X_ALPHA) != 0) {
        if (!mTriState.valid) {
            PrepareTriState(false);
        }
        if (parts.empty() || mMovingShadowState != mTriState.generation) {
            MovingShadowCasters::Part part{ mMovingShadows.NumCorners() };
            part.texture = FillCasterTexture(mMovingShadowUv, part.texClamp);
            parts.push_back(part);
            mMovingShadowState = mTriState.generation;
        }
    } else if (parts.empty() || parts.back().texture >= 0) {
        parts.push_back({ mMovingShadows.NumCorners(), 0, -1 });
        mMovingShadowState = 0;
    }
    parts.back().count += 3;
    const float* uv = mMovingShadowUv;
    for (int i = 0; i < 3; i++) {
        mMovingShadows.corners.insert(mMovingShadows.corners.end(),
                                      { v[i]->lit.world[0], v[i]->lit.world[1], v[i]->lit.world[2],
                                        v[i]->u * uv[0] + uv[2], v[i]->v * uv[1] + uv[3] });
    }
}

// Takes over the triangles of the frame that ends. Those with the same texture are put together: every tree of a forest
// would need a draw of its own otherwise.
void Interpreter::GroupMovingShadows() {
    std::vector<MovingShadowCasters::Part>& parts = mMovingShadows.parts;
    const auto before = [](const MovingShadowCasters::Part& a, const MovingShadowCasters::Part& b) {
        return a.texture != b.texture ? a.texture < b.texture : memcmp(a.texClamp, b.texClamp, sizeof(a.texClamp)) < 0;
    };
    std::stable_sort(parts.begin(), parts.end(), before);
    mLastMovingShadows.corners.clear();
    mLastMovingShadows.parts.clear();
    for (const MovingShadowCasters::Part& part : parts) {
        if (mLastMovingShadows.parts.empty() || before(mLastMovingShadows.parts.back(), part)) {
            mLastMovingShadows.parts.push_back(part);
            mLastMovingShadows.parts.back().first = mLastMovingShadows.NumCorners();
            mLastMovingShadows.parts.back().count = 0;
        }
        mLastMovingShadows.parts.back().count += part.count;
        const auto from = mMovingShadows.corners.begin() + part.first * MovingShadowCasters::FLOATS;
        mLastMovingShadows.corners.insert(mLastMovingShadows.corners.end(), from,
                                          from + part.count * MovingShadowCasters::FLOATS);
    }
    mMovingShadows.corners.clear();
    parts.clear();

    mLastMovingBounds.clear();
    const std::vector<float>& corners = mLastMovingShadows.corners;
    constexpr size_t STEP = MOVING_BOUNDS_CORNERS * MovingShadowCasters::FLOATS;
    for (size_t begin = 0; begin < corners.size(); begin += STEP) {
        const float* corner = &corners[begin];
        float x[2] = { corner[0], corner[0] }, y[2] = { corner[1], corner[1] }, z[2] = { corner[2], corner[2] };
        const float* end = corner + std::min(STEP, corners.size() - begin);
        for (; corner < end; corner += MovingShadowCasters::FLOATS) {
            x[0] = std::min(x[0], corner[0]), x[1] = std::max(x[1], corner[0]);
            y[0] = std::min(y[0], corner[1]), y[1] = std::max(y[1], corner[1]);
            z[0] = std::min(z[0], corner[2]), z[1] = std::max(z[1], corner[2]);
        }
        mLastMovingBounds.push_back({ { x[0], y[0], z[0] }, { x[1], y[1], z[1] } });
    }
}

// A picture spends at most about this long on getting things ready that aren't in view yet.
static constexpr float PREPARE_MS = 1.0f;

bool Interpreter::DrawStaticRun(F3DGfx** cmd) {
    // A custom shader brings its own vertex shader.
    if (!mStaticGeometryEnabled || !mRapi->SupportsStaticMeshes() || ucode_handler_index != ucode_f3dex2 ||
        !mShaderStack.empty() || mGfxDebugger->IsDebugging()) {
        return false;
    }
    if ((mRsp->geometry_mode & G_LIGHTING) != 0) {
        if (!CanLightStaticRuns()) {
            return false;
        }
        UpdateLightCoeffs();
    }

    if (*cmd >= mClassicRun.first && *cmd < mClassicRun.second) {
        return false; // inside a run that was turned down below
    }

    // Runs are looked up by the address of their first command. Resources keep their address until they are freed, and
    // then DropChangedStaticRuns has removed their runs.
    const StaticRunKey key = { *cmd, (uint32_t)mRsp->texture_scaling_factor.s << 16 | mRsp->texture_scaling_factor.t };
    auto it = mStaticRuns.find(key);
    if (it == mStaticRuns.end()) {
        sTrackChanges = true;
        const FirstTimeWorkTimer timer(gFirstTimeWorks.meshes);
        it = mStaticRuns.emplace(key, BuildStaticRun(*cmd)).first;
    }
    StaticRun& run = it->second;
    if (run.mesh == 0) {
        // Not suitable. Remember how far it goes, so that its other vertex loads don't start runs of their own.
        mClassicRun = { *cmd, run.end };
        return false;
    }

    const bool shadows = (mRsp->extra_geometry_mode & G_EX_SUN_SHADOWS) != 0 &&
                         (mRsp->geometry_mode & G_LIGHTING) != 0 &&
                         (mSunShadows == SunShadows::On || (mSunShadows == SunShadows::Unknown && PrepareSunShadows()));
    if (mPointLights == PointLights::Unknown) {
        PreparePointLights();
    }
    if (mRecordShadows) {
        // Also for what the camera doesn't see: its shadow may still be in view.
        RecordShadowCaster(run, shadows);
    }

    const bool in_scene = IsInScene();
    bool in_mirror = mMirror.on && in_scene, painted_mirror = false;
    if (in_mirror) {
        float world[3][4], lo[3], hi[3];
        FillWorldMatrix(run, world, lo, hi);
        const float lowest = lo[1] - mMirror.floor, highest = hi[1] - mMirror.floor;
        painted_mirror = mMirror.ice && lowest > ICE_MIRROR_PAINTED - 0.5f && highest < ICE_MIRROR_PAINTED + 0.5f &&
                         highest - lowest < 0.1f && std::min(hi[0] - lo[0], hi[2] - lo[2]) > ICE_MIRROR_PAINTED_SIZE &&
                         BlendsIntoPicture(mRdp->other_mode_l);
        in_mirror = highest > (mMirror.ice ? ICE_MIRROR_FLAT : -1.0f); // the ground under water goes on from its banks
    }

    // Skip the run if all corners of its bounds lie on the wrong side of one clip plane.
    const float aspect = AdjXForAspectRatio(1.0f);
    uint8_t outside = 0xFF, outside_mirror = in_mirror ? 0xFF : 0;
    for (int corner = 0; corner < 8 && (outside != 0 || outside_mirror != 0); corner++) {
        const float p[3] = { corner & 1 ? run.hi[0] : run.lo[0], corner & 2 ? run.hi[1] : run.lo[1],
                             corner & 4 ? run.hi[2] : run.lo[2] };
        float c[4];
        for (int i = 0; i < 4; i++) {
            c[i] = p[0] * mRsp->MP_matrix[0][i] + p[1] * mRsp->MP_matrix[1][i] + p[2] * mRsp->MP_matrix[2][i] +
                   mRsp->MP_matrix[3][i];
        }
        c[0] *= aspect;
        outside &= ClipRejection(c[0], c[1], c[2], c[3]);
        if (in_mirror) {
            float down = 0.0f;
            for (int i = 0; i < 4; i++) {
                down += 2.0f * c[i] * mMirror.height[i];
            }
            for (int i = 0; i < 4; i++) {
                c[i] -= down * mMirror.up[i];
            }
            outside_mirror &= ClipRejection(c[0], c[1], c[2], c[3]);
        }
    }
    const bool visible = outside == 0 && !painted_mirror;
    in_mirror &= outside_mirror == 0 || mMirror.sky;

    // Draw it, unless it is out of view or culls both sides.
    const uint32_t cull = mRsp->geometry_mode & get_attr(CULL_BOTH);
    if (!visible && !run.prepared && gFirstTimeWorks.Ms() < PREPARE_MS) {
        // The camera may turn towards it at any time.
        if (!mTriState.valid) {
            PrepareTriState(false);
        }
        mRapi->PrepareStaticMeshShaders(shadows);
        run.prepared = true;
    }
    const bool grows = in_scene && gGrass.Grows() && mRapi->SupportsGrass();
    if (grows && !visible && run.groundKept != gGrass.floorVersion && gFirstTimeWorks.Ms() < PREPARE_MS) {
        // The grass on it should be there when the camera turns.
        if (!mTriState.valid) {
            PrepareTriState(false);
        }
        if (CanBeGround(run)) {
            StaticMeshConstants constants{};
            FillStaticConstants(constants);
            KeepGround(run, constants);
        }
        run.groundKept = gGrass.floorVersion;
    }
    if ((visible || in_mirror) && (cull == 0 || cull != get_attr(CULL_BOTH))) {
        run.prepared = true;
        // Selects shader, textures, samplers, depth and blend state as for any triangle.
        if (!mTriState.valid) {
            PrepareTriState(false);
        }
        if (mTriState.per_triangle_input) {
            mClassicRun = { *cmd, run.end };
            return false;
        }
        Flush(); // what came before the run is drawn before it
        if (in_scene && run.waterChecked != sWater.version) {
            FindWater(run, *cmd);
        }
        in_mirror &= !run.onlyWater;

        StaticMeshConstants constants{};
        FillStaticConstants(constants);
        if (shadows) {
            constants.sunShadows[0] = (float)mShadowLight;
            constants.sunShadows[1] = mShadowStrength;
        }
        if (shadows || mPointLights == PointLights::On) {
            float lo[3], hi[3];
            FillWorldMatrix(run, constants.world, lo, hi);
            const uint32_t lights = mPointLights == PointLights::On ? PointLightsReaching(lo, hi, true) : 0;
            constants.sunShadows[2] = (float)(lights & 0xFFFF);
            constants.sunShadows[3] = (float)(lights >> 16);
        }
        mRapi->SetCurrentPrimDepth((float)mRdp->prim_depth / N64_PRIM_DEPTH_MAX);
        if (in_mirror) {
            MirrorNextDraw(CullMode(), !visible);
        }
        if (visible || in_mirror) {
            if (mTriState.water == WaterKind::Moving && !mTriState.waterTextures.on) {
                mTriState.waterTextures = FollowWaterTextures(); // They may have been found just now.
            }
            if (mTriState.waterTextures.on) {
                mRapi->VaryNextDraw(mTriState.waterTextures);
            }
            mRapi->DrawStaticMesh(run.mesh, constants, CullMode());
        }
        if (grows && visible && CanBeGround(run)) {
            KeepGround(run, constants);
        }
        if (visible && in_scene && !run.water.empty() && CoversWater()) {
            DrawWaterOfRun(run);
        }
    }

    // The commands of the run are skipped, so the RSP vertex buffer doesn't hold its vertices. Note where they are, in
    // case a later triangle uses one of them.
    for (size_t i = 0; i < MAX_VERTICES; i++) {
        if (run.slots[i] != nullptr) {
            mSkippedVertices |= 1ull << i;
            mSkippedSources[i] = run.slots[i];
            mSkippedRuns[i] = key;
        }
    }
    *cmd = const_cast<F3DGfx*>(run.end);
    return true;
}

// ---- Grass ---------------------------------------------------------------------------------------------------------

// Whether the current state draws something that can be a part of the ground or be painted on it
bool Interpreter::CanBeGround(const StaticRun& run) const {
    const bool water = run.onlyWater || (mTriState.water == WaterKind::Moving && !run.water.empty());
    return !water && !mTriState.per_triangle_input && (mRenderingState.depth_test_and_mask & 1) != 0 &&
           !AddsToPicture(mRdp->other_mode_l);
}

void Interpreter::KeepGround(StaticRun& run, const StaticMeshConstants& constants) {
    run.groundKept = gGrass.floorVersion;
    GroundMesh ground;
    ground.mesh = run.mesh;
    ground.constants = constants;
    FillWorldMatrix(run, ground.constants.world, ground.lo, ground.hi);
    constexpr float AROUND = 50.0f;
    if (ground.hi[1] < gGrass.lowest - AROUND || ground.lo[1] > gGrass.highest + AROUND) {
        return;
    }
    ground.layer = mTriState.use_alpha || (mRdp->other_mode_l & ZMODE_DEC) == ZMODE_DEC;
    mRapi->KeepGround(ground);

    // The light is the same everywhere outside. Shadows only fall on what the sun shines on.
    const bool better = constants.ambient[3] > 0.5f &&
                        (!mGroundLight.known || mGroundLight.constants.ambient[3] < 0.5f ||
                         (constants.sunShadows[1] > 0.0f && mGroundLight.constants.sunShadows[1] == 0.0f));
    if (!ground.layer && (better || !mGroundLight.known)) {
        mGroundLight.known = true;
        mGroundLight.constants = constants;
        const bool fog = mTriState.use_fog && !mTriState.use_blend_color && (mRsp->geometry_mode & G_FOG) != 0;
        mGroundLight.constants.fogParams[3] = fog ? 1.0f : 0.0f;
    }
}

void Interpreter::DrawGrass() {
    if (!gGrass.Grows() || !mMirror.scene || mFbActive || !mGroundLight.known || !mRapi->SupportsGrass()) {
        return;
    }
    GrassDraw draw;
    draw.ground = mGroundLight.constants;
    std::copy_n(mMirror.eye, 3, draw.eye);
    // As in FillStaticConstants, but for places in the world
    const GfxClipParameters clip = mRapi->GetClipParameters();
    const float aspect = AdjXForAspectRatio(1.0f);
    for (int i = 0; i < 4; i++) {
        const float* row = mMirror.viewProjection[i];
        draw.ground.clip[0][i] = row[0] * aspect;
        draw.ground.clip[1][i] = clip.invertY ? -row[1] : row[1];
        draw.ground.clip[2][i] = clip.z_is_from_0_to_1 ? (row[2] + row[3]) / 2.0f : row[2];
        draw.ground.clip[3][i] = row[3];
        draw.ground.fogZ[i] = row[2];
    }
    draw.ground.sunShadows[2] = draw.ground.sunShadows[3] = 0.0f;
    if (mPointLights == PointLights::On) {
        const float reach = GRASS_USUAL * gGrass.look.distance;
        const float lo[3] = { draw.eye[0] - reach, gGrass.lowest, draw.eye[2] - reach };
        const float hi[3] = { draw.eye[0] + reach, gGrass.highest, draw.eye[2] + reach };
        const uint32_t lights = PointLightsReaching(lo, hi, true);
        draw.ground.sunShadows[2] = (float)(lights & 0xFFFF);
        draw.ground.sunShadows[3] = (float)(lights >> 16);
    }
    Flush();
    ApplyViewportAndScissor();
    mRapi->DrawGrass(draw);
}

// A display list may load vertices, change the state and then draw triangles with them. If a static run skipped the
// load, it is made up for here, with the state of now instead of the state of then. That can be wrong for one frame, so
// the run is not kept on the GPU any more and loads its vertices itself from the next frame on.
void Interpreter::LoadSkippedVertices(uint64_t slots) {
    slots &= mSkippedVertices;
    for (size_t i = 0; slots != 0; i++, slots >>= 1) {
        if ((slots & 1) == 0) {
            continue;
        }
        GfxSpVertex(1, i, mSkippedSources[i]);
        auto it = mStaticRuns.find(mSkippedRuns[i]);
        if (it != mStaticRuns.end() && it->second.mesh != 0) {
            mRapi->DeleteStaticMesh(it->second.mesh);
            it->second.mesh = 0;
        }
    }
}

bool gfx_dl_otr_filepath_handler_custom(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    char* fileName = (char*)cmd->words.w1;
    F3DGfx* nDL = (F3DGfx*)PointerForPicture((const char*)fileName);

    if (C0(16, 1) == 0 && nDL != nullptr) {
        g_exec_stack.call(*cmd0, nDL);
    } else {
        if (nDL != nullptr) {
            (*cmd0) = nDL;
            g_exec_stack.branch(cmd);
            return true; // shortcut cmd increment
        } else {
            assert(0 && "???");
            // gfx_path.pop_back();
            // cmd = cmd_stack.top();
            // cmd_stack.pop();
        }
    }
    return false;
}

// The original F3D microcode doesn't seem to have this opcode. Glide handles it as part of moveword
bool gfx_modify_vtx_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    gfx->GfxSpModifyVertex(C0(1, 15), C0(16, 8), (uint32_t)cmd->words.w1);
    return false;
}

// F3D, F3DEX, and F3DEX2 do the same thing but F3DEX2 has its own opcode number
bool gfx_dl_handler_common(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    F3DGfx* subGFX = (F3DGfx*)gfx->SegAddr(cmd->words.w1);
    if (C0(16, 1) == 0) {
        // Push return address
        if (subGFX != nullptr) {
            g_exec_stack.call(*cmd0, subGFX);
        }
    } else {
        (*cmd0) = subGFX;
        g_exec_stack.branch(cmd);
        return true; // shortcut cmd increment
    }
    return false;
}

bool gfx_dl_otr_hash_handler_custom(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    if (C0(16, 1) == 0) {
        // Push return address
        (*cmd0)++;

        uint64_t hash = ((uint64_t)(*cmd0)->words.w0 << 32) + (*cmd0)->words.w1;

        F3DGfx* gfx = (F3DGfx*)PointerForPicture(hash);

        if (gfx != 0) {
            g_exec_stack.call(cmd, gfx);
        }
    } else {
        Interpreter* gfx = mInstance.lock().get();
        assert(0 && "????");
        (*cmd0) = (F3DGfx*)gfx->SegAddr((*cmd0)->words.w1);
        return true;
    }
    return false;
}
bool gfx_dl_index_handler(F3DGfx** cmd0) {
    // Compute seg addr by converting an index value to a offset value
    // handling 32 vs 64 bit size differences for Gfx
    // adding 1 to trigger the segaddr flow
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = (*cmd0);
    uint8_t segNum = (uint8_t)(cmd->words.w1 >> 24);
    uint32_t index = (uint32_t)(cmd->words.w1 & 0x00FFFFFF);
    uintptr_t segAddr = (segNum << 24) | (index * sizeof(F3DGfx)) + 1;

    F3DGfx* subGFX = (F3DGfx*)gfx->SegAddr(segAddr);
    if (C0(16, 1) == 0) {
        // Push return address
        if (subGFX != nullptr) {
            g_exec_stack.call((*cmd0), subGFX);
        }
    } else {
        (*cmd0) = subGFX;
        g_exec_stack.branch(cmd);
        return true; // shortcut cmd increment
    }
    return false;
}

// TODO handle special OTR opcodes later...
bool gfx_pushcd_handler_custom(F3DGfx** cmd0) {
    gfx_push_current_dir((char*)(*cmd0)->words.w1);
    return false;
}

// TODO handle special OTR opcodes later...
bool gfx_branch_z_otr_handler_f3dex2(F3DGfx** cmd0) {
    // Push return address
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = (*cmd0);

    uint8_t vbidx = (uint8_t)((*cmd0)->words.w0 & 0x00000FFF);
    uint32_t zval = (uint32_t)((*cmd0)->words.w1);

    (*cmd0)++;

    gfx->LoadSkippedVertices(1ull << vbidx);
    if (gfx->mRsp->loaded_vertices[vbidx].z <= zval ||
        (gfx->mRsp->extra_geometry_mode & G_EX_ALWAYS_EXECUTE_BRANCH) != 0) {
        uint64_t hash = ((uint64_t)(*cmd0)->words.w0 << 32) + (*cmd0)->words.w1;

        F3DGfx* gfx = (F3DGfx*)PointerForPicture(hash);

        if (gfx != 0) {
            (*cmd0) = gfx;
            g_exec_stack.branch(cmd);
            return true; // shortcut cmd increment
        }
    }
    return false;
}

// F3D, F3DEX, and F3DEX2 do the same thing but F3DEX2 has its own opcode number
bool gfx_end_dl_handler_common(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    gfx->mMarkerOn = false;
    g_exec_stack.ret();
    return true;
}

bool gfx_set_prim_depth_handler_rdp(F3DGfx** cmd) {
    Interpreter* gfx = mInstance.lock().get();
    uint32_t w1 = (*cmd)->words.w1;
    gfx->mRdp->prim_depth = (uint16_t)((w1 >> 16) & 0x7FFF); // Mask to 15 bits
    return false;
}

// Only on F3DEX2
bool gfx_geometry_mode_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpGeometryMode(~C0(0, 24), (uint32_t)cmd->words.w1);
    return false;
}

// Only on F3DEX and older
bool gfx_set_geometry_mode_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpGeometryMode(0, (uint32_t)cmd->words.w1);
    return false;
}

// Only on F3DEX and older
bool gfx_clear_geometry_mode_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpGeometryMode((uint32_t)cmd->words.w1, 0);
    return false;
}

bool gfx_tri1_otr_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();

    F3DGfx* cmd = *cmd0;
    uint8_t v00 = (uint8_t)(cmd->words.w0 & 0x0000FFFF);
    uint8_t v01 = (uint8_t)(cmd->words.w1 >> 16);
    uint8_t v02 = (uint8_t)(cmd->words.w1 & 0x0000FFFF);
    gfx->GfxSpTri1(v00, v01, v02, false);

    return false;
}

bool gfx_tri1_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = sHotInstance;
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTri1(C0(16, 8) / 2, C0(8, 8) / 2, C0(0, 8) / 2, false);

    return false;
}

bool gfx_tri1_handler_f3dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTri1(C1(17, 7), C1(9, 7), C1(1, 7), false);

    return false;
}

bool gfx_tri1_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTri1(C1(16, 8) / 10, C1(8, 8) / 10, C1(0, 8) / 10, false);

    return false;
}

// F3DEX, and F3DEX2 share a tri2 function, however F3DEX has a different quad function.
bool gfx_tri2_handler_f3dex(F3DGfx** cmd0) {
    Interpreter* gfx = sHotInstance;
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTri1(C0(17, 7), C0(9, 7), C0(1, 7), false);
    gfx->GfxSpTri1(C1(17, 7), C1(9, 7), C1(1, 7), false);
    return false;
}

bool gfx_quad_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTri1(C0(16, 8) / 2, C0(8, 8) / 2, C0(0, 8) / 2, false);
    gfx->GfxSpTri1(C1(16, 8) / 2, C1(8, 8) / 2, C1(0, 8) / 2, false);
    return false;
}

bool gfx_quad_handler_f3dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpTri1(C1(16, 8) / 2, C1(8, 8) / 2, C1(0, 8) / 2, false);
    gfx->GfxSpTri1(C1(16, 8) / 2, C1(0, 8) / 2, C1(24, 8) / 2, false);
    return false;
}

bool gfx_othermode_l_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpSetOtherMode(31 - C0(8, 8) - C0(0, 8), C0(0, 8) + 1, cmd->words.w1);

    return false;
}

bool gfx_othermode_l_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpSetOtherMode(C0(8, 8), C0(0, 8), cmd->words.w1);

    return false;
}

bool gfx_othermode_h_handler_f3dex2(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpSetOtherMode(63 - C0(8, 8) - C0(0, 8), C0(0, 8) + 1, (uint64_t)cmd->words.w1 << 32);

    return false;
}

// Only on F3DEX and older
bool gfx_set_geometry_mode_handler_f3dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpGeometryMode(0, (uint32_t)cmd->words.w1);
    return false;
}

// Only on F3DEX and older
bool gfx_clear_geometry_mode_handler_f3dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpGeometryMode((uint32_t)cmd->words.w1, 0);
    return false;
}

bool gfx_othermode_h_handler_f3d(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxSpSetOtherMode(C0(8, 8) + 32, C0(0, 8), (uint64_t)cmd->words.w1 << 32);

    return false;
}

// A resolved address still in the N64 segmented range (<= 0x0FFFFFFF) usually means SegAddr
// failed to resolve it (segment not set up). Keep it only if it belongs to a loaded module,
// where it's a real low pointer (e.g. a static TLUT) rather than an unresolved segment addr.
static bool IsValidResolvedAddress(uintptr_t addr) {
    if (addr > 0x0FFFFFFF) {
        return true;
    }

    // Still in the N64 segmented range, but might be a false positive (a real low pointer).
#ifdef _WIN32
    // For Windows, check whether the address belongs to a dll.
    HMODULE module = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCSTR>(addr), &module) != 0;
#else
    // For non-Windows platforms, check whether the address belongs to a loaded object.
    Dl_info info;
    return dladdr(reinterpret_cast<void*>(addr), &info) != 0;
#endif
}

bool gfx_set_timg_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    uintptr_t i = (uintptr_t)gfx->SegAddr(cmd->words.w1);

    char* imgData = (char*)i;
    uint32_t texFlags = 0;
    RawTexMetadata rawTexMetdata = {};
    // Default scale factors to 1 for raw N64 textures. OTR textures set these
    // from the resource, but raw textures would leave them at 0.
    rawTexMetdata.h_byte_scale = 1;
    rawTexMetdata.v_pixel_scale = 1;

    if ((i & 1) != 1) {
        if (gfx_check_image_signature(imgData) == 1) {
            std::shared_ptr<Fast::Texture> tex =
                std::static_pointer_cast<Fast::Texture>(gfx->ResolveResourceCached(imgData));

            if (tex == nullptr) {
                (*cmd0)++;
                return false;
            }

            i = (uintptr_t) reinterpret_cast<char*>(tex->ImageData);
            texFlags = tex->Flags;
            rawTexMetdata.width = tex->Width;
            rawTexMetdata.height = tex->Height;
            rawTexMetdata.h_byte_scale = tex->HByteScale;
            rawTexMetdata.v_pixel_scale = tex->VPixelScale;
            rawTexMetdata.type = tex->Type;
            rawTexMetdata.resource = tex;
        }
    }

    if (!IsValidResolvedAddress(i)) {
        return false;
    }

    gfx->GfxDpSetTextureImage(C0(21, 3), C0(19, 2), C0(0, 12) + 1, imgData, texFlags, rawTexMetdata, (void*)i);

    return false;
}

bool gfx_set_timg_otr_hash_handler_custom(F3DGfx** cmd0) {
    uintptr_t addr = (*cmd0)->words.w1;
    (*cmd0)++;
    uint64_t hash = ((uint64_t)(*cmd0)->words.w0 << 32) + (uint64_t)(*cmd0)->words.w1;

    const char* fileName =
        Ship::Context::GetRawInstance()->GetResourceManager()->GetArchiveManager()->HashToCString(hash);
    uint32_t texFlags = 0;
    RawTexMetadata rawTexMetadata = {};

    if (fileName == nullptr) {
        (*cmd0)++;
        return false;
    }

    std::shared_ptr<Fast::Texture> texture = std::static_pointer_cast<Fast::Texture>(LoadForPicture(fileName));
    if (texture != nullptr) {
        texFlags = texture->Flags;
        rawTexMetadata.width = texture->Width;
        rawTexMetadata.height = texture->Height;
        rawTexMetadata.h_byte_scale = texture->HByteScale;
        rawTexMetadata.v_pixel_scale = texture->VPixelScale;
        rawTexMetadata.type = texture->Type;
        rawTexMetadata.resource = texture;

        // OTRTODO: We have disabled caching for now to fix a texture corruption issue with HD texture
        // support. In doing so, there is a potential performance hit since we are not caching lookups. We
        // need to do proper profiling to see whether or not it is worth it to keep the caching system.

        char* tex = reinterpret_cast<char*>(texture->ImageData);

        if (tex != nullptr) {
            (*cmd0)--;
            uintptr_t oldData = (*cmd0)->words.w1;
            // TODO: wtf??
            (*cmd0)->words.w1 = (uintptr_t)tex;

            // if (ourHash != (uint64_t)-1) {
            //     auto res = ResourceLoad(ourHash);
            // }

            (*cmd0)++;
        }

        (*cmd0)--;
        F3DGfx* cmd = (*cmd0);
        uint32_t fmt = C0(21, 3);
        uint32_t size = C0(19, 2);
        uint32_t width = C0(0, 12) + 1;

        if (tex != NULL) {
            Interpreter* gfx = mInstance.lock().get();
            gfx->GfxDpSetTextureImage(fmt, size, width, fileName, texFlags, rawTexMetadata, tex);
        }
    } else {
        SPDLOG_ERROR("G_SETTIMG_OTR_HASH: Texture is null");
    }

    (*cmd0)++;
    return false;
}

bool gfx_set_timg_otr_filepath_handler_custom(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    const char* fileName = (char*)cmd->words.w1;

    uint32_t texFlags = 0;
    RawTexMetadata rawTexMetadata = {};

    std::shared_ptr<Fast::Texture> texture = std::static_pointer_cast<Fast::Texture>(LoadForPicture(fileName));
    if (texture != nullptr) {
        Interpreter* gfx = mInstance.lock().get();
        texFlags = texture->Flags;
        rawTexMetadata.width = texture->Width;
        rawTexMetadata.height = texture->Height;
        rawTexMetadata.h_byte_scale = texture->HByteScale;
        rawTexMetadata.v_pixel_scale = texture->VPixelScale;
        rawTexMetadata.type = texture->Type;
        rawTexMetadata.resource = texture;

        uint32_t fmt = C0(21, 3);
        uint32_t size = C0(19, 2);
        uint32_t width = C0(0, 12) + 1;

        gfx->GfxDpSetTextureImage(fmt, size, width, fileName, texFlags, rawTexMetadata,
                                  reinterpret_cast<char*>(texture->ImageData));
    } else {
        static std::unordered_set<std::string> sReportedNullTextures;
        if (sReportedNullTextures.insert(fileName).second) {
            SPDLOG_ERROR("G_SETTIMG_OTR_FILEPATH: Texture is null ({})", fileName);
        }
    }
    return false;
}

bool gfx_set_fb_handler_custom(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    Interpreter* gfx = mInstance.lock().get();
    gfx->Flush();

    if (cmd->words.w1) {
        gfx->SetFrameBuffer((int32_t)cmd->words.w1, 1.0f);
        gfx->mActiveFrameBuffer = gfx->mFrameBuffers.find((int32_t)cmd->words.w1);
        gfx->mFbActive = true;
    } else {
        gfx->ResetFrameBuffer();
        gfx->mFbActive = false;
        gfx->mActiveFrameBuffer = gfx->mFrameBuffers.end();
    }
    return false;
}

bool gfx_reset_fb_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    gfx->Flush();
    gfx->mFbActive = false;
    gfx->mActiveFrameBuffer = gfx->mFrameBuffers.end();
    gfx->mRapi->StartDrawToFramebuffer(gfx->mRendersToFb ? gfx->mGameFb : 0,
                                       (float)gfx->mCurDimensions.height / gfx->mNativeDimensions.height);
    // Force viewport and scissor to reapply against the main framebuffer, in case a previous smaller
    // framebuffer truncated the values
    gfx->mRdp->viewport_or_scissor_changed = true;
    gfx->mRenderingState.viewport = {};
    gfx->mRenderingState.scissor = {};
    return false;
}

bool gfx_copy_fb_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    bool* hasCopiedPtr = (bool*)cmd->words.w1;

    gfx->Flush();
    gfx->CopyFrameBuffer(C0(11, 11), C0(0, 11), (bool)C0(22, 1), hasCopiedPtr);
    return false;
}

bool gfx_floor_fog_handler_custom(F3DGfx** cmd0) {
    mInstance.lock()->DrawFloorFog((*cmd0)->words.w1);
    return false;
}

bool gfx_ice_mirror_handler_custom(F3DGfx** cmd0) {
    if ((*cmd0)->words.w1 == ICE_MIRROR_START) {
        mInstance.lock()->StartIceMirror();
    } else if ((*cmd0)->words.w1 == ICE_MIRROR_WATER) {
        mInstance.lock()->LayWater();
    } else if ((*cmd0)->words.w1 == ICE_MIRROR_DROPS) {
        mInstance.lock()->DrawWaterDrops();
    } else if ((*cmd0)->words.w1 == ICE_MIRROR_GRASS) {
        mInstance.lock()->DrawGrass();
    } else {
        mInstance.lock()->LayIceMirror();
    }
    return false;
}

bool gfx_read_fb_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    int32_t width, height;
    [[maybe_unused]] int32_t ulx, uly;
    uint16_t* rgba16Buffer = (uint16_t*)cmd->words.w1;
    int fbId = C0(0, 8);
    bool bswap = C0(8, 1);
    ++(*cmd0);
    cmd = *cmd0;
    // Specifying the upper left origin value is unused and unsupported at the renderer level
    ulx = C0(0, 16);
    uly = C0(16, 16);
    width = C1(0, 16);
    height = C1(16, 16);

    gfx->Flush();
    gfx->mRapi->ReadFramebufferToCPU(fbId, width, height, rgba16Buffer);

#ifndef IS_BIGENDIAN
    // byteswap the output to BE
    if (bswap) {
        for (size_t i = 0; i < (size_t)width * height; i++) {
            rgba16Buffer[i] = BE16SWAP(rgba16Buffer[i]);
        }
    }
#endif

    return false;
}

bool gfx_register_blended_texture_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    // Flush incase we are replacing a previous blended texture that hasn't been finialized to the GPU
    gfx->Flush();

    char* timg = (char*)cmd->words.w1;

    ++(*cmd0);
    cmd = *cmd0;

    uint8_t* mask = (uint8_t*)cmd->words.w0;
    uint8_t* replacementTex = (uint8_t*)cmd->words.w1;

    if (!gfx_check_image_signature(timg)) {
        SPDLOG_ERROR(
            "OTR_G_REGBLENDEDTEX: Texture is not a valid OTR resource name, unable to register blended texture");
        return false;
    }

    // With no mask, we should clear the blended texture
    if (mask == nullptr) {
        gfx->UnregisterBlendedTexture(timg);
    } else {
        gfx->RegisterBlendedTexture(timg, mask, replacementTex);
    }

    return false;
}

bool gfx_set_timg_fb_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->Flush();
    gfx->mRapi->SelectTextureFb((uint32_t)cmd->words.w1);
    gfx->mRdp->textures_changed[0] = false;
    gfx->mRdp->textures_changed[1] = false;
    return false;
}

bool gfx_set_grayscale_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->mRdp->grayscale = cmd->words.w1;
    return false;
}

bool gfx_load_block_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpLoadBlock(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
    return false;
}

bool gfx_load_block_wide_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    uint32_t tile = cmd->words.w0 & 0x7;
    uint32_t lrs = cmd->words.w1;

    (*cmd0)++;
    cmd = *cmd0;

    uint32_t uls = (cmd->words.w0 >> 16) & 0xFFFF;
    uint32_t ult = (cmd->words.w0 >> 0) & 0xFFFF;
    uint32_t dxt = (cmd->words.w1 >> 0) & 0xFFF;

    gfx->GfxDpLoadBlock(tile, uls, ult, lrs, dxt);
    return false;
}

bool gfx_load_tile_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpLoadTile(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
    return false;
}

bool gfx_set_tile_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetTile(C0(21, 3), C0(19, 2), C0(9, 9), C0(0, 9), C1(24, 3), C1(20, 4), C1(18, 2), C1(14, 4), C1(10, 4),
                      C1(8, 2), C1(4, 4), C1(0, 4));
    return false;
}

bool gfx_set_tile_size_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetTileSize(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
    return false;
}

bool gfx_set_tile_size_interp_handler_rdp(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    Interpreter* gfx = mInstance.lock().get();

    if (gfx->mInterpolationIndex == gfx->mInterpolationIndexTarget) {
        int tile = C1(24, 3);
        gfx->GfxDpSetTileSize(C1(24, 3), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
        ++(*cmd0);
        memcpy(&gfx->mRdp->texture_tile[tile].uls, &(*cmd0)->words.w0, sizeof(float));
        memcpy(&gfx->mRdp->texture_tile[tile].ult, &(*cmd0)->words.w1, sizeof(float));
        ++(*cmd0);
        memcpy(&gfx->mRdp->texture_tile[tile].lrs, &(*cmd0)->words.w0, sizeof(float));
        memcpy(&gfx->mRdp->texture_tile[tile].lrt, &(*cmd0)->words.w1, sizeof(float));
        gfx->mRdp->texture_tile[tile].moves = true;
    } else {
        ++(*cmd0);
        ++(*cmd0);
    }

    return false;
}

bool gfx_set_tile_size_lerp_handler_rdp(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    Interpreter* gfx = mInstance.lock().get();

    int tile = C1(24, 3);
    float coords[8];
    for (int i = 0; i < 8; i += 2) {
        ++(*cmd0);
        memcpy(&coords[i], &(*cmd0)->words.w0, sizeof(float));
        memcpy(&coords[i + 1], &(*cmd0)->words.w1, sizeof(float));
    }

    float t = gfx->mInterpolationT;
    gfx->mRdp->texture_tile[tile].uls = coords[0] + t * (coords[4] - coords[0]);
    gfx->mRdp->texture_tile[tile].ult = coords[1] + t * (coords[5] - coords[1]);
    gfx->mRdp->texture_tile[tile].lrs = coords[2] + t * (coords[6] - coords[2]);
    gfx->mRdp->texture_tile[tile].lrt = coords[3] + t * (coords[7] - coords[3]);
    gfx->mRdp->texture_tile[tile].steps = coords[4] - coords[0];
    gfx->mRdp->texture_tile[tile].stept = coords[5] - coords[1];
    gfx->mRdp->texture_tile[tile].moves = coords[0] != coords[4] || coords[1] != coords[5];
    gfx->mRdp->textures_changed[0] = true;
    gfx->mRdp->textures_changed[1] = true;

    return false;
}

bool gfx_set_interpolation_index_target(F3DGfx** cmd0) {
    F3DGfx* cmd = *cmd0;
    Interpreter* gfx = mInstance.lock().get();

    gfx->mInterpolationIndexTarget = cmd->words.w1;
    return false;
}

bool gfx_load_tlut_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpLoadTlut(C1(24, 3), C1(14, 10));
    return false;
}

bool gfx_set_env_color_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetEnvColor(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
    return false;
}

bool gfx_set_prim_color_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetPrimColor(C0(8, 8), C0(0, 8), C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
    return false;
}

bool gfx_set_fog_color_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetFogColor(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
    return false;
}

// CENTER/SCALE and K4/K5 are wired as combiner inputs, so the standard (A-B)*C+D
// shader path covers their common uses. TODO: chroma-key width/threshold
// gating from G_SETKEYR/GB (wR/wG/wB ignored) and the YUV->RGB matrix K0..K3
// applied during texture sampling.
// G_SETKEYR: w1 = [wR:12 | cR:8 | sR:8]
bool gfx_set_key_r_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->mRdp->key_center.r = C1(8, 8);
    gfx->mRdp->key_scale.r = C1(0, 8);
    return false;
}

// G_SETKEYGB: w0 = [op:8 | wG:12 | _:4 | wB:12], w1 = [cG:8 | sG:8 | cB:8 | sB:8]
bool gfx_set_key_gb_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->mRdp->key_center.g = C1(24, 8);
    gfx->mRdp->key_scale.g = C1(16, 8);
    gfx->mRdp->key_center.b = C1(8, 8);
    gfx->mRdp->key_scale.b = C1(0, 8);
    return false;
}

// G_SETCONVERT: w0 = [op:8 | k0:9 | k1:9 | k2_hi:4], w1 = [k2_lo:5 | k3:9 | k4:9 | k5:9]
// K0..K5 are signed 9-bit values; sign-extend after decoding.
bool gfx_set_convert_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->mRdp->convert_k[0] = sign_extend_9(C0(13, 9));
    gfx->mRdp->convert_k[1] = sign_extend_9(C0(4, 9));
    // k2 is split across w0 and w1
    gfx->mRdp->convert_k[2] = sign_extend_9((C0(0, 4) << 5) | C1(27, 5));
    gfx->mRdp->convert_k[3] = sign_extend_9(C1(18, 9));
    gfx->mRdp->convert_k[4] = sign_extend_9(C1(9, 9));
    gfx->mRdp->convert_k[5] = sign_extend_9(C1(0, 9));
    return false;
}

bool gfx_set_blend_color_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetBlendColor(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
    return false;
}

bool gfx_set_fill_color_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetFillColor((uint32_t)cmd->words.w1);
    return false;
}

bool gfx_set_intensity_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetGrayscaleColor(C1(24, 8), C1(16, 8), C1(8, 8), C1(0, 8));
    return false;
}

bool gfx_set_combine_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;

    gfx->GfxDpSetCombineMode(
        color_comb(C0(20, 4), C1(28, 4), C0(15, 5), C1(15, 3)), alpha_comb(C0(12, 3), C1(12, 3), C0(9, 3), C1(9, 3)),
        color_comb(C0(5, 4), C1(24, 4), C0(0, 5), C1(6, 3)), alpha_comb(C1(21, 3), C1(3, 3), C1(18, 3), C1(0, 3)));
    return false;
}

bool gfx_tex_rect_and_flip_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    int8_t opcode = (int8_t)(cmd->words.w0 >> 24);
    int32_t lrx, lry, tile, ulx, uly;
    uint32_t uls, ult, dsdx, dtdy;

    lrx = C0(12, 12);
    lry = C0(0, 12);
    tile = C1(24, 3);
    ulx = C1(12, 12);
    uly = C1(0, 12);
    // TODO make sure I don't need to increment cmd0
    ++(*cmd0);
    cmd = *cmd0;
    uls = C1(16, 16);
    ult = C1(0, 16);
    ++(*cmd0);
    cmd = *cmd0;
    dsdx = C1(16, 16);
    dtdy = C1(0, 16);

    gfx->GfxDpTextureRectangle(ulx, uly, lrx, lry, tile, uls, ult, dsdx, dtdy, opcode == RDP_G_TEXRECTFLIP);
    return false;
}

bool gfx_tex_rect_wide_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    int8_t opcode = (int8_t)(cmd->words.w0 >> 24);
    int32_t lrx, lry, tile, ulx, uly;
    uint32_t uls, ult, dsdx, dtdy;

    lrx = static_cast<int32_t>((C0(0, 24) << 8)) >> 8;
    lry = static_cast<int32_t>((C1(0, 24) << 8)) >> 8;
    tile = C1(24, 3);
    ++(*cmd0);
    cmd = *cmd0;
    ulx = static_cast<int32_t>((C0(0, 24) << 8)) >> 8;
    uly = static_cast<int32_t>((C1(0, 24) << 8)) >> 8;
    ++(*cmd0);
    cmd = *cmd0;
    uls = C0(16, 16);
    ult = C0(0, 16);
    dsdx = C1(16, 16);
    dtdy = C1(0, 16);
    gfx->GfxDpTextureRectangle(ulx, uly, lrx, lry, tile, uls, ult, dsdx, dtdy, opcode == RDP_G_TEXRECTFLIP);
    return false;
}

bool gfx_image_rect_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *cmd0;
    int16_t tile, iw, ih;
    int16_t x0, y0, s0, t0;
    int16_t x1, y1, s1, t1;
    tile = C0(0, 3);
    iw = C1(16, 16);
    ih = C1(0, 16);
    cmd = ++(*cmd0);
    x0 = C0(16, 16);
    y0 = C0(0, 16);
    s0 = C1(16, 16);
    t0 = C1(0, 16);
    cmd = ++(*cmd0);
    x1 = C0(16, 16);
    y1 = C0(0, 16);
    s1 = C1(16, 16);
    t1 = C1(0, 16);
    gfx->GfxDpImageRectangle(tile, iw, ih, x0, y0, s0, t0, x1, y1, s1, t1);

    return false;
}

bool gfx_fill_rect_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->GfxDpFillRectangle(C1(12, 12), C1(0, 12), C0(12, 12), C0(0, 12));
    return false;
}

bool gfx_fill_wide_rect_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);
    int32_t lrx, lry, ulx, uly;

    lrx = (int32_t)(C0(0, 24) << 8) >> 8;
    lry = (int32_t)(C1(0, 24) << 8) >> 8;
    cmd = ++(*cmd0);
    ulx = (int32_t)(C0(0, 24) << 8) >> 8;
    uly = (int32_t)(C1(0, 24) << 8) >> 8;
    gfx->GfxDpFillRectangle(ulx, uly, lrx, lry);

    return false;
}

bool gfx_SetScissor_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->GfxDpSetScissor(C1(24, 2), C0(12, 12), C0(0, 12), C1(12, 12), C1(0, 12));
    return false;
}

bool gfx_set_z_img_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->GfxDpSetZImage(gfx->SegAddr(cmd->words.w1));
    return false;
}

bool gfx_set_c_img_handler_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->GfxDpSetColorImage(C0(21, 3), C0(19, 2), C0(0, 11), gfx->SegAddr(cmd->words.w1));
    return false;
}

bool gfx_rdp_set_other_mode_rdp(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->GfxDpSetOtherMode(C0(0, 24), (uint32_t)cmd->words.w1);
    return false;
}

bool gfx_bg_copy_handler_s2dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    if (!gfx->mMarkerOn) {
        gfx->Gfxs2dexBgCopy((F3DuObjBg*)cmd->words.w1); // not gfx->SegAddr here it seems
    }
    return false;
}

bool gfx_bg_1cyc_handler_s2dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->Gfxs2dexBg1cyc((F3DuObjBg*)cmd->words.w1);
    return false;
}

bool gfx_obj_rectangle_handler_s2dex(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    if (!gfx->mMarkerOn) {
        gfx->Gfxs2dexRecyCopy((F3DuObjSprite*)cmd->words.w1); // not gfx->SegAddr here it seems
    }
    return false;
}

bool gfx_extra_geometry_mode_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);

    gfx->GfxSpExtraGeometryMode(~C0(0, 24), (uint32_t)cmd->words.w1);
    return false;
}

// SOH [Unbound] OTR_G_FOGF: fog factor as two floats (w1 points at { mul, offset }). Same math as G_MW_FOG
// (fog = ndcZ * mul + offset, 0..255) without the s16 packing, which capped where fog could start.
bool gfx_fog_factor_float_handler_custom(F3DGfx** cmd0) {
    Interpreter* gfx = mInstance.lock().get();
    F3DGfx* cmd = *(cmd0);
    const float* f = (const float*)gfx->SegAddr(cmd->words.w1);

    if (f != nullptr) {
        gfx->mRsp->fog_mul = f[0];
        gfx->mRsp->fog_offset = f[1];
    }
    return false;
}

bool gfx_stubbed_command_handler(F3DGfx** cmd0) {
    return false;
}

bool gfx_spnoop_command_handler_f3dex2(F3DGfx** cmd0) {
    return false;
}

class UcodeHandler {
  public:
    inline constexpr UcodeHandler(
        std::initializer_list<std::pair<int8_t, std::pair<const char*, GfxOpcodeHandlerFunc>>> initializer) {
        std::fill(std::begin(mHandlers), std::end(mHandlers),
                  std::pair<const char*, GfxOpcodeHandlerFunc>(nullptr, nullptr));

        for (const auto& [opcode, handler] : initializer) {
            mHandlers[static_cast<uint8_t>(opcode)] = handler;
        }
    }

    inline bool contains(int8_t opcode) const {
        return mHandlers[static_cast<uint8_t>(opcode)].first != nullptr;
    }

    inline std::pair<const char*, GfxOpcodeHandlerFunc> at(int8_t opcode) const {
        return mHandlers[static_cast<uint8_t>(opcode)];
    }

  private:
    std::pair<const char*, GfxOpcodeHandlerFunc> mHandlers[std::numeric_limits<uint8_t>::max() + 1];
};

static constexpr UcodeHandler rdpHandlers = {
    { RDP_G_SETTARGETINTERPINDEX,
      { "G_SETTARGETINTERPINDEX", gfx_set_interpolation_index_target } }, // G_SETTARGETINTERPINDEX
    { RDP_G_SETTILESIZE_INTERP,
      { "G_SETTILESIZE_INTERP", gfx_set_tile_size_interp_handler_rdp } },                     // G_SETTILESIZE_INTERP
    { RDP_G_SETTILESIZE_LERP, { "G_SETTILESIZE_LERP", gfx_set_tile_size_lerp_handler_rdp } }, // G_SETTILESIZE_LERP
    { RDP_G_TEXRECT, { "G_TEXRECT", gfx_tex_rect_and_flip_handler_rdp } },                    // G_TEXRECT (-28)
    { RDP_G_TEXRECTFLIP, { "G_TEXRECTFLIP", gfx_tex_rect_and_flip_handler_rdp } },            // G_TEXRECTFLIP (-27)
    { RDP_G_RDPLOADSYNC, { "mRdpLOADSYNC", gfx_stubbed_command_handler } },                   // mRdpLOADSYNC (-26)
    { RDP_G_RDPPIPESYNC, { "mRdpPIPESYNC", gfx_stubbed_command_handler } },                   // mRdpPIPESYNC (-25)
    { RDP_G_RDPTILESYNC, { "mRdpTILESYNC", gfx_stubbed_command_handler } },                   // mRdpPIPESYNC (-24)
    { RDP_G_RDPFULLSYNC, { "mRdpFULLSYNC", gfx_stubbed_command_handler } },                   // mRdpFULLSYNC (-23)
    { RDP_G_SETKEYGB, { "G_SETKEYGB", gfx_set_key_gb_handler_rdp } },                         // G_SETKEYGB (-22)
    { RDP_G_SETKEYR, { "G_SETKEYR", gfx_set_key_r_handler_rdp } },                            // G_SETKEYR (-21)
    { RDP_G_SETCONVERT, { "G_SETCONVERT", gfx_set_convert_handler_rdp } },                    // G_SETCONVERT (-20)
    { RDP_G_SETSCISSOR, { "G_SETSCISSOR", gfx_SetScissor_handler_rdp } },                     // G_SETSCISSOR (-19)
    { RDP_G_SETPRIMDEPTH, { "G_SETPRIMDEPTH", gfx_set_prim_depth_handler_rdp } },             // G_SETPRIMDEPTH (-18)
    { RDP_G_RDPSETOTHERMODE, { "mRdpSETOTHERMODE", gfx_rdp_set_other_mode_rdp } },            // mRdpSETOTHERMODE (-17)
    { RDP_G_LOADTLUT, { "G_LOADTLUT", gfx_load_tlut_handler_rdp } },                          // G_LOADTLUT (-16)
    { RDP_G_SETTILESIZE, { "G_SETTILESIZE", gfx_set_tile_size_handler_rdp } },                // G_SETTILESIZE (-14)
    { RDP_G_LOADBLOCK, { "G_LOADBLOCK", gfx_load_block_handler_rdp } },                       // G_LOADBLOCK (-13)
    { RDP_G_LOADTILE, { "G_LOADTILE", gfx_load_tile_handler_rdp } },                          // G_LOADTILE (-12)
    { RDP_G_SETTILE, { "G_SETTILE", gfx_set_tile_handler_rdp } },                             // G_SETTILE (-11)
    { RDP_G_FILLRECT, { "G_FILLRECT", gfx_fill_rect_handler_rdp } },                          // G_FILLRECT (-10)
    { RDP_G_SETFILLCOLOR, { "G_SETFILLCOLOR", gfx_set_fill_color_handler_rdp } },             // G_SETFILLCOLOR (-9)
    { RDP_G_SETFOGCOLOR, { "G_SETFOGCOLOR", gfx_set_fog_color_handler_rdp } },                // G_SETFOGCOLOR (-8)
    { RDP_G_SETBLENDCOLOR, { "G_SETBLENDCOLOR", gfx_set_blend_color_handler_rdp } },          // G_SETBLENDCOLOR (-7)
    { RDP_G_SETPRIMCOLOR, { "G_SETPRIMCOLOR", gfx_set_prim_color_handler_rdp } },             // G_SETPRIMCOLOR (-6)
    { RDP_G_SETENVCOLOR, { "G_SETENVCOLOR", gfx_set_env_color_handler_rdp } },                // G_SETENVCOLOR (-5)
    { RDP_G_SETCOMBINE, { "G_SETCOMBINE", gfx_set_combine_handler_rdp } },                    // G_SETCOMBINE (-4)
    { RDP_G_SETTIMG, { "G_SETTIMG", gfx_set_timg_handler_rdp } },                             // G_SETTIMG (-3)
    { RDP_G_SETZIMG, { "G_SETZIMG", gfx_set_z_img_handler_rdp } },                            // G_SETZIMG (-2)
    { RDP_G_SETCIMG, { "G_SETCIMG", gfx_set_c_img_handler_rdp } },                            // G_SETCIMG (-1)
};

static constexpr UcodeHandler otrHandlers = {
    { OTR_G_SETTIMG_OTR_HASH,
      { "G_SETTIMG_OTR_HASH", gfx_set_timg_otr_hash_handler_custom } },       // G_SETTIMG_OTR_HASH (0x20)
    { OTR_G_SETFB, { "G_SETFB", gfx_set_fb_handler_custom } },                // G_SETFB (0x21)
    { OTR_G_RESETFB, { "G_RESETFB", gfx_reset_fb_handler_custom } },          // G_RESETFB (0x22)
    { OTR_G_SETTIMG_FB, { "G_SETTIMG_FB", gfx_set_timg_fb_handler_custom } }, // G_SETTIMG_FB (0x23)
    { OTR_G_VTX_OTR_FILEPATH,
      { "G_VTX_OTR_FILEPATH", gfx_vtx_otr_filepath_handler_custom } }, // G_VTX_OTR_FILEPATH (0x24)
    { OTR_G_SETTIMG_OTR_FILEPATH,
      { "G_SETTIMG_OTR_FILEPATH", gfx_set_timg_otr_filepath_handler_custom } }, // G_SETTIMG_OTR_FILEPATH (0x25)
    { OTR_G_TRI1_OTR, { "G_TRI1_OTR", gfx_tri1_otr_handler_f3dex2 } },          // G_TRI1_OTR (0x26)
    { OTR_G_DL_OTR_FILEPATH, { "G_DL_OTR_FILEPATH", gfx_dl_otr_filepath_handler_custom } }, // G_DL_OTR_FILEPATH (0x27)
    { OTR_G_PUSHCD, { "G_PUSHCD", gfx_pushcd_handler_custom } },                            // G_PUSHCD (0x28)
    { OTR_G_MTX_OTR_FILEPATH,
      { "G_MTX_OTR_FILEPATH", gfx_mtx_otr_filepath_handler_custom } },          // G_MTX_OTR_FILEPATH (0x29)
    { OTR_G_DL_OTR_HASH, { "G_DL_OTR_HASH", gfx_dl_otr_hash_handler_custom } }, // G_DL_OTR_HASH (0x31)
    { OTR_G_VTX_OTR_HASH, { "G_VTX_OTR_HASH", gfx_vtx_hash_handler_custom } },  // G_VTX_OTR_HASH (0x32)
    { OTR_G_MARKER, { "G_MARKER", gfx_marker_handler_otr } },                   // G_MARKER (0X33)
    { OTR_G_INVALTEXCACHE, { "G_INVALTEXCACHE", gfx_invalidate_tex_cache_handler_f3dex2 } }, // G_INVALTEXCACHE (0X34)
    { OTR_G_BRANCH_Z_OTR, { "G_BRANCH_Z_OTR", gfx_branch_z_otr_handler_f3dex2 } },           // G_BRANCH_Z_OTR (0x35)
    { OTR_G_MTX_OTR, { "G_MTX_OTR", gfx_mtx_otr_handler_custom } },                          // G_MTX_OTR (0x36)
    { OTR_G_TEXRECT_WIDE, { "G_TEXRECT_WIDE", gfx_tex_rect_wide_handler_custom } },          // G_TEXRECT_WIDE (0x37)
    { OTR_G_FILLWIDERECT, { "G_FILLWIDERECT", gfx_fill_wide_rect_handler_custom } },         // G_FILLWIDERECT (0x38)
    { OTR_G_SETGRAYSCALE, { "G_SETGRAYSCALE", gfx_set_grayscale_handler_custom } },          // G_SETGRAYSCALE (0x39)
    { OTR_G_EXTRAGEOMETRYMODE,
      { "G_EXTRAGEOMETRYMODE", gfx_extra_geometry_mode_handler_custom } },   // G_EXTRAGEOMETRYMODE (0x3a)
    { OTR_G_COPYFB, { "G_COPYFB", gfx_copy_fb_handler_custom } },            // G_COPYFB (0x3b)
    { OTR_G_IMAGERECT, { "G_IMAGERECT", gfx_image_rect_handler_custom } },   // G_IMAGERECT (0x3c)
    { OTR_G_DL_INDEX, { "G_DL_INDEX", gfx_dl_index_handler } },              // G_DL_INDEX (0x3d)
    { OTR_G_READFB, { "G_READFB", gfx_read_fb_handler_custom } },            // G_READFB (0x3e)
    { OTR_G_FLOOR_FOG, { "G_FLOOR_FOG", gfx_floor_fog_handler_custom } },    // G_FLOOR_FOG (0x4d)
    { OTR_G_ICE_MIRROR, { "G_ICE_MIRROR", gfx_ice_mirror_handler_custom } }, // G_ICE_MIRROR (0x4e)
    { OTR_G_REGBLENDEDTEX,
      { "G_REGBLENDEDTEX", gfx_register_blended_texture_handler_custom } },         // G_REGBLENDEDTEX (0x3f)
    { OTR_G_SETINTENSITY, { "G_SETINTENSITY", gfx_set_intensity_handler_custom } }, // G_SETINTENSITY (0x40)
    { OTR_G_FOGF, { "G_FOGF", gfx_fog_factor_float_handler_custom } },              // G_FOGF (0x41)
    { OTR_G_MOVEMEM_HASH, { "OTR_G_MOVEMEM_HASH", gfx_movemem_handler_otr } },      // OTR_G_MOVEMEM_HASH
    { OTR_G_PUSH_SHADER, { "G_PUSH_SHADER", gfx_push_shader } },
    { OTR_G_POP_SHADER, { "G_POP_SHADER", gfx_pop_shader } },
    { RDP_G_LOADBLOCK_WIDE, { "G_LOADBLOCK_WIDE", gfx_load_block_wide_handler_rdp } }, // RDP_G_LOADBLOCK_WIDE (-15)
    { RDP_G_VTX_WIDE, { "G_VTX_WIDE", gfx_vtx_handler_f3dex2 } },                      // RDP_G_VTX_WIDE (-16)
    { RDP_G_TRI1_WIDE, { "G_TRI1_WIDE", gfx_tri1_handler_f3dex2 } },                   // RDP_G_TRI1_WIDE (-17)
};

static constexpr UcodeHandler f3dex2Handlers = {
    { F3DEX2_G_NOOP, { "G_NOOP", gfx_noop_handler_f3dex2 } },
    { F3DEX2_G_SPNOOP, { "G_SPNOOP", gfx_noop_handler_f3dex2 } },
    { F3DEX2_G_CULLDL, { "G_CULLDL", gfx_cull_dl_handler_f3dex2 } },
    { F3DEX2_G_MTX, { "G_MTX", gfx_mtx_handler_f3dex2 } },
    { F3DEX2_G_POPMTX, { "G_POPMTX", gfx_pop_mtx_handler_f3dex2 } },
    { F3DEX2_G_MOVEMEM, { "G_MOVEMEM", gfx_movemem_handler_f3dex2 } },
    { F3DEX2_G_MOVEWORD, { "G_MOVEWORD", gfx_moveword_handler_f3dex2 } },
    { F3DEX2_G_TEXTURE, { "G_TEXTURE", gfx_texture_handler_f3dex2 } },
    { F3DEX2_G_VTX, { "G_VTX", gfx_vtx_handler_f3dex2 } },
    { F3DEX2_G_MODIFYVTX, { "G_MODIFYVTX", gfx_modify_vtx_handler_f3dex2 } },
    { F3DEX2_G_DL, { "G_DL", gfx_dl_handler_common } },
    { F3DEX2_G_ENDDL, { "G_ENDDL", gfx_end_dl_handler_common } },
    { F3DEX2_G_GEOMETRYMODE, { "G_GEOMETRYMODE", gfx_geometry_mode_handler_f3dex2 } },
    { F3DEX2_G_TRI1, { "G_TRI1", gfx_tri1_handler_f3dex2 } },
    { F3DEX2_G_TRI2, { "G_TRI2", gfx_tri2_handler_f3dex } },
    { F3DEX2_G_QUAD, { "G_QUAD", gfx_quad_handler_f3dex2 } },
    { F3DEX2_G_SETOTHERMODE_L, { "G_SETOTHERMODE_L", gfx_othermode_l_handler_f3dex2 } },
    { F3DEX2_G_SETOTHERMODE_H, { "G_SETOTHERMODE_H", gfx_othermode_h_handler_f3dex2 } },
};

static constexpr UcodeHandler f3dexHandlers = {
    { F3DEX_G_NOOP, { "G_NOOP", gfx_noop_handler_f3dex2 } },
    { F3DEX_G_CULLDL, { "G_CULLDL", gfx_cull_dl_handler_f3dex2 } },
    { F3DEX_G_MTX, { "G_MTX", gfx_mtx_handler_f3d } },
    { F3DEX_G_POPMTX, { "G_POPMTX", gfx_pop_mtx_handler_f3d } },
    { F3DEX_G_MOVEMEM, { "G_POPMEM", gfx_movemem_handler_f3d } },
    { F3DEX_G_MOVEWORD, { "G_MOVEWORD", gfx_moveword_handler_f3d } },
    { F3DEX_G_TEXTURE, { "G_TEXTURE", gfx_texture_handler_f3d } },
    { F3DEX_G_SETOTHERMODE_L, { "G_SETOTHERMODE_L", gfx_othermode_l_handler_f3d } },
    { F3DEX_G_SETOTHERMODE_H, { "G_SETOTHERMODE_H", gfx_othermode_h_handler_f3d } },
    { F3DEX_G_SETGEOMETRYMODE, { "G_SETGEOMETRYMODE", gfx_set_geometry_mode_handler_f3dex } },
    { F3DEX_G_CLEARGEOMETRYMODE, { "G_CLEARGEOMETRYMODE", gfx_clear_geometry_mode_handler_f3dex } },
    { F3DEX_G_VTX, { "G_VTX", gfx_vtx_handler_f3dex } },
    { F3DEX_G_TRI1, { "G_TRI1", gfx_tri1_handler_f3dex } },
    { F3DEX_G_MODIFYVTX, { "G_MODIFYVTX", gfx_modify_vtx_handler_f3dex2 } },
    { F3DEX_G_DL, { "G_DL", gfx_dl_handler_common } },
    { F3DEX_G_ENDDL, { "G_ENDDL", gfx_end_dl_handler_common } },
    { F3DEX_G_TRI2, { "G_TRI2", gfx_tri2_handler_f3dex } },
    { F3DEX_G_SPNOOP, { "G_SPNOOP", gfx_spnoop_command_handler_f3dex2 } },
    { F3DEX_G_RDPHALF_1, { "mRdpHALF_1", gfx_stubbed_command_handler } },
    { F3DEX_G_QUAD, { "G_QUAD", gfx_quad_handler_f3dex } },
};

static constexpr UcodeHandler f3dHandlers = {
    { F3DEX_G_NOOP, { "G_NOOP", gfx_noop_handler_f3dex2 } },
    { F3DEX_G_CULLDL, { "G_CULLDL", gfx_cull_dl_handler_f3dex2 } },
    { F3DEX_G_MTX, { "G_MTX", gfx_mtx_handler_f3d } },
    { F3DEX_G_POPMTX, { "G_POPMTX", gfx_pop_mtx_handler_f3d } },
    { F3DEX_G_MOVEMEM, { "G_POPMEM", gfx_movemem_handler_f3d } },
    { F3DEX_G_MOVEWORD, { "G_MOVEWORD", gfx_moveword_handler_f3d } },
    { F3DEX_G_TEXTURE, { "G_TEXTURE", gfx_texture_handler_f3d } },
    { F3DEX_G_SETOTHERMODE_L, { "G_SETOTHERMODE_L", gfx_othermode_l_handler_f3d } },
    { F3DEX_G_SETOTHERMODE_H, { "G_SETOTHERMODE_H", gfx_othermode_h_handler_f3d } },
    { F3DEX_G_SETGEOMETRYMODE, { "G_SETGEOMETRYMODE", gfx_set_geometry_mode_handler_f3dex } },
    { F3DEX_G_CLEARGEOMETRYMODE, { "G_CLEARGEOMETRYMODE", gfx_clear_geometry_mode_handler_f3dex } },
    { F3DEX_G_VTX, { "G_VTX", gfx_vtx_handler_f3d } },
    { F3DEX_G_TRI1, { "G_TRI1", gfx_tri1_handler_f3d } },
    { F3DEX_G_MODIFYVTX, { "G_MODIFYVTX", gfx_modify_vtx_handler_f3dex2 } },
    { F3DEX_G_DL, { "G_DL", gfx_dl_handler_common } },
    { F3DEX_G_ENDDL, { "G_ENDDL", gfx_end_dl_handler_common } },
    { F3DEX_G_TRI2, { "G_TRI2", gfx_tri2_handler_f3dex } },
    { F3DEX_G_SPNOOP, { "G_SPNOOP", gfx_spnoop_command_handler_f3dex2 } },
    { F3DEX_G_RDPHALF_1, { "mRdpHALF_1", gfx_stubbed_command_handler } },
};

// LUSTODO: These S2DEX commands have different opcode numbers on F3DEX2 vs other ucodes. More research needs to be done
// to see if the implementations are different.
static constexpr UcodeHandler s2dexHandlers = {
    { F3DEX2_G_BG_COPY, { "G_BG_COPY", gfx_bg_copy_handler_s2dex } },
    { F3DEX2_G_BG_1CYC, { "G_BG_1CYC", gfx_bg_1cyc_handler_s2dex } },
    { F3DEX2_G_OBJ_RENDERMODE, { "G_OBJ_RENDERMODE", gfx_stubbed_command_handler } },
    { F3DEX2_G_OBJ_RECTANGLE_R, { "G_OBJ_RECTANGLE_R", gfx_stubbed_command_handler } },
    { F3DEX2_G_OBJ_RECTANGLE, { "G_OBJ_RECTANGLE", gfx_obj_rectangle_handler_s2dex } },
    { F3DEX2_G_DL, { "G_DL", gfx_dl_handler_common } },
    { F3DEX2_G_ENDDL, { "G_ENDDL", gfx_end_dl_handler_common } },
};

static constexpr std::array ucode_handlers = {
    &f3dHandlers,    // ucode_f3db
    &f3dHandlers,    // ucode_f3d
    &f3dexHandlers,  // ucode_f3dex
    &f3dexHandlers,  // ucode_f3dexb
    &f3dex2Handlers, // ucode_f3dex2
    &s2dexHandlers,  // ucode_s2dex
};

const char* GfxGetOpcodeName(int8_t opcode) {
    if (otrHandlers.contains(opcode)) {
        return otrHandlers.at(opcode).first;
    }

    if (rdpHandlers.contains(opcode)) {
        return rdpHandlers.at(opcode).first;
    }

    if (ucode_handler_index < ucode_handlers.size()) {
        if (ucode_handlers[ucode_handler_index]->contains(opcode)) {
            return ucode_handlers[ucode_handler_index]->at(opcode).first;
        } else {
            SPDLOG_CRITICAL("Unhandled OP code: 0x{:X}, for loaded ucode: {}", (uint8_t)opcode,
                            (uint32_t)ucode_handler_index);
        }
    } else {
        SPDLOG_CRITICAL("Unhandled OP code: 0x{:X}, invalid ucode: {}", (uint8_t)opcode, (uint32_t)ucode_handler_index);
    }

    return nullptr;
}

// TODO, implement a system where we can get the current opcode handler by writing to the GWords. If the powers that be
// are OK with that...
static void gfx_set_ucode_handler(UcodeHandlers ucode) {
    // Loaded ucode must be in range of the supported ucode_handlers
    assert(ucode < ucode_max);
    Interpreter* gfx = mInstance.lock().get();
    ucode_handler_index = ucode;

    // Reset some RSP state values upon ucode load to deal with hardware quirks discovered by emulators
    switch (ucode) {
        case ucode_f3d:
        case ucode_f3db:
        case ucode_f3dex:
        case ucode_f3dexb:
        case ucode_f3dex2:
            gfx->mRsp->fog_mul = 0;
            gfx->mRsp->fog_offset = 0;
            break;
        default:
            break;
    }
}

static void gfx_step() {
    auto& cmd = g_exec_stack.currCmd();
    auto cmd0 = cmd;
    int8_t opcode = (int8_t)(cmd->words.w0 >> 24);

#ifdef USE_GBI_TRACE
    if (cmd->words.trace.valid &&
        Ship::Context::GetRawInstance()->GetConsoleVariables()->GetInteger("gEnableGFXTrace", 0)) {
#define TRACE                                  \
    "\n====================================\n" \
    " - CMD: {:02X}\n"                         \
    " - Path: {}:{}\n"                         \
    " - W0: {:08X}\n"                          \
    " - W1: {:08X}\n"                          \
    "===================================="
        SPDLOG_INFO(TRACE, (uint8_t)opcode, cmd->words.trace.file, cmd->words.trace.idx, cmd->words.w0, cmd->words.w1);
    }
#endif

    // Only vertex loads and triangles leave the state behind mTriState alone, so any other command invalidates it. This
    // is what makes a run: PrepareTriState is only called again for the first triangle after such a command.
    if (ucode_handler_index != ucode_f3dex2 ||
        (opcode != F3DEX2_G_VTX && opcode != F3DEX2_G_TRI1 && opcode != F3DEX2_G_TRI2 && opcode != OTR_G_VTX_OTR_HASH &&
         opcode != OTR_G_VTX_OTR_FILEPATH && opcode != OTR_G_TRI1_OTR)) {
        sHotInstance->mTriState.valid = false;
    }

    if (opcode == F3DEX2_G_LOAD_UCODE) {
        gfx_set_ucode_handler((UcodeHandlers)(cmd->words.w0 & 0xFFFFFF));
        ++cmd;
        return;
        // Instead of having a handler for each ucode for switching ucode, just check for it early and return.
    }

    if (otrHandlers.contains(opcode)) {
        // OTR filepath handlers expect w1 to be a valid string pointer.
        // Guard against null or N64-segment addresses that would crash in strlen/strncmp.
        if (opcode == OTR_G_VTX_OTR_FILEPATH || opcode == OTR_G_SETTIMG_OTR_FILEPATH ||
            opcode == OTR_G_DL_OTR_FILEPATH || opcode == OTR_G_PUSHCD || opcode == OTR_G_MTX_OTR_FILEPATH) {
            uintptr_t w1 = (uintptr_t)cmd->words.w1;
            if (w1 < 0x10000
#if UINTPTR_MAX > 0xFFFFFFFFu
                // On 64-bit: filter kernel/sentinel addresses.
                || w1 > 0x0000FFFFFFFFFFFFull
#endif
            ) {
                ++g_exec_stack.currCmd();
                return;
            }
        }
        if (otrHandlers.at(opcode).second(&cmd)) {
            return;
        }
    } else if (rdpHandlers.contains(opcode)) {
        if (rdpHandlers.at(opcode).second(&cmd)) {
            return;
        }
    } else if (ucode_handler_index < ucode_handlers.size()) {
        if (ucode_handlers[ucode_handler_index]->contains(opcode)) {
            if (ucode_handlers[ucode_handler_index]->at(opcode).second(&cmd)) {
                return;
            }
        } else {
            SPDLOG_CRITICAL("Unhandled OP code: 0x{:X}, for loaded ucode: {}", (uint8_t)opcode,
                            (uint32_t)ucode_handler_index);
        }
    } else {
        SPDLOG_CRITICAL("Unhandled OP code: 0x{:X}, invalid ucode: {}", (uint8_t)opcode, (uint32_t)ucode_handler_index);
    }

    ++cmd;
}

void Interpreter::SpReset() {
    mTriState.valid = false;
    mSkippedVertices = 0;
    mClassicRun = {};
    while (!mShaderStack.empty()) {
        mShaderStack.pop();
    }
    mRsp->modelview_matrix_stack_size = 1;
    mRsp->current_num_lights = 2;
    mRsp->lights_changed = true;
    mRsp->lookat[0].dir[0] = 0;
    mRsp->lookat[0].dir[1] = 127;
    mRsp->lookat[0].dir[2] = 0;
    mRsp->lookat[1].dir[0] = 127;
    mRsp->lookat[1].dir[1] = 0;
    mRsp->lookat[1].dir[2] = 0;
    CalculateNormalDir(&mRsp->lookat[0], mRsp->current_lookat_coeffs[0]);
    CalculateNormalDir(&mRsp->lookat[1], mRsp->current_lookat_coeffs[1]);
}

void Interpreter::RegisterFbTexture(const void* cpuAddr, int fbId) {
    mFbTextures[(uintptr_t)cpuAddr] = fbId;
}

void Interpreter::UnregisterFbTexture(const void* cpuAddr) {
    mFbTextures.erase((uintptr_t)cpuAddr);
}

void Interpreter::GetDimensions(uint32_t* width, uint32_t* height, int32_t* posX, int32_t* posY) {
    mWapi->GetDimensions(width, height, posX, posY);
}

void Interpreter::Init(class GfxWindowBackend* wapi, class GfxRenderingAPI* rapi, const char* game_name,
                       bool start_in_fullscreen, uint32_t width, uint32_t height, uint32_t posX, uint32_t posY) {
    mWapi = wapi;
    mRapi = rapi;
    mWapi->Init(game_name, rapi->GetName(), start_in_fullscreen, width, height, posX, posY);
    mRapi->Init();
    mRapi->UpdateFramebufferParameters(0, width, height, 1, false, true, true, true);
    mCurDimensions.internal_mul =
        Ship::Context::GetRawInstance()->GetConsoleVariables()->GetFloat(CVAR_INTERNAL_RESOLUTION, 1);
    mMsaaLevel = Ship::Context::GetRawInstance()->GetConsoleVariables()->GetInteger(CVAR_MSAA_VALUE, 1);

    mCurDimensions.width = width;
    mCurDimensions.height = height;

    mGameFb = mRapi->CreateFramebuffer();
    mGameFbMsaaResolved = mRapi->CreateFramebuffer();

    mNativeDimensions.width = SCREEN_WIDTH;
    mNativeDimensions.height = SCREEN_HEIGHT;

    for (int i = 0; i < MAX_SEGMENT_POINTERS; i++) {
        mSegmentPointers[i] = 0;
    }

    if (mTexUploadBuffer == nullptr) {
        // We cap texture max to 8k, because why would you need more?
        int max_tex_size = std::min(8192, mRapi->GetMaxTextureSize());
        mTexUploadBuffer = (uint8_t*)malloc(max_tex_size * max_tex_size * 4);
    }

    ucode_handler_index = UcodeHandlers::ucode_f3dex2;

    // Pre-allocate texture cache buckets to prevent rehash-induced iterator invalidation.
    mTextureCache.map.reserve(TEXTURE_CACHE_MAX_SIZE);
}

void Interpreter::Destroy() {
    mFileWorkers.reset();
    // TODO: should also destroy rapi, and any other resources acquired in fast3d
    free(mTexUploadBuffer);
    mWapi->Destroy();

    // Texture cache and loaded textures store references to Resources which need to be unreferenced.
    TextureCacheClear();
    mRdp->texture_to_load.raw_tex_metadata.resource = nullptr;
    mRdp->loaded_texture[0].raw_tex_metadata.resource = nullptr;
    mRdp->loaded_texture[1].raw_tex_metadata.resource = nullptr;
}

GfxRenderingAPI* Interpreter::GetCurrentRenderingAPI() {
    return mRapi;
}

void Interpreter::SetGfxDebugger(std::shared_ptr<GfxDebugger> debugger) {
    mGfxDebugger = std::move(debugger);
}

std::shared_ptr<GfxDebugger> Interpreter::GetGfxDebugger() const {
    return mGfxDebugger;
}

void Interpreter::HandleWindowEvents() {
    mWapi->HandleEvents();
}

bool Interpreter::IsFrameReady() {
    return mWapi->IsFrameReady();
}

bool Interpreter::ViewportMatchesRendererResolution() {
#ifdef __APPLE__
    // Always treat the viewport as not matching the render resolution on mac
    // to avoid issues with retina scaling.
    return false;
#else
    if (mCurDimensions.width == mGameWindowViewport.width && mCurDimensions.height == mGameWindowViewport.height) {
        return true;
    }
    return false;
#endif
}

void Interpreter::StartFrame() {
    mWapi->GetDimensions(&mGfxCurrentWindowDimensions.width, &mGfxCurrentWindowDimensions.height, &mCurWindowPosX,
                         &mCurWindowPosY);
    if (mCurDimensions.height == 0) {
        // Avoid division by zero
        mCurDimensions.height = 1;
    }
    mCurDimensions.aspect_ratio = (float)mCurDimensions.width / (float)mCurDimensions.height;

    // Update the framebuffer sizes when the viewport or native dimension changes
    if (mCurDimensions.width != mPrvDimensions.width || mCurDimensions.height != mPrvDimensions.height ||
        mNativeDimensions.width != mPrevNativeDimensions.width ||
        mNativeDimensions.height != mPrevNativeDimensions.height) {

        for (auto& fb : mFrameBuffers) {
            uint32_t width = fb.second.orig_width, height = fb.second.orig_height;
            if (fb.second.resize) {
                AdjustWidthHeightForScale(width, height, fb.second.native_width, fb.second.native_height);
            }
            if (width != fb.second.applied_width || height != fb.second.applied_height) {
                mRapi->UpdateFramebufferParameters(fb.first, width, height, 1, true, true, true, true);
                fb.second.applied_width = width;
                fb.second.applied_height = height;
            }
        }
    }

    mPrvDimensions = mCurDimensions;
    mPrevNativeDimensions = mNativeDimensions;
    if (!ViewportMatchesRendererResolution() || mMsaaLevel > 1) {
        mRendersToFb = true;
        if (!ViewportMatchesRendererResolution()) {
            mRapi->UpdateFramebufferParameters(mGameFb, mCurDimensions.width, mCurDimensions.height, mMsaaLevel, true,
                                               true, true, true);
        } else {
            // MSAA framebuffer needs to be resolved to an equally sized target when complete, which must therefore
            // match the window size
            mRapi->UpdateFramebufferParameters(mGameFb, mGfxCurrentWindowDimensions.width,
                                               mGfxCurrentWindowDimensions.height, mMsaaLevel, false, true, true, true);
        }
        if (mMsaaLevel > 1 && !ViewportMatchesRendererResolution()) {
            mRapi->UpdateFramebufferParameters(mGameFbMsaaResolved, mCurDimensions.width, mCurDimensions.height, 1,
                                               false, false, false, false);
        }
    } else {
        mRendersToFb = false;
    }

    mFbActive = false;
}

GfxExecStack g_exec_stack = {};

void Interpreter::RunGuiOnly() {
    SpReset();

    mGetPixelDepthPending.clear();
    mGetPixelDepthCached.clear();

    mRapi->UpdateFramebufferParameters(0, mGfxCurrentWindowDimensions.width, mGfxCurrentWindowDimensions.height, 1,
                                       false, true, true, !mRendersToFb);
    mRapi->StartFrame();
    mRapi->StartDrawToFramebuffer(mRendersToFb ? mGameFb : 0, (float)mCurDimensions.height / mNativeDimensions.height);
    mRapi->ClearFramebuffer(true, true);
    mRdp->viewport_or_scissor_changed = true;
    mRenderingState.viewport = {};
    mRenderingState.scissor = {};

    Flush();
    mGfxFrameBuffer = 0;

    if (mRendersToFb) {
        mRapi->StartDrawToFramebuffer(0, 1);
        mRapi->ClearFramebuffer(true, true);
        if (mMsaaLevel > 1) {
            if (!ViewportMatchesRendererResolution()) {
                mRapi->ResolveMSAAColorBuffer(mGameFbMsaaResolved, mGameFb);
                mGfxFrameBuffer = (uintptr_t)mRapi->GetFramebufferTextureId(mGameFbMsaaResolved);
            } else {
                mRapi->ResolveMSAAColorBuffer(0, mGameFb);
            }
        } else {
            mGfxFrameBuffer = (uintptr_t)mRapi->GetFramebufferTextureId(mGameFb);
        }
    } else if (mFbActive) {
        // Failsafe reset to main framebuffer to prevent softlocking the renderer
        mFbActive = 0;
        mRapi->StartDrawToFramebuffer(0, 1);

        assert(0 && "active framebuffer was never reset back to original");
    }
}

// The longest parts of the game's own work since the last picture, the longest first. See fast/game_parts.h
struct GamePart {
    float ms = 0.0f;
    char name[90] = "";
};
static std::array<GamePart, 6> sGameParts;
static std::atomic<std::thread::id> sGameThread; // none while the picture is drawn

static void NoteGamePart(const char* part, const char* name, float ms) {
    constexpr float WORTH_NOTING_MS = 2.0f;
    if (ms < WORTH_NOTING_MS || std::this_thread::get_id() != sGameThread || ms <= sGameParts.back().ms) {
        return;
    }
    GamePart& entry = sGameParts.back();
    entry.ms = ms;
    std::snprintf(entry.name, sizeof(entry.name), name != nullptr ? "%s %s" : "%s", part, name);
    std::stable_sort(sGameParts.begin(), sGameParts.end(),
                     [](const GamePart& a, const GamePart& b) { return a.ms > b.ms; });
}

static std::string DescribeGameParts() {
    std::string text;
    for (const GamePart& part : sGameParts) {
        if (part.ms > 0.0f) {
            text += fmt::format("{}{} {:.1f} ms", text.empty() ? ". Longest in the game: " : ", ", part.name, part.ms);
        }
    }
    return text;
}

// Called when a picture starts, for the one before
void Interpreter::LogSlowPicture() {
    const auto now = std::chrono::steady_clock::now();
    const float time = std::chrono::duration<float, std::milli>(now - mPictureStart).count();
    if (mUsualPictureTime == 0.0f) {
        mUsualPictureTime = 1000.0f / 60.0f;
    } else {
        if (time > 12.0f && time > 3.0f * mUsualPictureTime) {
            const FirstTimeWorks& w = gFirstTimeWorks;
            SPDLOG_WARN(
                "Slow picture: {:.1f} ms instead of {:.1f}. Drawing took {:.1f} ms, showing it {:.1f}, the game "
                "{:.1f}. New in it: {} shaders {:.1f} ms, {} textures {:.1f} ms, {} files {:.1f} ms, {} meshes "
                "{:.1f} ms{}",
                time, mUsualPictureTime, mPictureDrawTime, mPictureShowTime, time - mPictureDrawTime - mPictureShowTime,
                w.shaders.count, w.shaders.ms, w.textures.count, w.textures.ms, w.files.count, w.files.ms,
                w.meshes.count, w.meshes.ms, DescribeGameParts());
        }
        mUsualPictureTime += (std::min(time, 3.0f * mUsualPictureTime) - mUsualPictureTime) * 0.05f;
    }
    mPictureStart = now;
    gFirstTimeWorks = {};
    sGameParts = {};
    sGameThread = std::thread::id(); // until the picture is drawn
}

void Interpreter::Run(Gfx* commands, const std::unordered_map<Mtx*, MtxF>& mtx_replacements) {
    LogSlowPicture();
    SpReset();
    DropChangedStaticRuns();
    sShownSunShadows = mSunShadows == SunShadows::On ? mShadowStrength : 0.0f;
    mSunShadows = SunShadows::Unknown;
    if (mPointLights == PointLights::Unknown) {
        sShownPointShadows.clear(); // there was no static run
    }
    mPointLights = PointLights::Unknown;
    mMirror.on = mMirror.scene = false;
    mRecordShadows = false;
    mLastShadowCasters.swap(mShadowCasters);
    mShadowCasters.clear();
    GroupMovingShadows();

    mGetPixelDepthPending.clear();
    mGetPixelDepthCached.clear();

    mCurMtxReplacements = &mtx_replacements;

    mRapi->UpdateFramebufferParameters(0, mGfxCurrentWindowDimensions.width, mGfxCurrentWindowDimensions.height, 1,
                                       false, true, true, !mRendersToFb);
    mRapi->StartFrame();
    mRapi->StartDrawToFramebuffer(mRendersToFb ? mGameFb : 0, (float)mCurDimensions.height / mNativeDimensions.height);
    mRapi->ClearFramebuffer(true, true);
    mRdp->viewport_or_scissor_changed = true;
    mRenderingState.viewport = {};
    mRenderingState.scissor = {};

    auto dbg = mGfxDebugger;
    g_exec_stack.start((F3DGfx*)commands);
    while (!g_exec_stack.cmd_stack.empty()) {
        auto cmd = g_exec_stack.cmd_stack.top();

        if (dbg->IsDebugging()) {
            g_exec_stack.gfx_path.push_back(cmd);
            if (dbg->HasBreakPoint(g_exec_stack.gfx_path)) {
                // On a breakpoint with the active framebuffer still set, we need to reset back to prevent
                // soft locking the renderer
                if (mFbActive) {
                    mFbActive = 0;
                    mRapi->StartDrawToFramebuffer(mRendersToFb ? mGameFb : 0, 1);
                }

                break;
            }
            g_exec_stack.gfx_path.pop_back();
        }
        gfx_step();
    }

    Flush();
    mGfxFrameBuffer = 0;
    currentDir = std::stack<std::string>();

    if (mRendersToFb) {
        mRapi->StartDrawToFramebuffer(0, 1);
        mRapi->ClearFramebuffer(true, true);
        if (mMsaaLevel > 1) {
            if (!ViewportMatchesRendererResolution()) {
                mRapi->ResolveMSAAColorBuffer(mGameFbMsaaResolved, mGameFb);
                mGfxFrameBuffer = (uintptr_t)mRapi->GetFramebufferTextureId(mGameFbMsaaResolved);
            } else {
                mRapi->ResolveMSAAColorBuffer(0, mGameFb);
            }
        } else {
            mGfxFrameBuffer = (uintptr_t)mRapi->GetFramebufferTextureId(mGameFb);
        }
    } else if (mFbActive) {
        // Failsafe reset to main framebuffer to prevent softlocking the renderer
        mFbActive = 0;
        mRapi->StartDrawToFramebuffer(0, 1);

        assert(0 && "active framebuffer was never reset back to original");
    }
    sGameThread = std::this_thread::get_id();
    mPictureDrawTime =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - mPictureStart).count();
}

void Interpreter::EndFrame() {
    // This also waits for the graphics card and the screen.
    const auto start = std::chrono::steady_clock::now();
    mRapi->EndFrame();
    mWapi->SwapBuffersBegin();
    mRapi->FinishRender();
    mWapi->SwapBuffersEnd();
    mPictureShowTime = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void gfx_set_target_ucode(UcodeHandlers ucode) {
    ucode_handler_index = ucode;
}

int Interpreter::GetTargetFps() {
    return mWapi->GetTargetFps();
}

void Interpreter::SetTargetFps(int fps) {
    mWapi->SetTargetFps(fps);
}

void Interpreter::SetMaxFrameLatency(int latency) {
    mWapi->SetMaxFrameLatency(latency);
}

int Interpreter::CreateFrameBuffer(uint32_t width, uint32_t height, uint32_t native_width, uint32_t native_height,
                                   uint8_t resize, bool forceFixedAspect) {
    uint32_t orig_width = width, orig_height = height;
    if (resize) {
        AdjustWidthHeightForScale(width, height, native_width, native_height);
    }

    int fb = mRapi->CreateFramebuffer();
    mRapi->UpdateFramebufferParameters(fb, width, height, 1, true, true, true, true);

    mFrameBuffers[fb] = {
        orig_width, orig_height, width, height, native_width, native_height, static_cast<bool>(resize), forceFixedAspect
    };
    return fb;
}

void Interpreter::SetFrameBuffer(int fb, float noiseScale) {
    mRapi->StartDrawToFramebuffer(fb, noiseScale);
    mRapi->ClearFramebuffer(false, true);
}

void Interpreter::CopyFrameBuffer(int fb_dst_id, int fb_src_id, bool copyOnce, bool* hasCopiedPtr) {
    // Do not copy again if we have already copied before
    if (copyOnce && hasCopiedPtr != nullptr && *hasCopiedPtr) {
        return;
    }

    if (fb_src_id == 0 && mRendersToFb) {
        // read from the framebuffer we've been rendering to
        fb_src_id = mGameFb;
    }

    int srcX0, srcY0, srcX1, srcY1;
    int dstX0, dstY0, dstX1, dstY1;

    // When rendering to the main window buffer or MSAA is enabled with a buffer size equal to the view port,
    // then the source coordinates must account for any docked ImGui elements
    if (fb_src_id == 0 || (mMsaaLevel > 1 && mCurDimensions.width == mGameWindowViewport.width &&
                           mCurDimensions.height == mGameWindowViewport.height)) {
        srcX0 = mGameWindowViewport.x;
        srcY0 = mGameWindowViewport.y;
        srcX1 = mGameWindowViewport.x + mGameWindowViewport.width;
        srcY1 = mGameWindowViewport.y + mGameWindowViewport.height;
    } else {
        srcX0 = 0;
        srcY0 = 0;
        srcX1 = mCurDimensions.width;
        srcY1 = mCurDimensions.height;
    }

    dstX0 = 0;
    dstY0 = 0;
    dstX1 = mCurDimensions.width;
    dstY1 = mCurDimensions.height;

    mRapi->CopyFramebuffer(fb_dst_id, fb_src_id, srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1);

    // Set the copied pointer if we have one
    if (hasCopiedPtr != nullptr) {
        *hasCopiedPtr = true;
    }
}

void Interpreter::ResetFrameBuffer() {
    mRapi->StartDrawToFramebuffer(0, (float)mCurDimensions.height / mNativeDimensions.height);
}

void Interpreter::AdjustPixelDepthCoordinates(float& x, float& y) {
    x = x * RATIO_X(mActiveFrameBuffer, mCurDimensions) -
        (mNativeDimensions.width * RATIO_X(mActiveFrameBuffer, mCurDimensions) - mCurDimensions.width) / 2;
    y *= RATIO_Y(mActiveFrameBuffer, mCurDimensions);
    if (!mRendersToFb || (mMsaaLevel > 1 && mCurDimensions.width == mGameWindowViewport.width &&
                          mCurDimensions.height == mGameWindowViewport.height)) {
        x += mGameWindowViewport.x;
        y += mGfxCurrentWindowDimensions.height - (mGameWindowViewport.y + mGameWindowViewport.height);
    }
}

void Interpreter::GetPixelDepthPrepare(float x, float y) {
    AdjustPixelDepthCoordinates(x, y);
    mGetPixelDepthPending.emplace(x, y);
}

uint16_t Interpreter::GetPixelDepth(float x, float y) {
    AdjustPixelDepthCoordinates(x, y);

    if (auto it = mGetPixelDepthCached.find(std::make_pair(x, y)); it != mGetPixelDepthCached.end()) {
        return it->second;
    }

    mGetPixelDepthPending.emplace(x, y);

    std::unordered_map<std::pair<float, float>, uint16_t, hash_pair_ff> res =
        mRapi->GetPixelDepth(mRendersToFb ? mGameFb : 0, mGetPixelDepthPending);
    mGetPixelDepthCached.merge(res);
    mGetPixelDepthPending.clear();

    return mGetPixelDepthCached.find(std::make_pair(x, y))->second;
}

void gfx_push_current_dir(char* path) {
    if (gfx_check_image_signature(path) == 1)
        path = &path[7];

    currentDir.push(GetPathWithoutFileName(path));
}

int32_t gfx_check_image_signature(const char* imgData) {
    uintptr_t i = (uintptr_t)(imgData);

    if ((i & 1) == 1) {
        return 0;
    }

    // Filter addresses that are obviously not valid string pointers before
    // attempting to dereference for the "__OTR__" check.
    if (i == 0 || i < 0x10000) {
        return 0;
    }
#if UINTPTR_MAX > 0xFFFFFFFFu
    // On 64-bit: filter kernel/sentinel addresses. Upper bound covers all
    // user-space layouts (x86_64 47-bit canonical, ARM64 48-bit VA, etc.).
    if (i > 0x0000FFFFFFFFFFFFull) {
        return 0;
    }
#endif

    return Ship::Context::GetRawInstance()->GetResourceManager()->OtrSignatureCheck(imgData);
}

void Interpreter::RegisterBlendedTexture(const char* name, uint8_t* mask, uint8_t* replacement) {
    if (gfx_check_image_signature(name)) {
        name += 7;
    }

    if (gfx_check_image_signature(reinterpret_cast<char*>(replacement))) {
        Fast::Texture* tex = std::static_pointer_cast<Fast::Texture>(
                                 Ship::Context::GetRawInstance()->GetResourceManager()->LoadResourceProcess(
                                     reinterpret_cast<char*>(replacement)))
                                 .get();

        replacement = tex->ImageData;
    }

    mMaskedTextures[name] = MaskedTextureEntry{ mask, replacement };
}

void Interpreter::UnregisterBlendedTexture(const char* name) {
    if (gfx_check_image_signature(name)) {
        name += 7;
    }

    mMaskedTextures.erase(name);
}

// New getters and setters
void Interpreter::SetNativeDimensions(float width, float height) {
    mNativeDimensions.width = width;
    mNativeDimensions.height = height;
}

void Interpreter::SetResolutionMultiplier(float multiplier) {
    mCurDimensions.internal_mul = multiplier;
}

void Interpreter::SetMsaaLevel(uint32_t level) {
    mMsaaLevel = level;
}

void Interpreter::GetCurDimensions(uint32_t* width, uint32_t* height) {
    *width = mCurDimensions.width;
    *height = mCurDimensions.height;
}

} // namespace Fast

void gfx_cc_get_features(uint64_t shader_id0, uint64_t shader_id1, struct CCFeatures* cc_features) {
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 2; j++) {
            for (int k = 0; k < 4; k++) {
                cc_features->c[i][j][k] = shader_id0 >> i * 32 + j * 16 + k * 4 & 0xf;
            }
        }
    }

    cc_features->opt_alpha = (shader_id1 & SHADER_OPT(ALPHA)) != 0;
    cc_features->opt_fog = (shader_id1 & SHADER_OPT(FOG)) != 0;
    cc_features->opt_texture_edge = (shader_id1 & SHADER_OPT(TEXTURE_EDGE)) != 0;
    cc_features->opt_noise = (shader_id1 & SHADER_OPT(NOISE)) != 0;
    cc_features->opt_2cyc = (shader_id1 & SHADER_OPT(_2CYC)) != 0;
    cc_features->opt_alpha_threshold = (shader_id1 & SHADER_OPT(ALPHA_THRESHOLD)) != 0;
    cc_features->opt_invisible = (shader_id1 & SHADER_OPT(INVISIBLE)) != 0;
    cc_features->opt_grayscale = (shader_id1 & SHADER_OPT(GRAYSCALE)) != 0;
    cc_features->opt_prim_depth = (shader_id1 & SHADER_OPT(PRIM_DEPTH)) != 0;

    cc_features->clamp[0][0] = shader_id1 & SHADER_OPT(TEXEL0_CLAMP_S);
    cc_features->clamp[0][1] = shader_id1 & SHADER_OPT(TEXEL0_CLAMP_T);
    cc_features->clamp[1][0] = shader_id1 & SHADER_OPT(TEXEL1_CLAMP_S);
    cc_features->clamp[1][1] = shader_id1 & SHADER_OPT(TEXEL1_CLAMP_T);

    cc_features->usedTextures[0] = false;
    cc_features->usedTextures[1] = false;
    cc_features->used_masks[0] = false;
    cc_features->used_masks[1] = false;
    cc_features->used_blend[0] = false;
    cc_features->used_blend[1] = false;
    cc_features->numInputs = 0;

    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < 4; j++) {
                if (cc_features->c[c][i][j] >= SHADER_INPUT_1 && cc_features->c[c][i][j] <= SHADER_INPUT_7) {
                    if (cc_features->c[c][i][j] > cc_features->numInputs) {
                        cc_features->numInputs = cc_features->c[c][i][j];
                    }
                }
                if (cc_features->c[c][i][j] == SHADER_TEXEL0 || cc_features->c[c][i][j] == SHADER_TEXEL0A) {
                    cc_features->usedTextures[0] = true;
                    if (cc_features->opt_2cyc) {
                        cc_features->usedTextures[1] = true;
                    }
                }
                if (cc_features->c[c][i][j] == SHADER_TEXEL1 || cc_features->c[c][i][j] == SHADER_TEXEL1A) {
                    cc_features->usedTextures[1] = true;
                    if (cc_features->opt_2cyc) {
                        cc_features->usedTextures[0] = true;
                    }
                }
            }
        }
    }

    for (int c = 0; c < 2; c++) {
        cc_features->do_single[c][0] = cc_features->c[c][0][2] == SHADER_0;
        cc_features->do_single[c][1] = cc_features->c[c][1][2] == SHADER_0;
        cc_features->do_multiply[c][0] = cc_features->c[c][0][1] == SHADER_0 && cc_features->c[c][0][3] == SHADER_0;
        cc_features->do_multiply[c][1] = cc_features->c[c][1][1] == SHADER_0 && cc_features->c[c][1][3] == SHADER_0;
        cc_features->do_mix[c][0] = cc_features->c[c][0][1] == cc_features->c[c][0][3];
        cc_features->do_mix[c][1] = cc_features->c[c][1][1] == cc_features->c[c][1][3];
        cc_features->color_alpha_same[c] = (shader_id0 >> c * 32 & 0xffff) == (shader_id0 >> c * 32 + 16 & 0xffff);
    }

    if (cc_features->usedTextures[0] && shader_id1 & SHADER_OPT(TEXEL0_MASK)) {
        cc_features->used_masks[0] = true;
    }
    if (cc_features->usedTextures[1] && shader_id1 & SHADER_OPT(TEXEL1_MASK)) {
        cc_features->used_masks[1] = true;
    }

    if (cc_features->usedTextures[0] && shader_id1 & SHADER_OPT(TEXEL0_BLEND)) {
        cc_features->used_blend[0] = true;
    }
    if (cc_features->usedTextures[1] && shader_id1 & SHADER_OPT(TEXEL1_BLEND)) {
        cc_features->used_blend[1] = true;
    }

    cc_features->shader_id = Fast::ShaderIdUnmask(shader_id1);
}

extern "C" int gfx_create_framebuffer(uint32_t width, uint32_t height, uint32_t native_width, uint32_t native_height,
                                      uint8_t resize, bool forceFixedAspect) {
    return Fast::mInstance.lock().get()->CreateFrameBuffer(width, height, native_width, native_height, resize,
                                                           forceFixedAspect);
}

extern "C" void gfx_texture_cache_clear() {
    Fast::mInstance.lock().get()->TextureCacheClear();
}

// See Interpreter::LoadAhead.
void gfx_load_ahead(const std::vector<std::string>& now, const std::vector<std::string>& later) {
    if (const std::shared_ptr<Fast::Interpreter> interpreter = Fast::mInstance.lock()) {
        interpreter->LoadAhead(now, later);
    }
}

extern "C" void gfx_static_geometry_changed(const void* data, size_t size) {
    Fast::Interpreter::StaticGeometryChanged(data, size);
}

// How strong the shadows of the sun or moon were in the last frame, 0 (none) to 1.
extern "C" float gfx_sun_shadows_strength() {
    return Fast::sShownSunShadows;
}

// How clearly the shadows of torches and other lights showed at this place in the last frame, 0 (not at all) to 1.
extern "C" float gfx_point_light_shadows_strength(const float position[3]) {
    float sum = 0.0f;
    for (const Fast::PointLight& light : Fast::sShownPointShadows) {
        if (light.beam >= 0) {
            if (light.beam < (int)Fast::sLightBeams.size()) {
                const Fast::LightBeam& beam = Fast::sLightBeams[light.beam];
                const std::array<float, 3> at = Fast::PlaceInBeam(beam, position);
                const float edge = std::max(std::abs(at[0]), std::abs(at[1]));
                if (at[2] > 0.0f && at[2] < beam.length * 1.1f) {
                    sum += std::clamp((1.2f - edge) * 2.0f, 0.0f, 1.0f) *
                           std::max({ light.color[0], light.color[1], light.color[2] });
                }
            }
            continue;
        }
        // The brightness falls off as in WithPointLights in shaders/directx/default.shader.hlsl.
        const float distance = std::hypot(position[0] - light.position[0], position[1] - light.position[1],
                                          position[2] - light.position[2]);
        const float x2 = distance * distance / (light.reach * light.reach);
        if (x2 < 1.0f) {
            const float edge = 1.0f - x2 * x2;
            sum += std::max({ light.color[0], light.color[1], light.color[2] }) * edge * edge / (1.0f + 7.0f * x2);
        }
    }
    const float t = std::clamp((sum - 0.05f) / 0.3f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// The lights that shine on rooms, from now on. Every light has 8 values: its place in the world (x, y, z), how far it
// reaches, its colour (r, g, b), where 1 is about a torch, and a number above 0 that is its own as long as it exists,
// negative while it may not cast shadows. At most 32 lights.
extern "C" void gfx_set_point_lights(const float* values, size_t count) {
    Fast::sLightBeams.clear();
    Fast::sPointLights.assign(std::min(count, (size_t)Fast::MAX_POINT_LIGHTS), {});
    for (Fast::PointLight& light : Fast::sPointLights) {
        std::copy_n(values, 3, light.position);
        light.reach = values[3];
        std::copy_n(values + 4, 3, light.color);
        light.id = (int)std::abs(values[7]);
        light.shadows = values[7] > 0.0f;
        values += 8;
    }
}

// Beams of light that come through windows, added to the lights that gfx_set_point_lights has just set: at most 12, and
// at most 32 together with those. They light what moves. On rooms, where their light is painted, they only leave out
// the shadows of what moves. Every beam has 18 values: the middle of the window (x, y, z), the way from there to its
// side, the way from there to its top, the direction the light goes in, how far it goes, its colour (r, g, b), a number
// like that of the other lights and never the same as one of them, and the LightBeamShape.
extern "C" void gfx_set_light_beams(const float* values, size_t count) {
    using namespace Fast;
    constexpr size_t VALUES = 18;
    for (; count != 0 && sLightBeams.size() < MAX_LIGHT_BEAMS && sPointLights.size() < MAX_POINT_LIGHTS;
         count--, values += VALUES) {
        const float *middle = values, *across = values + 3, *up = values + 6;
        LightBeam beam;
        const float size = std::hypot(values[9], values[10], values[11]);
        for (int i = 0; i < 3; i++) {
            beam.direction[i] = values[9 + i] / size;
        }
        beam.length = values[12];
        beam.shape = (LightBeamShape)(int)values[17];

        // Turn "place = middle + across * x + up * y + direction * z" round
        const float* sides[3] = { across, up, beam.direction };
        const auto cross = [](const float a[3], const float b[3], float out[3]) {
            for (int i = 0; i < 3; i++) {
                out[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
            }
        };
        const auto dot = [](const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
        for (int i = 0; i < 3; i++) {
            cross(sides[(i + 1) % 3], sides[(i + 2) % 3], beam.toBeam[i]);
        }
        const float volume = dot(sides[0], beam.toBeam[0]);
        if (!(std::abs(volume) > 0.001f)) {
            continue; // The light runs along the window.
        }
        for (float(&row)[4] : beam.toBeam) {
            for (int i = 0; i < 3; i++) {
                row[i] /= volume;
            }
            row[3] = -dot(row, middle);
        }
        for (int i = 0; i < 3; i++) {
            const float half = (std::abs(across[i]) + std::abs(up[i])) * 1.1f;
            const float end = middle[i] + beam.direction[i] * beam.length;
            beam.lo[i] = std::min(middle[i], end) - half;
            beam.hi[i] = std::max(middle[i], end) + half;
        }

        PointLight& light = sPointLights.emplace_back();
        // The shadows are thrown from a place a little way into the room. In the window itself its frame, its sill or
        // its glass would keep the light from everything.
        const float inside = std::min(60.0f, beam.length * 0.25f);
        for (int i = 0; i < 3; i++) {
            light.position[i] = middle[i] + beam.direction[i] * inside;
        }
        light.reach = beam.length * 1.1f;
        std::copy_n(values + 13, 3, light.color);
        light.id = (int)std::abs(values[16]);
        light.shadows = values[16] > 0.0f;
        light.beam = (int)sLightBeams.size();
        sLightBeams.push_back(beam);
    }
}

// Whether these lights cast shadows. Only the few that matter most do.
extern "C" void gfx_set_point_light_shadows(bool on) {
    Fast::sPointShadows = on;
}

// Where the sun or moon stands in the next frame, null = as the game's light says. See sun_direction.h
extern "C" void gfx_set_sun_direction(const float* direction) {
    Fast::sKnowsSunDirection = direction != nullptr;
    if (direction != nullptr) {
        memcpy(Fast::sSunDirection, direction, sizeof(Fast::sSunDirection));
    }
}

// How much brighter the dark parts of rooms without lighting get, 0 (not at all) to 1.
extern "C" void gfx_set_ambient_boost(float level) {
    Fast::sAmbientBoost = std::clamp(level, 0.0f, 1.0f);
}

// How bright the light is that is painted on rooms without lighting, 1 = as painted.
extern "C" void gfx_set_scene_brightness(float level) {
    Fast::sSceneBrightness = std::log2(std::clamp(level, 0.05f, 2.0f));
}

// See game_parts.h
extern "C" double gfx_part_start(void) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

extern "C" void gfx_part_end(const char* part, const char* name, double start) {
    Fast::NoteGamePart(part, name, (float)(gfx_part_start() - start));
}

// What the graphics card needs for a frame and, as part of that, for some of its parts, in milliseconds. 0 = unknown
extern "C" void gfx_get_gpu_times(float* frame, float* shadow_maps, float* floor_fog, float* ice_mirror) {
    Fast::GpuTimes times;
    if (const auto instance = Fast::mInstance.lock(); instance != nullptr && instance->mRapi != nullptr) {
        instance->mRapi->GetGpuTimes(times);
    }
    *frame = times.frame;
    *shadow_maps = times.shadowMaps;
    *floor_fog = times.floorFog;
    *ice_mirror = times.iceMirror;
}

// See ice_mirror.h
extern "C" void gfx_set_ice_mirror(const IceMirror* mirror) {
    Fast::sIceMirror = mirror != nullptr ? std::optional(*mirror) : std::nullopt;
}

// See water.h
extern "C" void gfx_set_water(const WaterArea* areas, size_t count, const WaterLook* look) {
    auto& water = Fast::sWater;
    const auto same_place = [](const WaterArea& a, const WaterArea& b) {
        return a.x[0] == b.x[0] && a.x[1] == b.x[1] && a.z[0] == b.z[0] && a.z[1] == b.z[1];
    };
    if (look != nullptr) {
        water.look = *look;
    }
    if (count != water.areas.size() || !std::equal(areas, areas + count, water.areas.begin(), same_place)) {
        water.version++;
        water.place++;
        water.calm = 0;
    } else if (!std::equal(areas, areas + count, water.areas.begin(),
                           [](const WaterArea& a, const WaterArea& b) { return a.height == b.height; })) {
        water.calm = 1;
    } else if (water.calm > 0 && ++water.calm > 60) {
        // The level parts of the rooms are only looked at again when the water stands still.
        water.version++;
        water.calm = 0;
    }
    water.areas.assign(areas, areas + count);
}

extern "C" int gfx_get_water_mirror(float* height) {
    if (!Fast::sWaterMirror.has_value()) {
        return 0;
    }
    *height = *Fast::sWaterMirror;
    return 1;
}

// See grass.h
extern "C" float gfx_get_grass_time() {
    Fast::GpuTimes times;
    if (const auto instance = Fast::mInstance.lock(); instance != nullptr && instance->mRapi != nullptr) {
        instance->mRapi->GetGpuTimes(times);
    }
    return times.grass;
}

// See floor_fog.h
extern "C" void gfx_floor_fog_set_ground(int32_t area, const float (*cells)[2]) {
    Fast::FloorFogGround& ground = Fast::sFloorFog.grounds[area];
    ground.cells.resize(FLOOR_FOG_CELLS * FLOOR_FOG_CELLS);
    memcpy(ground.cells.data(), cells, ground.cells.size() * sizeof(ground.cells[0]));
    ground.version++;
}

extern "C" void gfx_floor_fog_set_area(int32_t area, const FloorFogArea* fog) {
    Fast::sFloorFog.areas[area] = *fog;
}

extern "C" void gfx_floor_fog_stir(double seconds, float x, float z, const FloorFogBody* bodies, size_t count) {
    Fast::sFloorFog.seconds = seconds;
    Fast::sFloorFog.here[0] = x;
    Fast::sFloorFog.here[1] = z;
    Fast::sFloorFog.bodies.assign(bodies, bodies + count);
}

extern "C" void gfx_shader_cache_clear() {
    auto instance = Fast::mInstance.lock().get();
    instance->mColorCombinerPool.clear();
    instance->mPrevCombiner = Fast::mInstance.lock().get()->mColorCombinerPool.end();
    instance->mRenderingState.mShaderProgram = nullptr;
    instance->mRapi->ClearShaderCache();
}

extern "C" void gfx_register_fb_texture(const void* cpuAddr, int fbId) {
    Fast::mInstance.lock().get()->RegisterFbTexture(cpuAddr, fbId);
}

extern "C" void gfx_unregister_fb_texture(const void* cpuAddr) {
    Fast::mInstance.lock().get()->UnregisterFbTexture(cpuAddr);
}