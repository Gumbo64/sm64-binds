#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
#include <emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/stack.h>
#include "engine/surface_load.h"
#include "game/area.h"
#include "gfx/gfx_vis.h"
#include <math.h>
#endif

#include "sm64.h"

#include "game/memory.h"
#include "audio/external.h"

#include "gfx/gfx_pc.h"
#include "gfx/gfx_opengl.h"
#include "gfx/gfx_direct3d11.h"
#include "gfx/gfx_direct3d12.h"
#include "gfx/gfx_dxgi.h"
#include "gfx/gfx_glx.h"
#include "gfx/gfx_sdl.h"
#include "gfx/gfx_dummy.h"

#include "audio/audio_api.h"
#include "audio/audio_wasapi.h"
#include "audio/audio_pulse.h"
#include "audio/audio_alsa.h"
#include "audio/audio_sdl.h"
#include "audio/audio_null.h"

#include "controller/controller_keyboard.h"
#include "controller/controller_recorded_tas.h"

#include "configfile.h"

#include "compat.h"

#define CONFIG_FILE "sm64config.txt"

OSMesg gMainReceivedMesg;
OSMesgQueue gSIEventMesgQueue;

s8 gResetTimer;
s8 gNmiResetBarsTimer;
s8 gDebugLevelSelect;
s8 gShowProfiler;
s8 gShowDebugText;

static struct AudioAPI *audio_api;
static struct GfxWindowManagerAPI *wm_api;
static struct GfxRenderingAPI *rendering_api;

extern void gfx_run(Gfx *commands);
extern void thread5_game_loop(void *arg);
extern void create_next_audio_buffer(s16 *samples, u32 num_samples);
void game_loop_one_iteration(void);

void dispatch_audio_sptask(UNUSED struct SPTask *spTask) {
}

void set_vblank_handler(UNUSED s32 index, UNUSED struct VblankHandler *handler, UNUSED OSMesgQueue *queue, UNUSED OSMesg *msg) {
}


static uint8_t inited = 0;

#ifdef HEADLESS_VERSION
#include <emscripten.h>

// Headless builds skip the display-list interpreter by default; its output
// is never read back by the game. Re-enable it to compare against a build
// that renders. While it is off, the render walk builds no display lists
// either (GEO_DRAW in rendering_graph_node.h).
int render_enabled = 0;

EMSCRIPTEN_KEEPALIVE void set_render_enabled(int t) {
    render_enabled = t;
}

#include "game/object_list_processor.h"

// Opt-in approximation for cheaper search frames; a frozen game no longer
// plays like the real one. 0 = off (exact), 1 = freeze every object except
// Mario and doors, via the game's own time stop.
static s32 sObjectFreezeMode = 0;
static s32 sObjectsEverFrozen = 0;

EMSCRIPTEN_KEEPALIVE void set_object_freeze(int mode) {
    sObjectFreezeMode = mode;
    sObjectsEverFrozen |= mode != 0;
}

// Nonzero once objects have been frozen: the game is approximate from then
// on, even if freezing is switched off again.
EMSCRIPTEN_KEEPALIVE int objects_ever_frozen(void) {
    return sObjectsEverFrozen;
}
#endif

#include "game/game_init.h" // for gGlobalTimer

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
WEBGL_STORAGE int sInVisPass, sVisFreecamEnabled;
WEBGL_STORAGE uint8_t sVisColMode, sVisColFlags, sVisHitboxes, sVisInfiniteDraw;
WEBGL_STORAGE float sVisOpacity = 1.0f;
static WEBGL_STORAGE uint8_t sVisOpacitySet;
WEBGL_STORAGE float sFreecamPos[3], sFreecamFocus[3];
WEBGL_STORAGE int16_t sFreecamRoll;

// This pointer, unlike viewer options, belongs to the submitted game frame.
// It is restored with the display list on raw seeks and null at portable boot.
static Gfx *sSubmittedList;

