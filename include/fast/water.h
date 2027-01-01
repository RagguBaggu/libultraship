#pragma once

// Reflections on lakes, rivers and other water. DirectX 11 only, elsewhere water looks as it always does.
//
//   gfx_set_water(areas, count, &look);               before every picture, with count = 0 for none
//   gSPIceMirror(POLY_OPA_DISP++, ICE_MIRROR_START);  see ice_mirror.h, the water shows the same mirror image
//   gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_WATER);  before anything see-through is drawn
//
// The renderer finds the water by itself. The areas are where the game lets people swim. What is drawn there
// at the height of the surface is water, if it is see-through or if all of its textures move. Other shapes that aren't
// steep and have the same moving textures are water too, such as the slopes of a river between two level parts.
//
// All water shares one mirror image, for the height of which most can be seen. Where the water is higher, lower or not
// level, every pixel looks for its own reflection in that image.
//
// The game covers a whole lake with a texture that repeats every 100 to 200 units. With look.varied it is put together
// from pieces of the same texture at random places instead. They move with it, so the water flows as before.
//
// How it is drawn: backends/gfx_direct3d11_water.cpp and shaders/directx/water.shader.hlsl.

#include <stddef.h>
#include <stdint.h>

#define WATER_LEVEL 0.5f     // no more than this between the corners of a level triangle
#define WATER_ABOVE 3.0f     // a surface with moving textures lies between this far above the height of its area
#define WATER_BELOW 25.0f    // and this far below it
#define WATER_EXACT 1.5f     // the same for surfaces with textures that stay in place
#define WATER_MARGIN 60.0f   // how far water may reach beyond its area
#define WATER_CUT 4.0f       // so far below the surface the image still shows the banks, and so much further for every
#define WATER_CUT_AWAY 0.02f // unit that they are away. Ripples would show the sky where the banks meet the water
#define WATER_STEEPEST 0.75f // the y of the normal. What is steeper is a waterfall

typedef struct WaterArea {
    float x[2], z[2]; // from, to
    float height;
} WaterArea;

typedef struct WaterLook {
    float strength; // how clear the reflections are where one looks along the water, 0 to 1. Looking down it is weaker.
                    // 0: no reflections
    float ripples;  // how much the surface bends them, 0 = none, about 0.05
    double seconds; // time for what moves
    int varied;     // whether to hide that the textures repeat
} WaterLook;

#ifdef __cplusplus
extern "C" {
#endif

void gfx_set_water(const WaterArea* areas, size_t count, const WaterLook* look);
// The height of the mirror image that the water shows, for the last picture. 0: there was none
int gfx_get_water_mirror(float* height);

#ifdef __cplusplus
}

namespace Fast {

struct WaterCorner {
    float world[3];
    float ripples[2][2]; // places in the two layers of ripples, which move as the two textures do
    float normal[3];
    float strength; // 0 to 1
    float flow[2];  // where to and how fast the water carries its waves, along x and z in units of the world per second
};

// For a draw of water with look.varied
struct WaterTextures {
    bool on = false;
    int32_t moved[2][2]{}; // From time to time the game moves a texture back by whole repeats. So many it were so far
    bool operator==(const WaterTextures&) const = default;
};

struct WaterDraw {
    const WaterCorner* corners; // of triangles
    size_t count;
    bool opaque;  // more solid things may follow that the water shows
    float fog[2]; // of the N64: how it grows with the depth, and from where. Both 0 for none
    WaterLook look;
};

} // namespace Fast
#endif
