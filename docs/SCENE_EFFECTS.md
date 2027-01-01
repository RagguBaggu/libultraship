# Scene effects: shadows, light, reflections, water, fog and grass

These effects build on rooms that stay on the graphics card ([STATIC_GEOMETRY.md](STATIC_GEOMETRY.md)). The renderer
does the drawing. The game says where things are, with a few calls before every picture and a few commands in its
display lists. Without those calls and commands every picture is the same as before.

| Effect | What the game does | Header |
|---|---|---|
| Shadows of the sun or moon | sets a flag around rooms | `fast/lus_gbi.h`, `fast/sun_direction.h` |
| Torches light up rooms and characters, with shadows | hands over its lights | `fast/scene_light.h` |
| Light through windows | hands over the beams | `fast/scene_light.h` |
| Darker or brighter scenes, ambient level | two calls | `fast/scene_light.h` |
| Painted doors and blocks follow the light of the room | sets a flag around actors | `fast/painted_light.h` |
| Light that is added, for fire and sparks | a render mode | below |
| Mirror images on ice and polished floors | says where the floor is, two commands | `fast/ice_mirror.h` |
| Reflections on water | hands over its water boxes, two commands | `fast/water.h` |
| Waves, wakes and splashes | says who is in the water | `fast/water_waves.h` |
| Fog on the floor that is stirred | says where the floor is and who walks there | `fast/floor_fog.h` |
| Grass that bends and can be cut | says which floors have grass and who walks there | `fast/grass.h` |
| Rooms loaded ahead of time | names the rooms | `fast/scene_light.h` |
| Why a picture was late, in the log | marks the parts of its own work | `fast/game_parts.h` |

**Where they work:** DirectX 11. Elsewhere (OpenGL, GLES and WebGL, Metal) the calls and commands are accepted and do
nothing, apart from these: the brightness of a scene, the ambient level and painted actors work everywhere, added light
works with OpenGL and GLES, rooms are loaded ahead everywhere but in a browser, and the log is the same for all. Shadows
of the sun need a graphics card with feature level 10.1, the mirror, water, fog and grass need 11.0.

## One frame

The calls before the picture, in any order. A game that draws several pictures between two of its ticks calls them for
each picture, with places in between, so that everything glides:

```cpp
gfx_set_point_lights(lights, numLights);      // torches, flames, Navi
gfx_set_light_beams(beams, numBeams);         // windows; after gfx_set_point_lights
gfx_set_sun_direction(towardsSun);            // or NULL
gfx_floor_fog_set_area(0, &fog);              // each fog
gfx_floor_fog_stir(seconds, x, z, bodies, numBodies);
gfx_set_ice_mirror(&mirror);                  // or NULL
gfx_set_water(areas, numAreas, &waterLook);
gfx_set_water_waves(&waves);                  // or NULL
gfx_set_grass(&grassLook, walkers, numWalkers); // or NULL
window->DrawAndRunGraphicsCommands(commands, replacements);
```

The order in the display lists, here with the names of Ocarina of Time. Leave out what a scene doesn't have:

```c
// The camera is set, nothing is drawn yet.
gSPIceMirror(POLY_OPA_DISP++, ICE_MIRROR_START);  // for the mirror, water and grass: keeps what follows
gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_GRASS);
gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_WATER);

// sky, sun, then the rooms. Both lists:
gSPSetExtraGeometryMode(POLY_OPA_DISP++, G_EX_STATIC_GEOMETRY | G_EX_SUN_SHADOWS);
Room_Draw(...);
gSPClearExtraGeometryMode(POLY_OPA_DISP++, G_EX_STATIC_GEOMETRY | G_EX_SUN_SHADOWS);

gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_LAY);
gSPFloorFog(POLY_XLU_DISP++, 0);                  // each fog

// every actor, Link without the flag
gSPSetExtraGeometryMode(POLY_OPA_DISP++, G_EX_PAINTED_LIGHT);
actor->draw(actor, play);
gSPClearExtraGeometryMode(POLY_OPA_DISP++, G_EX_PAINTED_LIGHT);

gSPIceMirror(POLY_XLU_DISP++, ICE_MIRROR_DROPS);  // after the game's own effects
```

