#pragma once

// Waves on water: whatever moves through it or falls into it makes them. They spread, go through each other, come back
// from the banks and bend the reflections and the textures of the water, see water.h. Splashes throw up drops that make
// small waves of their own where they land. Rivers take their waves with them, see WaterCorner::flow in water.h.
// DirectX 11 only, elsewhere there are none.
//
//   gfx_set_water_waves(&waves);                       before every picture, or nullptr for none
//   gfx_set_water_banks(banks, count);                 when the place or the height of its water has changed
//   gfx_hit_water(&hit);                               once for everything that touches the water for a moment
//   gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_DROPS);   where the drops belong: after the water
//
// The waves live on a map seen from above that follows Link. It takes the same steps whatever the frame rate is, and
// none at all when the water has calmed down.
//
// How they are made: backends/gfx_direct3d11_waves.cpp and shaders/directx/waves.shader.hlsl.

#include <stddef.h>
#include <stdint.h>

#define WAVE_MAP 512     // texels across
#define WAVE_REACH 1536  // and units of the world across, with Link in the middle
#define WAVE_BODIES 24   // so many things can move through the water at the same time
#define WAVE_BANKS 6000  // so many pieces of the banks are looked at
#define WAVE_BANK 200.0f // The longest such piece

typedef struct WaveBody {
    int32_t id; // stays the same as long as the body exists
    float x, z;
    float radius;
    float deep; // how much water it takes the place of at the surface, 0 to 1: 0 if it is above the water or far below
} WaveBody;

typedef struct WaterWaves {
    double seconds; // the time in the game, which stands still while the game does
    float x, z;     // where Link is
    const WaveBody* bodies;
    size_t numBodies;
    float strength; // 1 = usual
    float light[3]; // how bright and in which color the scene is lit, 1 = a bright day
} WaterWaves;

// Something steep or a beach that comes out of the water: a line from one place to another, x and z
typedef struct WaveBank {
    float from[2], to[2];
    float steep; // 1 = a wall that sends the waves back, 0 = a beach where they run out
} WaveBank;

typedef struct WaterHit {
    double seconds; // when it touches the water
    float x, y, z;  // y = height of the water
    float radius;   // of the dent that it makes
    float depth;
    int32_t rings; // so many, one after the other
    float splash;  // how high the drops fly, 0 = none
} WaterHit;

#ifdef __cplusplus
extern "C" {
#endif

void gfx_set_water_waves(const WaterWaves* waves);
void gfx_set_water_banks(const WaveBank* banks, size_t count);
void gfx_hit_water(const WaterHit* hit);
// Whether the water at this place showed its waves in the last picture. If not, the game's own rings are needed.
int gfx_water_shows_waves(float x, float y, float z);

#ifdef __cplusplus
}

#include <vector>

namespace Fast {

// A drop of water in the air, or a little cloud of them. It flies by itself, so its place is known at any time.
struct WaterDrop {
    double born, gone; // seconds
    float at[3], speed[3];
    float size;
    bool cloud;
};

// What the game has said, for the backend
struct WaterWavesState {
    bool on = false;
    WaterWaves waves{};
    std::vector<WaveBody> bodies;
    std::vector<WaveBank> banks;
    uint32_t bankVersion = 1;   // goes up with every change
    std::vector<WaterHit> hits; // that the map doesn't have yet
    std::vector<WaterDrop> drops;
    std::vector<float> heights;     // of the water that showed waves in this picture,
    std::vector<float> lastHeights; // and in the one before

    void StartPicture();
};
extern WaterWavesState gWaterWaves;

constexpr float DROP_GRAVITY = 520.0f; // units per second, per second

} // namespace Fast
#endif