static int vis_has_terrain(void) {
    // On unload and in terrainless menus the old partition heads can still
    // point into the previous area's released surface pools.
    return gCurrentArea && gCurrentArea->terrainData;
}

int vis_collision_enabled(void) {
    return sVisColMode != VIS_NORMAL && sVisOpacity > 0.005f && vis_has_terrain();
}

int vis_enabled(void) {
    return sVisFreecamEnabled || sVisInfiniteDraw || vis_collision_enabled() || sVisHitboxes
           || vis_trail_enabled();
}

// The display-list interpreter has large temporary texture conversion arrays.
// Give *both* paths their own stack so even dead bytes in the game's 64 KiB
// stack are independent of which textures came into view. No snapshot copies.
static WEBGL_STORAGE uint8_t sRenderStack[128 * 1024] __attribute__((aligned(16)));
extern void _emscripten_stack_restore(uintptr_t sp);

static void submit_frame(Gfx *commands, int visual) {
    uintptr_t gameStack = emscripten_stack_get_current();
    _emscripten_stack_restore((uintptr_t) (sRenderStack + sizeof(sRenderStack)));
    if (visual) {
        sInVisPass = 1;
        sm64_vis_render_frame(commands);
        sInVisPass = 0;
    } else {
        gfx_run(commands);
    }
    _emscripten_stack_restore(gameStack);
}
#endif

void exec_display_list(struct SPTask *spTask) {
    if (!inited) {
        return;
    }
#ifdef HEADLESS_VERSION
    if (!render_enabled) {
        return;
    }
#endif
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    // With USE_SYSTEM_MALLOC the one-command pool branches to the first
    // chunk. Keep that chunk, never the pool, for paused presentation.
    Gfx *commands = (Gfx *) spTask->task.t.data_ptr;
    sSubmittedList = (Gfx *) commands->words.w1;
    if (!vis_enabled()) {
        submit_frame(commands, 0);
    }
#else
    gfx_run((Gfx *)spTask->task.t.data_ptr);
#endif
}

// #define printf

#ifdef VERSION_EU
#define SAMPLES_HIGH 656
#define SAMPLES_LOW 640
#else
#define SAMPLES_HIGH 544
#define SAMPLES_LOW 528
#endif

#ifdef HEADLESS_VERSION
// Nothing plays the audio in a headless build, so don't synthesise it.
static int audio_enabled = 0;
#else
static int audio_enabled = 1;
#endif

void produce_one_frame(void) {
#ifdef HEADLESS_VERSION
    // Reasserted every frame: dialogs, doors and star dances end time stop.
    if (sObjectFreezeMode == 1) {
        gTimeStopState |= TIME_STOP_ENABLED | TIME_STOP_ACTIVE;
    }
#endif
    gfx_start_frame();
    game_loop_one_iteration();
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (vis_enabled()) {
        submit_frame(sSubmittedList, 1);
    }
#endif
    
    if (audio_enabled) {
        int samples_left = audio_api->buffered();
        u32 num_audio_samples = samples_left < audio_api->get_desired_buffered() ? SAMPLES_HIGH : SAMPLES_LOW;
        //printf("Audio samples: %d %u\n", samples_left, num_audio_samples);
        s16 audio_buffer[SAMPLES_HIGH * 2 * 2];
        for (int i = 0; i < 2; i++) {
            /*if (audio_cnt-- == 0) {
                audio_cnt = 2;
            }
            u32 num_audio_samples = audio_cnt < 2 ? 528 : 544;*/
            create_next_audio_buffer(audio_buffer + i * (num_audio_samples * 2), num_audio_samples);
        }
        // printf("Audio samples before submitting: %d\n", audio_api->buffered());
        audio_api->play((u8 *)audio_buffer, 2 * num_audio_samples * 4);
    }

    gfx_end_frame();
}

static void save_config(void) {
    configfile_save(CONFIG_FILE);
}

static void on_fullscreen_changed(bool is_now_fullscreen) {
    configFullscreen = is_now_fullscreen;
}

void nothing() {}

