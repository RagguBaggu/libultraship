#pragma once

// Tells the log what the game itself did while a picture was late. A picture that took far longer than usual is written
// to the log ("Slow picture: ..."), with the longest of these parts. They can contain each other.
//
//     const double start = gfx_part_start();
//     KaleidoScopeCall_Update(play);
//     gfx_part_end("pause menu", NULL, start);
//
// Work on other threads and work for the picture itself isn't noted.

#ifdef __cplusplus
extern "C" {
#endif

double gfx_part_start(void);
// name: what exactly, for example the name of an actor. May be NULL. Both texts are copied.
void gfx_part_end(const char* part, const char* name, double start);

#ifdef __cplusplus
}
#endif