"Link" stands for the player all through the code: the maps of fog, waves and grass follow him. One unit is one unit of
the game's world, Link is about 60 of them tall.

## Shadows of the sun or moon

`G_EX_SUN_SHADOWS` beside `G_EX_STATIC_GEOMETRY` turns them on for rooms with lighting (`G_LIGHTING` and normals). Use
it under an open sky only. The brightest directional light from above casts them. They fall on rooms and on everybody in
them, and fade out when the light comes close to the horizon, where sun and moon change places.

- Everything in the room that writes its depth casts a shadow, and everything solid that an actor draws. Leaves that are
  drawn blended need the flag `G_EX_SUN_SHADOWS` of their own, because the renderer can't tell them from smoke.
- The game stores the direction of a light in whole numbers, so its sun moves in jumps. `gfx_set_sun_direction` tells
  the exact one, and the shadows glide.
- The dark patch under everybody should fade where there is a real shadow. Multiply its alpha by this:

  ```c
  (1.0f - gfx_sun_shadows_strength()) * (1.0f - gfx_point_light_shadows_strength(feet))
  ```

There are four maps of 4096 texels, each for a larger part of the scene with less detail. A map is kept until the sun,
the camera or a shape in it has moved far enough, which is why standing shadows cost little. What moves is drawn into
maps of its own in every frame. The maps of the sun take about 370 MB of video memory and those of torches about 200 MB,
both from the first time they are needed.

## Torches and other lights

Rooms get no point lights from the game, only characters do. `gfx_set_point_lights` gives them to both, for each pixel.
It works for rooms with normals and for rooms with painted light: for those the renderer makes the normals from their
shapes. The four lights that matter most cast shadows.

- A reach of 3.5 times the radius that the game has for a light looks right on rooms, and so does a colour that is
  brighter than the game's by the same factor. Let the brightness follow the game's flicker slowly, or a whole room
  jumps with it.
- Give a light that is inside Link, such as Navi when she hides, a negative number. It would throw everything into
  shadow.
- **Mark the game's own lights,** or characters are lit twice: where the game turns a point light into a direction for
  an actor (`Lights_BindPoint` in Ocarina of Time), set `light->l.pad3 = 'P'`, and set `pad3 = 0` for all others. The
  renderer leaves marked lights out while it has its own.

## Light through windows

In most scenes the light that falls through a window is painted: a bright pool on the floor, a shaft in the air.
`gfx_set_light_beams` tells where it really goes. Then it lights up everybody who steps into it, in the shape of the
window, and they throw a shadow into the pool. The beam draws nothing on the room itself, so the pool and the shaft
still have to be painted.

## Brightness and ambient level

`gfx_set_scene_brightness` scales the light that is painted on rooms, and `gfx_set_ambient_boost` lifts their dark
parts. Black stays black, because it hides the ends of passages, and windows stay bright. Rooms with `G_LIGHTING` follow
the lights that the game sets, so scale those in the game.

`G_EX_PAINTED_LIGHT` around an actor does the same for shapes of actors that have no lighting. Otherwise a door that is
painted white shines in a dark room. `fast/painted_light.h` says what to do with a part that should shine.

## Light that is added

Fire, sparks and beams look best when their colour is added to what is behind them. The renderer knows this blending
now. The render mode for it isn't one of the N64's usual ones:

```c
#define ADDED_LIGHT_MODE(cycle) \
    (Z_CMP | IM_RD | CVG_DST_SAVE | ZMODE_XLU | FORCE_BL | GBL_c##cycle(G_BL_CLR_IN, G_BL_A_IN, G_BL_CLR_MEM, G_BL_1))

gDPSetRenderMode(POLY_XLU_DISP++, G_RM_PASS, ADDED_LIGHT_MODE(2));
```

What is added is the colour times the alpha. Metal draws it as usual blending.

## Mirror images on floors

For a level floor, such as clear ice. While there is one, everything that is drawn after `ICE_MIRROR_START` with the
same camera is kept and drawn once more, upside down and at half the size. `ICE_MIRROR_LAY` lays that image over the
floor. The game skips actors outside the picture; those that only the floor shows have to be drawn too.

## Water

`gfx_set_water` takes the boxes in which the game lets people swim. The renderer finds the water in them, and also the
slopes of a river between two boxes, by its moving textures. It shows the same kind of mirror image, for one height: the
one where most water is in view. With `varied`, the texture of a lake is put together from pieces at random places, so
that one doesn't see it repeat.

