#pragma once

#include <Arduino.h>

#if __has_include("display_config.h")
#include "display_config.h"     // ESP32-P4: the map directions can be set there
#endif

#ifndef MAP_Y_DOWN
#define MAP_Y_DOWN      1       // 1: +Y points to the operator (front), drawn downwards; 0: +Y upwards
#endif
#ifndef MAP_X_LEFT
#define MAP_X_LEFT      1       // 1: +X points to the left (seen from the front), 0: +X to the right
#endif

// What has been burned/cut: the tool path while the spindle/laser was on, in machine coordinates.

struct map_view_t {
    float x0, y0;       // machine position (mm) of the left/bottom edge
    float scale;        // pixels per mm
    int w, h;           // pixels
    bool d3;            // oblique 3D view of the preview depth map (PREVIEW_3D), no machine positions
};

void map_init (void);
void map_record (void);                 // call for each new status line
bool map_zoom_moved (void);              // the empty zoom view follows the tool: it moved since the last render
bool map_changed (void);                // something new to draw since the last render
void map_extent (float *x0, float *y0, float *x1, float *y1);
void map_view_full (map_view_t *v, int w, int h);
void map_view_zoom (map_view_t *v, int w, int h);
void map_view_preview (map_view_t *v, int w, int h);   // fits the G-code preview, full view without one
void map_view_3d (map_view_t *v, int w, int h);        // 3D view of the preview depth map
// the tool drawn into the 3D view (work position, diameter in mm), applies to the next render
void map_3d_tool (bool on, float wx, float wy, float wz, float d);
void map_render (uint16_t *buf, const map_view_t *v, bool fine_grid);

// Render in a task on core 0, so the main loop goes on meanwhile (a render takes up to some 100 ms).
// start: false while a render is still running; shown is the buffer on the screen (or NULL), the render is
// compared with it. done: the tag of a finished render, its view and the changed pixels (x2 < x1: none), else -1.
struct map_area_t {
    int x1, y1, x2, y2;
};

bool map_render_start (uint16_t *buf, const uint16_t *shown, const map_view_t *v, bool fine_grid, int tag);
int map_render_done (map_view_t *v, map_area_t *changed_area);
bool map_render_busy (void);
uint32_t map_stack_free (void);         // smallest free stack of the render task so far (bytes, 0 = not started)
void map_render_wait (void);            // before a render buffer is freed
bool map_to_px (const map_view_t *v, float mx, float my, int *px, int *py);
