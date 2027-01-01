#pragma once

// For gSPSetExtraGeometryMode, on shapes that move: doors, blocks, platforms and everything else that an actor draws.
// If such a shape has no lighting (G_LIGHTING), the colours of its vertices are light that somebody painted on it. With
// this flag it gets darker and brighter with the scene, and torches and windows light it up, like the room around it.
//
// Only solid things: those that write their depth, and decals on them. Fire, smoke and glows stay as they are. The game
// sets this for every actor except Link, so an actor that has a solid part which shines by itself clears it first:
//
//     gSPClearExtraGeometryMode(POLY_OPA_DISP++, G_EX_PAINTED_LIGHT);
//     gSPDisplayList(POLY_OPA_DISP++, glowingPart);
//     gSPSetExtraGeometryMode(POLY_OPA_DISP++, G_EX_PAINTED_LIGHT);
//
// Shapes that stand still and are painted together with a room take G_EX_STATIC_GEOMETRY instead. There the brightest
// colours keep their brightness, because they are windows.
#define G_EX_PAINTED_LIGHT 0x00000010

// The same for see-through shapes that are no light, such as the bars of a door, whose gaps are see-through. Only
// around those: the renderer can't tell them from smoke.
#define G_EX_PAINTED_LIGHT_SEE_THROUGH 0x00000020