#include <stdio.h>
void main_func() {
#ifdef USE_SYSTEM_MALLOC
    main_pool_init();
    gGfxAllocOnlyPool = alloc_only_pool_init_draw();
#else
    static u64 pool[0x165000/8 / 4 * sizeof(void *)];
    main_pool_init(pool, pool + sizeof(pool) / sizeof(pool[0]));
#endif
    gEffectsMemoryPool = mem_pool_init(0x4000, MEMORY_POOL_LEFT);

    // configfile_load(CONFIG_FILE);
    // atexit(save_config);
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    emscripten_set_main_loop(nothing, 0, 0);
#endif
#if defined(HEADLESS_VERSION)
    rendering_api = &gfx_dummy_renderer_api;
    wm_api = &gfx_dummy_wm_api;
#else
#if defined(ENABLE_DX12)
    rendering_api = &gfx_direct3d12_api;
    wm_api = &gfx_dxgi_api;
#elif defined(ENABLE_DX11)
    rendering_api = &gfx_direct3d11_api;
    wm_api = &gfx_dxgi_api;
#elif defined(ENABLE_OPENGL)
    rendering_api = &gfx_opengl_api;
    #if defined(__linux__) || defined(__BSD__)
        wm_api = &gfx_glx;
    #else
        wm_api = &gfx_sdl;
    #endif
#endif
#endif
    gfx_init(wm_api, rendering_api, "Super Mario 64 PC-Port", configFullscreen, 1);
    
    wm_api->set_fullscreen_changed_callback(on_fullscreen_changed);
    wm_api->set_keyboard_callbacks(keyboard_on_key_down, keyboard_on_key_up, keyboard_on_all_keys_up);

#if defined(HEADLESS_VERSION)
    rendering_api = &gfx_dummy_renderer_api;
    wm_api = &gfx_dummy_wm_api;
#else
#if HAVE_WASAPI
    if (audio_api == NULL && audio_wasapi.init()) {
        audio_api = &audio_wasapi;
    }
#endif
#if HAVE_PULSE_AUDIO
    if (audio_api == NULL && audio_pulse.init()) {
        audio_api = &audio_pulse;
    }
#endif
#if HAVE_ALSA
    if (audio_api == NULL && audio_alsa.init()) {
        audio_api = &audio_alsa;
    }
#endif
#ifdef TARGET_WEB
    if (audio_api == NULL && audio_sdl.init()) {
        audio_api = &audio_sdl;
    }
#endif
#endif
    if (audio_api == NULL) {
        audio_api = &audio_null;
    }

    audio_init();
    sound_init();

    thread5_game_loop(NULL);

    inited = 1;
}

int main() {
    main_func();
}


// EXPORTED FUNCTIONS

// main_func
// 

#include "game/level_update.h"
#include "game/camera.h"

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
EMSCRIPTEN_KEEPALIVE void vis_set_infinite_draw(int enabled) {
    sVisInfiniteDraw = enabled != 0;
}

EMSCRIPTEN_KEEPALIVE void vis_set_freecam(int enabled, float px, float py, float pz,
                                         float fx, float fy, float fz, int roll) {
    sVisFreecamEnabled = enabled && isfinite(px) && isfinite(py) && isfinite(pz)
                                && isfinite(fx) && isfinite(fy) && isfinite(fz);
    if (!sVisFreecamEnabled) return;
    // mtxf_lookat needs a nonzero horizontal component, even looking down.
    if (px == fx && pz == fz) fz -= 0.01f;
    sFreecamPos[0] = px;
    sFreecamPos[1] = py;
    sFreecamPos[2] = pz;
    sFreecamFocus[0] = fx;
    sFreecamFocus[1] = fy;
    sFreecamFocus[2] = fz;
    sFreecamRoll = (s16) roll;
}

