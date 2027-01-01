#pragma once

// Fog that lies on the floor of a room and is stirred by whatever moves through it. DirectX 11 only, elsewhere there is
// no fog.
//
//   gfx_floor_fog_set_ground(area, cells);   once, when the floor of the room is known
//   gfx_floor_fog_set_area(area, &fog);      before every picture
//   gfx_floor_fog_stir(...);                 before every picture
//   gSPFloorFog(POLY_XLU_DISP++, area);      where the fog belongs: after everything solid, before flames and smoke
//
// How it is drawn: shaders/directx/floor_fog.shader.hlsl.

#include <stddef.h>
#include <stdint.h>

#define FLOOR_FOG_AREAS 16   // so many of them at the same time, also in different rooms: Link sees two at a door
#define FLOOR_FOG_CELLS 128  // the floor is known on a grid of so many cells across and along
#define FLOOR_FOG_BODIES 12  // so many things can stir it
#define FLOOR_FOG_LAMPS 8    // so many torches and other lights shine on it
#define FLOOR_FOG_MAP 256    // the map of what is stirred: texels across
#define FLOOR_FOG_REACH 1400 // and units of the world across, with Link in the middle

#define OTR_G_FLOOR_FOG 0x4d

#define gSPFloorFog(pkt, area)                                    \
    {                                                             \
        Gfx* _g = (Gfx*)(pkt);                                    \
                                                                  \
        _g->words.w0 = (uintptr_t)(uint8_t)OTR_G_FLOOR_FOG << 24; \
        _g->words.w1 = (uintptr_t)(area);                         \
    }

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FloorFogArea {
    float x, z;            // corner of the grid with the smallest x and z
    float width, depth;    // of the grid, along x and z
    float lowest, highest; // floor in it
    float height;          // of the fog over the floor, 40 reaches Link's hips
    float density;         // how much one unit of thick fog hides, about 0.06
    float light[3];        // how bright and in which colour the room lights it, 1 = as the light painted on rooms does
} FloorFogArea;

typedef struct FloorFogBody {
    int32_t id; // stays the same as long as the body exists
    float x, z;
    float speedX, speedZ; // in units per second
    float radius;
    float touch; // how much of it is in the fog, 0 to 1
} FloorFogBody;

// For every cell, x first: the height of the floor, and how much of the fog lies there, 0 to 1.
void gfx_floor_fog_set_ground(int32_t area, const float (*cells)[2]);
void gfx_floor_fog_set_area(int32_t area, const FloorFogArea* fog);
// seconds: the time in the game, which stands still while the game does. x and z: where Link is.
void gfx_floor_fog_stir(double seconds, float x, float z, const FloorFogBody* bodies, size_t count);

#ifdef __cplusplus
}

#include <array>
#include <vector>

namespace Fast {

struct FloorFogGround {
    std::vector<std::array<float, 2>> cells;
    uint32_t version = 0; // goes up with every change
};

// What a backend needs to draw the fog of one area
struct FloorFogDraw {
    int area;
    const FloorFogArea* fog;
    const FloorFogGround* ground;
    float light[3]; // of the room, with the brightness of the scene
    // World x, y, z and w of a place in the picture, each as dot(float4(x, y, depth, 1), toWorld[i]): x and y go from
    // -1 to 1, up and to the right
    float toWorld[4][4];
    float eye[3];
    float part[4]; // of the view where it can be seen, 0 to 1: left, top, right, bottom
    int numLamps;
    float lamps[FLOOR_FOG_LAMPS][4];      // place and reach
    float lampColors[FLOOR_FOG_LAMPS][3]; // 1 = about a torch
    // For the map of what is stirred
    double seconds;
    float here[2];
    const std::vector<FloorFogBody>* bodies;
};

} // namespace Fast
#endif
