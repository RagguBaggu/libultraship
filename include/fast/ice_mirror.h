#pragma once

// A level floor that shows a mirror image of the room and everyone in it, such as clear ice. DirectX 11 only, elsewhere
// the floor looks as it always does.
//
//   gfx_set_ice_mirror(&mirror);                     before every picture, or nullptr for none
//   gSPIceMirror(POLY_OPA_DISP++, ICE_MIRROR_START); when the camera is set, before anything else is drawn
//   gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_LAY);   after the rooms, before the see-through parts of actors
//
// What is drawn after the start with the same camera is kept and drawn once more, upside down and at half the size.
// ICE_MIRROR_LAY lays that image onto the floor. What comes after it, such as flames, shows up in the next image.
// Water shows the same image, see water.h.
//
// A large, flat, see-through sheet of the room that floats ICE_MIRROR_PAINTED above the mirror stands for a painted
// reflection. It is left out while there is a real one.
//
// How it is drawn: backends/gfx_direct3d11_ice_mirror.cpp and shaders/directx/ice_mirror.shader.hlsl.

#include <stdint.h>

#define OTR_G_ICE_MIRROR 0x4e

#define ICE_MIRROR_START 0
#define ICE_MIRROR_LAY 1
#define ICE_MIRROR_WATER 2 // see water.h
#define ICE_MIRROR_DROPS 3 // see water_waves.h
#define ICE_MIRROR_GRASS 4 // see grass.h

#define ICE_MIRROR_PAINTED 2.0f        // how far above the mirror a painted reflection is, give or take 0.5
#define ICE_MIRROR_PAINTED_SIZE 600.0f // how wide and deep it is at least. Smaller sheets are frost and signs
#define ICE_MIRROR_FLAT 6.0f           // what a room has below this height belongs to the floor and isn't mirrored
#define ICE_MIRROR_CUT 0.6f            // not the floor itself, nor what lies on it like the shadows of characters
#define ICE_MIRROR_ABOVE 0.75f         // the floor that shows the image lies between this far above the mirror
#define ICE_MIRROR_BELOW 8.0f          // and this far below it: clear ice may have stone under it

#define gSPIceMirror(pkt, step)                                    \
    {                                                              \
        Gfx* _g = (Gfx*)(pkt);                                     \
                                                                   \
        _g->words.w0 = (uintptr_t)(uint8_t)OTR_G_ICE_MIRROR << 24; \
        _g->words.w1 = (uintptr_t)(step);                          \
    }

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IceMirror {
    float x, y, z;    // the middle of the floor; y is the height of the mirror
    float radius;     // how far it reaches from there, 0 = everywhere at this height
    float strength;   // how clear the image is where one looks along the ice, 0 to 1. Looking down it is weaker
    float blur;       // for what is far behind the ice, 0 = sharp, about 0.04 is a lot
    float unevenness; // how much the ice bends the image, 0 = none, about 0.04
    float color[3];   // the image is multiplied by it
} IceMirror;

void gfx_set_ice_mirror(const IceMirror* mirror);

#ifdef __cplusplus
}

namespace Fast {

// What a backend needs for the mirror image. A place in the picture has the four numbers that the vertex shader puts
// out for it: x to the right, y up, z from 0 to w.
struct IceMirrorDraw {
    IceMirror mirror;
    float cut;     // The image shows nothing that is less than this above the mirror,
    float cutAway; // and so much further down for every unit that it is away.
    float eye[3];
    float height[4];       // how high it lies above the mirror: the dot product with this
    float overEye[4];      // the same for the height above the eye
    float up[4];           // what changes in the picture for each unit upwards
    float toWorld[4][4];   // world x, y, z and w, each as a dot product
    float toPicture[4][4]; // the way back: x, y, z and w in the picture, each as a dot product with float4(world, 1)
};

} // namespace Fast
#endif
