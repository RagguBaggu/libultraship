# Static geometry: rooms that stay on the GPU

## The problem

Fast3D plays back N64 display lists. For every frame it runs each vertex through `GfxSpVertex` (matrix, lighting, fog,
clipping flags) and each triangle through `GfxSpTri1` (state, culling, packing), and uploads the result. That is fine
for actors, but a large room is the same in every frame. In a scene with 240,000 triangles this took 13 ms of CPU time
per frame, while the GPU was waiting.

## The idea

A room's vertices and triangles don't change, only the state around them does: matrices, lights, fog, colours, textures
that scroll. So the vertices and triangles are uploaded once, and a vertex shader does the work of `GfxSpVertex`. All
other commands are still executed in every frame, exactly as before.

```
display list                              what happens under G_EX_STATIC_GEOMETRY

  G_SETCOMBINE, G_SETTIMG, ...            executed every frame, as always
  G_VTX_OTR_HASH   \
  G_TRI2            |  a run              first frame:  uploaded as one mesh
  G_VTX_OTR_HASH    |                     every frame:  one draw call, the commands are skipped
  G_TRI2, G_TRI1   /
  G_SETPRIMCOLOR, ...                     executed every frame, as always
  G_VTX_OTR_HASH   \  the next run
  G_TRI2           /
```

## How a game uses it

1. Set `G_EX_STATIC_GEOMETRY` before drawing what never changes, and clear it afterwards:

   ```c
   gSPSetExtraGeometryMode(POLY_OPA_DISP++, G_EX_STATIC_GEOMETRY);
   // draw the room
   gSPClearExtraGeometryMode(POLY_OPA_DISP++, G_EX_STATIC_GEOMETRY);
   ```

2. If something changes such a display list or its vertices in place, report it:
   `Interpreter::StaticGeometryChanged(data, size)`. It may be called from any thread. Resources that are unloaded report
   themselves.

Everything without the flag takes the path it always took.

## One frame

1. `Run` calls `DropChangedStaticRuns`, which frees the meshes of everything that was reported since the last frame.
2. A vertex load under the flag asks `DrawStaticRun`.
3. `DrawStaticRun` looks the run up by the address of its first command (and the texture scale, which is part of the
   mesh). The first time, `BuildStaticRun` reads the commands up to the next one that is neither a vertex load nor a
   triangle, and uploads the mesh.
4. If the bounding box is in view, `PrepareTriState` selects shader, textures and blending as for any other triangle,
   `FillStaticConstants` collects the values of this frame, and the backend draws the mesh.
5. The display list continues after the run.

## The parts

| Where | What |
|---|---|
| `interpreter.cpp`, "Static geometry" | finding, building, drawing and dropping runs |
| `StaticMeshVertex`, `StaticMeshConstants` in `gfx_rendering_api.h` | what the shader gets for each vertex and for each draw |
| `CreateStaticMesh`, `DrawStaticMesh`, `DeleteStaticMesh` | the backend's side, in `gfx_opengl.cpp` and `gfx_direct3d11.cpp` |
| `STATIC_VERTEX_SHADER` in `default.shader.glsl`, `VSStatic` in `default.shader.hlsl` | `GfxSpVertex` and `PackVertex` as a vertex shader |

The fragment shader is the same one that all other triangles use. Only the vertex shader is replaced, and it is compiled
the first time a material is drawn this way.

If you change `GfxSpVertex` or `PackVertex`, change `FillStaticConstants` and both static vertex shaders too.

## What still takes the old path

- Everything without the flag, such as actors.
- Backends without `SupportsStaticMeshes`: Metal, GLES and WebGL (they lack clip distances or weren't written yet).
- Custom shaders, because they bring their own vertex shader.
- Texture coordinates made from normals (`G_TEXTURE_GEN`), point lights in the microcode, more than eight lights.
- Runs with vertices that don't come from a resource, and materials that depend on the LOD fraction.

`DrawStaticRun` returns false for these, before it has changed anything, and the commands run as usual.

## Why some things look odd

- **Even a run of one triangle becomes a mesh.** CPU and GPU round depth slightly differently. Two layers in the same
  plane, such as a decal on a wall, only stay in order if both are drawn the same way.
- **`invariant gl_Position` and the same formula in every material** are there for the same reason.
- **The far plane is a clip distance.** Depth is clamped, not clipped, so the shader has to leave out what lies behind
  the far plane. `GfxSpVertex` did that with a clipping flag.
- **Colours and fog are rounded down in the shader**, because `GfxSpVertex` stores them as whole numbers.
- **Skipped vertices.** A display list may load vertices, change the state and only then draw with them. When a triangle
  needs a vertex that a static run skipped, `LoadSkippedVertices` loads it and takes that run off the GPU.

## Also in this change

- `GfxSpTri1` used to derive the shader, textures and sizes again for every triangle, and packed each vertex once per
  triangle that uses it. `PrepareTriState` now does the first once per run, and `mPackedVertices` keeps the second. This
  helps everything that is not static, too.
- The depth function depends on the decal mode, but wasn't set again when only the decal mode changed.

## What builds on this

Shadows, torches, reflections, water, fog and grass: [SCENE_EFFECTS.md](SCENE_EFFECTS.md).
