#pragma once

// Light and shadows on rooms and on everybody in them: torches, windows, the sun and the moon, and how bright the scene
// is. Torches, windows and shadows are DirectX 11 only. docs/SCENE_EFFECTS.md shows where in a frame the calls belong.
//
// All of it works on rooms that are drawn with G_EX_STATIC_GEOMETRY, see docs/STATIC_GEOMETRY.md. A game that calls
// none of these functions gets the same pictures as before.

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// The lights that shine on rooms, from now on. Every light has 8 values: its place in the world (x, y, z), how far it
// reaches, its colour (r, g, b), where 1 is about a torch, and a number above 0 that is its own as long as it exists,
// negative while it may not cast shadows. At most 32 lights. Call it before every picture, so that lights that move
// glide; with count = 0 for none.
void gfx_set_point_lights(const float* values, size_t count);

// Beams of light that come through windows, added to the lights that gfx_set_point_lights has just set: at most 12, and
// at most 32 together with those. They light what moves. On rooms, where their light is painted, they only leave out
// the shadows of what moves. Every beam has 18 values: the middle of the window (x, y, z), the way from there to its
// side, the way from there to its top, the direction the light goes in, how far it goes, its colour (r, g, b), a number
// like that of the other lights and never the same as one of them, and its shape: 0 square, 1 round, 2 a pointed arch,
// 3 a rose window.
void gfx_set_light_beams(const float* values, size_t count);

// Whether these lights cast shadows. Only the few that matter most do.
void gfx_set_point_light_shadows(bool on);

// How much brighter the dark parts of rooms without lighting get, 0 (not at all) to 1. What is painted black stays so.
void gfx_set_ambient_boost(float level);

// How bright the light is that is painted on rooms without lighting, 1 = as painted. The brightest spots, such as
// windows, keep their brightness.
void gfx_set_scene_brightness(float level);

// Games draw a dark patch under everybody. These two say how much of it is still needed: how strong the shadows of the
// sun or moon were in the last frame, and how clearly those of torches and other lights showed at this place.
// 0 (not at all) to 1.
float gfx_sun_shadows_strength(void);
float gfx_point_light_shadows_strength(const float position[3]);

// What the graphics card needs for a frame and, as part of that, for some of its parts, in milliseconds. 0 = unknown
void gfx_get_gpu_times(float* frame, float* shadow_maps, float* floor_fog, float* ice_mirror);

#ifdef __cplusplus
}

#include <string>
#include <vector>

// Loads these display lists and all files they use in the background, so that no picture has to wait for them: first
// those that are needed now, such as the room that Link enters, then the others, such as the rooms behind its doors.
// What is left of the last call is dropped. Does nothing in a browser, where there are no threads.
void gfx_load_ahead(const std::vector<std::string>& now, const std::vector<std::string>& later);
#endif
