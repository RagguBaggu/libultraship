#pragma once

// Where the sun stands, more exactly than the light of the game says it.
//
// The direction of a light has three whole numbers up to 120, so the game's sun moves in jumps of half a degree, two to
// five times a second. Its shadows would do the same.
#ifdef __cplusplus
extern "C" {
#endif

// Call before every picture. The direction is the way to the sun and has length 1, the moon stands on the other side.
// It counts for the light that has this direction, as far as whole numbers can say. NULL: use the light as it is.
void gfx_set_sun_direction(const float* direction);

#ifdef __cplusplus
}
#endif
