// What the game tells the renderer about waves, see fast/water_waves.h. The drops of splashes are made here, too: a
// drop flies on its own, so all that is needed is where and how it starts.

#include "fast/water_waves.h"
#include "fast/water.h"

#include <algorithm>
#include <cmath>

namespace Fast {

WaterWavesState gWaterWaves;

namespace {
constexpr size_t MAX_HITS = 600, MAX_DROPS = 900;
constexpr double LATE = 1.0;         // Seconds. Where there are no waves nobody takes the hits.
constexpr double AHEAD = 4.0;        // Seconds. What is further ahead belongs to a scene that Link has left.
constexpr float BACK_AGAIN = 0.031f; // seconds until a dent of one unit is there again
constexpr float FULL_CIRCLE = 6.2831853f;
constexpr float DROP_DENT = 5.5f, DROP_DEPTH = 0.7f; // of the wave that a drop makes, for one of the usual size

float Random() {
    static uint32_t seed = 11;
    seed = (seed ^ seed >> 15) * 0x2c1b3c6du + 0x9e3779b9u;
    return (float)(seed / 4294967296.0);
}

float Between(float from, float to) {
    return from + (to - from) * Random();
}

void AddHit(const WaterHit& hit) {
    if (gWaterWaves.hits.size() < MAX_HITS) {
        gWaterWaves.hits.push_back(hit);
    }
}

void AddDrop(const WaterHit& hit, double born, float turn, float out, float up, float size, bool cloud) {
    if (gWaterWaves.drops.size() >= MAX_DROPS) {
        return;
    }
    const float x = std::cos(turn), z = std::sin(turn);
    WaterDrop drop = { born };
    drop.at[0] = hit.x + x * hit.radius * 0.7f;
    drop.at[1] = hit.y;
    drop.at[2] = hit.z + z * hit.radius * 0.7f;
    drop.speed[0] = x * out;
    drop.speed[1] = up;
    drop.speed[2] = z * out;
    drop.size = size;
    drop.cloud = cloud;
    const float flight = 2.0f * up / DROP_GRAVITY;
    drop.gone = born + flight;
    if (!cloud && flight > 0.12f) {
        AddHit({ drop.gone, drop.at[0] + drop.speed[0] * flight, hit.y, drop.at[2] + drop.speed[2] * flight, DROP_DENT,
                 DROP_DEPTH * size, 1, 0.0f });
    }
    gWaterWaves.drops.push_back(drop);
}

// A crown: a ring of drops that fly outwards close together, others that go straight up behind it, and spray.
void AddSplash(const WaterHit& hit) {
    const float up = std::sqrt(2.0f * DROP_GRAVITY * hit.splash);
    const int crown = std::clamp((int)(10.0f + hit.splash * 0.7f), 10, 48);
    const float first = Random() * FULL_CIRCLE;
    for (int i = 0; i < crown; i++) {
        const float turn = first + ((float)i + Between(-0.35f, 0.35f)) / (float)crown * FULL_CIRCLE;
        const float high = Between(0.62f, 1.0f);
        const float out = up * Between(0.24f, 0.4f);
        AddDrop(hit, hit.seconds, turn, out, up * high, Between(0.45f, 0.95f), false);
        // Smaller ones follow the large one, as they do when a jet of water breaks up.
        AddDrop(hit, hit.seconds + 0.02, turn + 0.05f, out * 0.85f, up * high * 0.86f, Between(0.35f, 0.65f), false);
        if (i % 2 == 0) {
            AddDrop(hit, hit.seconds + 0.05, turn - 0.1f, out * 0.5f, up * high * 0.7f, Between(0.3f, 0.55f), false);
        }
    }
    const int middle = crown / 4;
    for (int i = 0; i < middle; i++) {
        AddDrop(hit, hit.seconds + Between(0.08f, 0.2f), Random() * FULL_CIRCLE, up * Between(0.0f, 0.12f),
                up * Between(0.7f, 1.15f), Between(0.4f, 0.85f), false);
    }
    for (int i = 0; i < 5; i++) {
        AddDrop(hit, hit.seconds, first + (float)i / 5.0f * FULL_CIRCLE, up * 0.2f, up * Between(0.4f, 0.65f),
                hit.radius * Between(0.7f, 1.1f), true);
    }
}
} // namespace

void WaterWavesState::StartPicture() {
    lastHeights.swap(heights);
    heights.clear();
    const double now = waves.seconds;
    std::erase_if(drops, [now](const WaterDrop& drop) { return drop.gone < now || drop.born > now + AHEAD; });
    std::erase_if(hits, [now](const WaterHit& hit) { return hit.seconds < now - LATE || hit.seconds > now + AHEAD; });
}

} // namespace Fast

extern "C" void gfx_set_water_waves(const WaterWaves* waves) {
    Fast::WaterWavesState& state = Fast::gWaterWaves;
    state.on = waves != nullptr;
    if (waves == nullptr) {
        state.bodies.clear();
        state.hits.clear();
        state.drops.clear();
        return;
    }
    state.waves = *waves;
    state.bodies.assign(waves->bodies, waves->bodies + std::min(waves->numBodies, (size_t)WAVE_BODIES));
    state.waves.bodies = state.bodies.data();
    state.waves.numBodies = state.bodies.size();
}

extern "C" void gfx_set_water_banks(const WaveBank* banks, size_t count) {
    Fast::gWaterWaves.banks.assign(banks, banks + std::min(count, (size_t)WAVE_BANKS));
    Fast::gWaterWaves.bankVersion++;
}

extern "C" void gfx_hit_water(const WaterHit* hit) {
    if (!Fast::gWaterWaves.on) {
        return;
    }
    Fast::AddHit(*hit);
    // The dent closes and opens a few times, which makes several rings.
    WaterHit again = *hit;
    for (int i = 1; i < hit->rings; i++) {
        again.seconds += hit->radius * Fast::BACK_AGAIN;
        again.depth *= 0.6f;
        Fast::AddHit(again);
    }
    if (hit->splash > 0.0f) {
        Fast::AddSplash(*hit);
    }
}

extern "C" int gfx_water_shows_waves(float x, float y, float z) {
    const Fast::WaterWavesState& state = Fast::gWaterWaves;
    const float reach = WAVE_REACH * 0.4f; // They fade towards the edge of the map.
    if (!state.on || std::fabs(x - state.waves.x) > reach || std::fabs(z - state.waves.z) > reach) {
        return 0;
    }
    // The surface that is drawn may lie lower than where the game thinks it is.
    return std::any_of(state.lastHeights.begin(), state.lastHeights.end(),
                       [y](float height) { return height - y >= -WATER_BELOW && height - y <= WATER_ABOVE; });
}
