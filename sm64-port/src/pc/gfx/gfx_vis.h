#ifndef GFX_VIS_H
#define GFX_VIS_H

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
#include <stdint.h>
#include <PR/gbi.h>

// wasm-ld places .rodata.* between the game stack and .data. WebAssembly
// linear memory is writable here. Keep the WebGL context, its staging
// buffers and the viewer's camera together, outside the rewindable game.
// In particular, restoring a raw checkpoint must never rewind GL handles.
#define WEBGL_STORAGE __attribute__((section(".rodata.webgl")))

enum { VIS_FLOORS = 1, VIS_WALLS = 2, VIS_CEILINGS = 4, VIS_EDGES = 8 };
enum { VIS_NORMAL, VIS_COLLISION, VIS_OVERLAY };

// No-op tags occur only in the private master list. These are barriers
// between the sky, solid scene, translucent objects and HUD.
enum { VIS_WORLD = 0x56495301, VIS_BOXES, VIS_TRAIL, VIS_OCCLUDERS, VIS_DYNAMIC };

extern int sInVisPass, sVisFreecamEnabled;
extern uint8_t sVisColMode, sVisColFlags, sVisHitboxes, sVisInfiniteDraw;
extern float sVisOpacity;
extern float sFreecamPos[3], sFreecamFocus[3];
extern int16_t sFreecamRoll;

int vis_collision_enabled(void);
int vis_trail_enabled(void);
int vis_enabled(void);

static inline int vis_replace_terrain(void) {
    return sVisOpacity >= 0.995f && vis_collision_enabled();
}

void *sm64_vis_alloc(uint32_t size);
void sm64_vis_render_frame(Gfx *original);
const uint8_t *gfx_vis_collect(void);
void gfx_vis_draw(uint32_t tag, const float matrix[4][4], float aspect, int width, int height);
#else
#define WEBGL_STORAGE
#endif

#endif