**Waves:** `gfx_set_water_waves` says who is in the water, `gfx_hit_water` is for what falls in, and
`gfx_set_water_banks` for the walls and beaches that send waves back or let them run out. Where `gfx_water_shows_waves`
says yes, leave out the game's own rings.

## Fog on the floor

Each of up to 16 fogs lies on a grid of 128 x 128 cells. `gfx_floor_fog_set_ground` gives the height of the floor in
each cell and how much fog lies there, once. Let it thin out towards cells without fog, or it ends like a wall. Bodies
push it away and it flows back. Torches near it light it up.

## Grass

Grass grows where two things are true: the game says that the floor sounds like grass (`gfx_set_grass_floor`), and the
ground looks like it. The renderer draws the ground once from above for that. So paths, rocks and hay stay bare by
themselves. The rooms have to be drawn with `G_EX_STATIC_GEOMETRY`. `gfx_cut_grass` is for swords and bombs.

## Less waiting

- **Rooms ahead of time.** `gfx_load_ahead` loads a room and the rooms behind its doors in the background. Before, the
  first picture of a room waited for all of its textures.
- **Archives.** Many threads can load files at the same time now. They share one handle of an `.o2r` and take turns to
  get the packed data, and each unpacks its own. Opening more handles made the game wait for a quarter of a second with
  large archives.
- **Compiled shaders** are kept in `compiled-shaders.bin` beside the game (DirectX 11). It can be deleted at any time.
  Shaders with shadows and lights are compiled in the background, until then a shape is drawn without them.
- **The log** names every picture that took far longer than usual ("Slow picture: ..."), with what was new in it and the
  longest parts of the game's own work.

## A game that uses all of it

[Shipwright-Unbound](https://github.com/RagguBaggu/Shipwright-Unbound), a version of Ship of Harkinian: Unbound, has the
game's half with settings for the player. It builds on another version of Unbound, so its files have to be fitted to
yours.

| Where | What |
|---|---|
| `soh/soh/Enhancements/Graphics/RoomLights.cpp`, `WindowLight.cpp`, `SceneLight.cpp`, `SunDirection.cpp` | light |
| `soh/soh/Enhancements/Graphics/IceMirror.cpp`, `WaterReflections.cpp`, `WaterWaves.cpp`, `WaterBanks.cpp` | mirror images and water |
| `soh/soh/Enhancements/Graphics/FloorFog.cpp`, `FloorFogGround.cpp`, `Grass.cpp` | fog and grass |
| `soh/src/code/z_room.c`, `z_play.c`, `z_actor.c`, `z_lights.c` | the flags and the order in a frame |
| `soh/soh/OTRGlobals.cpp`, `RunCommands` | the calls before each picture |
| `unbound-docs` | how to place ice and fog, what the settings mean |

## Where the code is

| Where | What |
|---|---|
| `interpreter.cpp`, sections "Shadows of the sun or moon", "Torches and other lights on static runs", "Fog on the floor", "Mirror images on floors" | what is in view, where the maps go, which lights matter |
| `default.shader.hlsl` | light and shadows for each pixel |
| `gfx_direct3d11.cpp` | shadow maps, shaders in the background, `compiled-shaders.bin` |
| `gfx_direct3d11_ice_mirror.cpp`, `_water.cpp`, `_waves.cpp`, `_floor_fog.cpp`, `_grass.cpp` | one effect each, with a shader file of the same name in `shaders/directx` |
| `water_waves.cpp`, `grass.cpp` | the parts of them that don't need a graphics card |

The new shader files are packed into the archive of the port, like the others. If one is missing, or doesn't belong to
this version, the log says so and the effect is left out.

## If you change something

- The static vertex shaders and `GfxSpVertex` have to light a vertex in the same way, see STATIC_GEOMETRY.md.
- The constants in `gfx_rendering_api.h` are read by the shaders as arrays of `float4`. The list with their numbers is
  at the top of `default.shader.hlsl`.
- Write `[loop]` at loops in the shadow shaders. Unrolled, they take ten times as long to compile.
- Brightness over 1 has to be added after the colour combiner, which turns such values black.