EMSCRIPTEN_KEEPALIVE void vis_set_options(int col_mode, int col_flags, int show_hitboxes) {
    sVisColMode = col_mode == VIS_COLLISION || col_mode == VIS_OVERLAY ? col_mode : VIS_NORMAL;
    sVisColFlags = col_flags & 15;
    sVisHitboxes = show_hitboxes != 0;
    // Legacy callers request a fixed overlay with mode 2. Once a slider
    // supplies an opacity it takes precedence in both nonzero modes.
    if (!sVisOpacitySet) sVisOpacity = sVisColMode == VIS_OVERLAY ? 108.0f / 255.0f : 1.0f;
}

EMSCRIPTEN_KEEPALIVE void vis_set_opacity(float alpha) {
    sVisOpacity = fmaxf(0.0f, fminf(alpha, 1.0f));
    sVisOpacitySet = 1;
}

EMSCRIPTEN_KEEPALIVE float vis_get_min_y(void) {
    if (!vis_has_terrain()) return -11000.0f;
    // lowerY includes the engine's collision margin. Read all three real
    // vertices instead, independent of filters, camera and moving objects.
    int minimum = INT16_MAX + 1;
    for (int z = 0; z < NUM_CELLS; ++z) {
        for (int x = 0; x < NUM_CELLS; ++x) {
            const struct SurfaceNode *cell = gStaticSurfacePartition[z][x];
            for (int kind = 0; kind < 3; ++kind) {
                for (const struct SurfaceNode *n = cell[kind].next; n; n = n->next) {
                    const struct Surface *s = n->surface;
                    if (!s) continue;
                    if (s->vertex1[1] < minimum) minimum = s->vertex1[1];
                    if (s->vertex2[1] < minimum) minimum = s->vertex2[1];
                    if (s->vertex3[1] < minimum) minimum = s->vertex3[1];
                }
            }
        }
    }
    return minimum > INT16_MAX ? -11000.0f : fminf(minimum, -1000.0f);
}

EMSCRIPTEN_KEEPALIVE float *vis_get_lakitu_camera(void) {
    static WEBGL_STORAGE float camera[7];
    for (int i = 0; i < 3; ++i) {
        camera[i] = gLakituState.pos[i];
        camera[i + 3] = gLakituState.focus[i];
    }
    camera[6] = gLakituState.roll;
    return camera;
}

EMSCRIPTEN_KEEPALIVE void vis_rerender(void) {
    // Do not poll SDL, latch input, tick audio or enter the level script.
    if (inited && !sInVisPass) {
        submit_frame(sSubmittedList, 1);
        gfx_end_frame();
    }
}
#endif


// #include "controller/controller.h"

// wasmtime rust only allows 32 and 64 for some reason.
void step_game(int button, int stick_x, int stick_y) {
    set_tas_controller(button, stick_x, stick_y);
    produce_one_frame();
}

void set_audio_enabled(int t) {
    audio_enabled = t;
}

struct MarioState *get_mario_state() {
    return gMarioState;
}

// just make them all s32, something wrong with reading otherwise
struct GameState {
    s32 numStars;
    Vec3f pos;
    Vec3f vel;
    Vec3f lakituPos;
    s32 lakituYaw;
    s32 inCredits;
    s32 courseNum;
    s32 actNum;
    s32 areaIndex;
    s32 levelNum;

    s32 lives;
    s32 coins;
    s32 health;
};

struct GameState *get_game_state() {
    static struct GameState info = {0};
    info.numStars = gMarioState->numStars;
    info.inCredits = gCurrCreditsEntry != NULL;
    info.courseNum = gCurrCourseNum;
    info.actNum = gCurrActNum;
    info.areaIndex = gCurrAreaIndex;
    info.lakituYaw = gLakituState.yaw;
    info.levelNum = gCurrLevelNum;

    info.lives = gMarioState->numLives;
    info.coins = gMarioState->numCoins;
    info.health = gMarioState->health;

    for (int i = 0; i < 3; i++) {
        info.pos[i] = gMarioState->pos[i];
        info.vel[i] = gMarioState->vel[i];
        info.lakituPos[i] = gLakituState.pos[i];
    }
    return &info;
}
