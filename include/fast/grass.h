#pragma once

// Grass that bends around whoever walks through it, sways in the wind and can be cut. DirectX 11 only, and only while
// rooms are kept on the graphics card; elsewhere there is none.
//
//   gfx_set_grass_floor(triangles, count);             when Link comes to another place
//   gfx_set_grass(&look, bodies, count);               before every picture, or nullptr for none
//   gfx_cut_grass(&cut);                               once for every stroke
//   gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_GRASS);   where it belongs: after everything solid, before the water
//
// Two things decide where it grows. The game says which floors sound like grass when one walks on them. Of those, only
// the parts that also look like grass get any: the renderer draws the ground of the rooms once from above, with all
// that is painted on it, and looks at its colours. So dirt paths, rocks and hay stay bare by themselves.
//
// The blades take their colour and light from the ground below them. Far away they get fewer, wider and lower until
// only the ground is left, which looks the same.
//
// How it is drawn: backends/gfx_direct3d11_grass.cpp and shaders/directx/grass.shader.hlsl.

#include <stddef.h>
#include <stdint.h>

#define GRASS_BODIES 24     // so many can stand in it at the same time
#define GRASS_CUTS 12       // so many strokes and blasts in a sixtieth of a second
#define GRASS_REACH 2048    // The grass around Link remembers what was done to it on a map so many units across
#define GRASS_USUAL 1850.0f // how far from the camera it grows if GrassLook::distance is 1

typedef struct GrassLook {
    double seconds; // the time in the game, which stands still while the game does
    float x, z;     // where Link is
    float height;   // 1 = usual, about 12 units
    float density;  // 1 = usual
    float distance; // 1 = usual
    float wind[2];  // where it blows to, along x and z. The length says how strongly, 1 = the usual breeze
} GrassLook;

#define GRASS_FLOOR_OTHER 0 // keeps the grass right below it away
#define GRASS_FLOOR_GROWS 1 // grass can grow here
#define GRASS_FLOOR_WATER 2 // the surface of water: nothing grows below it

// A piece of the floor
typedef struct GrassFloor {
    float corner[3][3];
    int32_t kind; // One of these:
} GrassFloor;

typedef struct GrassBody {
    int32_t id; // stays the same as long as the body exists
    float x, z;
    float radius;
    float touch; // how much of it is in the grass, 0 to 1
} GrassBody;

typedef struct GrassCut {
    double seconds;
    float from[2], to[2]; // x and z: a stroke cuts along this line, a blast is a place
    float radius;
    float blast; // 0 = a stroke; else the grass around it is blown away as well, 1 = by a bomb
} GrassCut;

#ifdef __cplusplus
extern "C" {
#endif

void gfx_set_grass(const GrassLook* look, const GrassBody* bodies, size_t count);
void gfx_set_grass_floor(const GrassFloor* triangles, size_t count);
void gfx_cut_grass(const GrassCut* cut);
// How long the graphics card needs for it, in milliseconds, 0 = unknown
float gfx_get_grass_time(void);

#ifdef __cplusplus
}

#include <vector>

namespace Fast {

// The map of the ground has a second layer: grass below grass, such as under an overhang.
constexpr int GRASS_LAYERS = 2;
constexpr float GRASS_BELOW = 48.0f; // A floor so far below another one with grass belongs to the second layer.

// Where the floor with grass lies, in squares
class GrassCells {
  public:
    static constexpr float SIZE = 128.0f;
    void Build(const std::vector<GrassFloor>& floor);
    // Only where it lies below other grass. all is what Build has made of the same floor.
    void BuildBelow(const std::vector<GrassFloor>& floor, const GrassCells& all);
    // Lowest and highest place with grass in this part of the world. False if there is none
    bool Find(float x0, float z0, float x1, float z1, float& lowest, float& highest) const;

  private:
    struct Cell {
        float lowest, highest; // the first is the higher one if there is no grass
    };
    void Clear();
    int mFirst[2] = {}, mCount[2] = {};
    std::vector<Cell> mCells;
};

// What the game has said, for the backend
struct GrassState {
    bool on = false;
    GrassLook look{};
    std::vector<GrassBody> bodies;
    std::vector<GrassCut> cuts;    // that the map doesn't have yet
    std::vector<GrassFloor> floor; // empty if nothing grows at this place
    GrassCells cells[GRASS_LAYERS];
    float lowest = 0.0f, highest = 0.0f; // of the floor with grass
    uint32_t floorVersion = 1;           // goes up with every change

    bool Grows() const {
        return on && !floor.empty();
    }
};
extern GrassState gGrass;

// A square of blades, the smallest ones close to the camera
constexpr int GRASS_LEVELS = 3;
constexpr int GRASS_SIDE = 16; // blades along each side of a square
struct GrassSquare {
    float x, z; // number of the first blade
    float step; // every how many blades there is one
    float level;
};
struct GrassView {
    float toPicture[4][4]; // x, y, z and w, each as dot(float4(world, 1), toPicture[i])
    float eye[3];
    float space;               // between two blades
    float reach[GRASS_LEVELS]; // how far each level goes
    float height;              // of the highest blades
};
// The squares that can be seen, by level, the nearest ones first
void FindGrassSquares(const GrassView& view, const GrassCells& cells,
                      std::vector<GrassSquare> (&squares)[GRASS_LEVELS]);

} // namespace Fast
#endif
