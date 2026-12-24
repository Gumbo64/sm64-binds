#include <PR/ultratypes.h>

#include "area.h"
#include "engine/geo_layout.h"
#include "engine/math_util.h"
#include "engine/surface_collision.h"
#include "game_init.h"
#include "gfx_dimensions.h"
#include "main.h"
#include "memory.h"
#include "object_list_processor.h"
#include "print.h"
#include "rendering_graph_node.h"
#include "shadow.h"
#include "sm64.h"

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
#include <stdlib.h>
#include <string.h>
#include <emscripten/html5.h>
#include "behavior_data.h"
#include "hud.h"
#include "level_geo.h"
#include "level_table.h"
#include "model_ids.h"
#include "object_helpers.h"
#include "pc/gfx/gfx_pc.h"
#include "pc/gfx/gfx_vis.h"
#include "skybox.h"
#endif

/**
 * This file contains the code that processes the scene graph for rendering.
 * The scene graph is responsible for drawing everything except the HUD / text boxes.
 * First the root of the scene graph is processed when geo_process_root
 * is called from level_script.c. The rest of the tree is traversed recursively
 * using the function geo_process_node_and_siblings, which switches over all
 * geo node types and calls a specialized function accordingly.
 * The types are defined in engine/graph_node.h
 *
 * The scene graph typically looks like:
 * - Root (viewport)
 *  - Master list
 *   - Ortho projection
 *    - Background (skybox)
 *  - Master list
 *   - Perspective
 *    - Camera
 *     - <area-specific display lists>
 *     - Object parent
 *      - <group with 240 object nodes>
 *  - Master list
 *   - Script node (Cannon overlay)
 *
 */

s16 gMatStackIndex;
Mat4 gMatStack[32];
Mtx *gMatStackFixed[32];

/**
 * Animation nodes have state in global variables, so this struct captures
 * the animation state so a 'context switch' can be made when rendering the
 * held object.
 */
struct GeoAnimState {
    /*0x00*/ u8 type;
    /*0x01*/ u8 enabled;
    /*0x02*/ s16 frame;
    /*0x04*/ f32 translationMultiplier;
    /*0x08*/ u16 *attribute;
    /*0x0C*/ s16 *data;
};

// For some reason, this is a GeoAnimState struct, but the current state consists
// of separate global variables. It won't match EU otherwise.
struct GeoAnimState gGeoTempState;

u8 gCurAnimType;
u8 gCurAnimEnabled;
s16 gCurrAnimFrame;
f32 gCurAnimTranslationMultiplier;
u16 *gCurrAnimAttribute;
s16 *gCurAnimData;

struct AllocOnlyPool *gDisplayListHeap;

struct RenderModeContainer {
    u32 modes[8];
};

/* Rendermode settings for cycle 1 for all 8 layers. */
struct RenderModeContainer renderModeTable_1Cycle[2] = { { {
    G_RM_OPA_SURF,
    G_RM_AA_OPA_SURF,
    G_RM_AA_OPA_SURF,
    G_RM_AA_OPA_SURF,
    G_RM_AA_TEX_EDGE,
    G_RM_AA_XLU_SURF,
    G_RM_AA_XLU_SURF,
    G_RM_AA_XLU_SURF,
    } },
    { {
    /* z-buffered */
    G_RM_ZB_OPA_SURF,
    G_RM_AA_ZB_OPA_SURF,
    G_RM_AA_ZB_OPA_DECAL,
    G_RM_AA_ZB_OPA_INTER,
    G_RM_AA_ZB_TEX_EDGE,
    G_RM_AA_ZB_XLU_SURF,
    G_RM_AA_ZB_XLU_DECAL,
    G_RM_AA_ZB_XLU_INTER,
    } } };

/* Rendermode settings for cycle 2 for all 8 layers. */
struct RenderModeContainer renderModeTable_2Cycle[2] = { { {
    G_RM_OPA_SURF2,
    G_RM_AA_OPA_SURF2,
    G_RM_AA_OPA_SURF2,
    G_RM_AA_OPA_SURF2,
    G_RM_AA_TEX_EDGE2,
    G_RM_AA_XLU_SURF2,
    G_RM_AA_XLU_SURF2,
    G_RM_AA_XLU_SURF2,
    } },
    { {
    /* z-buffered */
    G_RM_ZB_OPA_SURF2,
    G_RM_AA_ZB_OPA_SURF2,
    G_RM_AA_ZB_OPA_DECAL2,
    G_RM_AA_ZB_OPA_INTER2,
    G_RM_AA_ZB_TEX_EDGE2,
    G_RM_AA_ZB_XLU_SURF2,
    G_RM_AA_ZB_XLU_DECAL2,
    G_RM_AA_ZB_XLU_INTER2,
    } } };

struct GraphNodeRoot *gCurGraphNodeRoot = NULL;
struct GraphNodeMasterList *gCurGraphNodeMasterList = NULL;
struct GraphNodePerspective *gCurGraphNodeCamFrustum = NULL;
struct GraphNodeCamera *gCurGraphNodeCamera = NULL;
struct GraphNodeObject *gCurGraphNodeObject = NULL;
struct GraphNodeHeldObject *gCurGraphNodeHeldObject = NULL;
u16 gAreaUpdateCounter = 0;

#ifdef F3DEX_GBI_2
LookAt lookAt;
#endif

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
// The authentic walk consumes throwMatrix and runs scripts which can move
// held objects, animate paintings, allocate particles, etc. Keep references
// to the outputs with the frame, including in raw seek checkpoints. They
// live until select_gfx_pool on the next step. No script needs to tick twice.
struct PresentedList {
    const struct GraphNode *node;
    struct GraphNodeObject *object;
    Gfx *list;
    s16 layer;
};

static struct {
    Gfx *hud;
    Mat4 *transforms[OBJECT_POOL_CAPACITY];
    struct PresentedList generated[OBJECT_POOL_CAPACITY + 128];
    int count;
} sFrame;

static void vis_record_list(const struct GraphNode *node, Gfx *list, s16 layer) {
    if (sFrame.count < (int) ARRAY_COUNT(sFrame.generated)) {
        sFrame.generated[sFrame.count++] = (struct PresentedList) {
            node, gCurGraphNodeObject, list, layer
        };
    }
}

static const struct PresentedList *vis_frame_list(const struct GraphNode *node) {
    for (int i = 0; i < sFrame.count; i++) {
        const struct PresentedList *draw = &sFrame.generated[i];
        if (draw->node == node && draw->object == gCurGraphNodeObject) return draw;
    }
    return NULL;
}

static WEBGL_STORAGE struct {
    Gfx master[16384];
    u8 arena[2 * 1024 * 1024];
    u32 used;
    Mat4 matrices[32];
    Mtx *fixed[32];
    Mtx *view;
    Mat4 *objectTransform;
    Gfx *particles;
} sVisGfxPool;

void *sm64_vis_alloc(u32 size) {
    u32 offset = sVisGfxPool.used;
    size = (size + 7) & ~7u;
    if (size > sizeof(sVisGfxPool.arena) - offset) abort();
    sVisGfxPool.used += size;
    return sVisGfxPool.arena + offset;
}

// The real camera node retains its pointer into gMatStack across frames.
#define gMatStack (sInVisPass ? sVisGfxPool.matrices : gMatStack)
#define gMatStackFixed (sInVisPass ? sVisGfxPool.fixed : gMatStackFixed)

static int vis_object_slot(struct Object *obj) {
    uintptr_t offset = (uintptr_t) obj - (uintptr_t) gObjectPool;
    return offset < sizeof(*obj) * OBJECT_POOL_CAPACITY ? (int) (offset / sizeof(*obj)) : -1;
}

// Only the viewer's scratch lists carry an owner. Keep the game's display
// list nodes (including those in portable states) exactly as they were.
struct VisDisplayList {
    struct DisplayListNode node;
    int slot;
};

static int vis_level_geometry(const struct Object *obj) {
    // Terrain presets such as the castle spires are ordinary object nodes.
    // Leave trees, doors and actors, even other static props, alone.
    if (obj->behavior != bhvStaticObject || !obj->header.gfx.sharedChild) return FALSE;
    for (int i = MODEL_LEVEL_GEOMETRY_03; i <= MODEL_LEVEL_GEOMETRY_16; ++i) {
        if (gLoadedGraphNodes[i] == obj->header.gfx.sharedChild) return TRUE;
    }
    return FALSE;
}

static int vis_object_visible(const struct Object *obj, int slot) {
    const int invisible = obj->header.gfx.node.flags & GRAPH_RENDER_INVISIBLE;
    // Some graph nodes (e.g. mirror Mario) have no Object fields.
    if (slot < 0) return !invisible;
    if (!(obj->activeFlags & ACTIVE_FLAG_ACTIVE)) return FALSE;
    const BehaviorScript *b = obj->behavior;
    // MODEL_VCUTM_CHECKERBOARD_PLATFORM_SPAWNER has no geometry. Its model
    // slot can still point into the previous course's freed scene graph.
    // The platforms themselves are separate bhvCheckerboardPlatformSub objects.
    if (gCurrLevelNum == LEVEL_VCUTM && b == bhvCheckerboardElevatorGroup) return FALSE;
    if ((b == bhvHidden1up || b == bhvHidden1upInPole) && obj->oAction == 0) return FALSE;
    if (b == bhvHiddenBlueCoin && obj->oAction != HIDDEN_BLUE_COIN_ACT_ACTIVE) return FALSE;
    if (b == bhvHiddenObject && obj->oAction != 1) return FALSE;
    if (b == bhvHoot && obj->oHootAvailability == HOOT_AVAIL_ASLEEP_IN_TREE) return FALSE;
    if (!invisible) return TRUE;

    // Whomp's Fortress also culls plants by Mario's height.
    if (b == bhvPiranhaPlant && gCurrLevelNum == LEVEL_WF && gMarioObject
        && gMarioObject->oPosY > 3400.0f && obj->oAction != PIRANHA_PLANT_ACT_WAIT_TO_RESPAWN) return TRUE;
    // Only models hidden by set_object_visibility can ignore INVISIBLE.
    // The same bit also controls flicker, sleeping and scripted reveals.
    if (b == bhv1upSliding) return obj->oAction == 0;
    if (b == bhvBlueCoinSliding) return obj->oAction == 0 || obj->oAction == 2;
    if (b == bhvBlueCoinJumping) return obj->oAction == 2;
    return b == bhv1Up || b == bhv1upWalking || b == bhv1upRunningAway
        || b == bhv1upJumpOnApproach || b == bhvSmallBully || b == bhvBigBully
        || b == bhvSmallChillBully || b == bhvBigChillBully || b == bhvButterfly || b == bhvBobombBuddy
        || b == bhvBobombBuddyOpensCannon || b == bhvHoot || b == bhvJetStreamWaterRing
        || b == bhvMantaRayWaterRing || b == bhvBowlingBall || b == bhvPitBowlingBall
        || b == bhvBowserBomb || b == bhvSnowmansBottom;
}

static int vis_distance_culled(struct Object *obj) {
    // The behavior interpreter clears GRAPH_RENDER_ACTIVE for far actors.
    // load_object_collision_model does the same for meshes, without setting
    // FAR_AWAY. A held model is already drawn through Mario's hand node.
    if (vis_object_slot(obj) < 0 || !(obj->activeFlags & ACTIVE_FLAG_ACTIVE)) return FALSE;
    if ((obj->oFlags & OBJ_FLAG_HOLDABLE) && obj->oHeldState == HELD_HELD) return FALSE;
    if (obj->activeFlags & (ACTIVE_FLAG_FAR_AWAY | ACTIVE_FLAG_IN_DIFFERENT_ROOM)) return TRUE;
    if (!obj->collisionData) return FALSE;
    // Match load_object_collision_model's fallback for objects that never
    // cache their distance. A nearby disabled model is hidden by gameplay.
    f32 distance = obj->oDistanceToMario;
    if (distance == 19000.0f && gMarioObject) distance = dist_between_objects(obj, gMarioObject);
    return distance >= obj->oDrawingDistance;
}

static void vis_draw_tag(u32 tag) {
    gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(sVisGfxPool.view),
              G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
    gDPNoOpTag(gDisplayListHead++, tag);
}

static void vis_draw_collision(struct GraphNodeMasterList *node) {
    const u8 *owners = gfx_vis_collect();
    // A Whomp's animated face can be in front of its own collision box.
    // Keep the model's color, rebuild Z from the other solids, draw the
    // dynamic hulls, then put the model depth back so feet and hands still
    // occlude terrain. Only replay lists, never behavior or geo callbacks.
    for (int pass = 0; owners && pass < 2; ++pass) {
        vis_draw_tag(pass == 0 ? VIS_OCCLUDERS : VIS_DYNAMIC);
        for (int layer = 0; layer < LAYER_TRANSPARENT; ++layer) {
            struct DisplayListNode *list = node->listHeads[layer];
            int first = TRUE;
            for (; list; list = list->next) {
                int slot = ((struct VisDisplayList *) list)->slot;
                if ((slot >= 0 && owners[slot]) != pass) continue;
                if (first) {
                    gDPSetRenderMode(gDisplayListHead++, renderModeTable_1Cycle[1].modes[layer],
                                     renderModeTable_2Cycle[1].modes[layer]);
                    first = FALSE;
                }
                gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(list->transform),
                          G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
                gSPDisplayList(gDisplayListHead++, list->displayList);
            }
        }
    }
    vis_draw_tag(VIS_WORLD);
}
#endif

/**
 * Process a master list node.
 */
static void geo_process_master_list_sub(struct GraphNodeMasterList *node) {
    struct DisplayListNode *currList;
    s32 i;
    s32 enableZBuffer = (node->node.flags & GRAPH_RENDER_Z_BUFFER) != 0;
    struct RenderModeContainer *modeList = &renderModeTable_1Cycle[enableZBuffer];
    struct RenderModeContainer *mode2List = &renderModeTable_2Cycle[enableZBuffer];

    // @bug This is where the LookAt values should be calculated but aren't.
    // As a result, environment mapping is broken on Fast3DEX2 without the
    // changes below.
#ifdef F3DEX_GBI_2
    Mtx lMtx;
    guLookAtReflect(&lMtx, &lookAt, 0, 0, 0, /* eye */ 0, 0, 1, /* at */ 1, 0, 0 /* up */);
#endif

    if (enableZBuffer != 0) {
        gDPPipeSync(gDisplayListHead++);
        gSPSetGeometryMode(gDisplayListHead++, G_ZBUFFER);
    }

    for (i = 0; i < GFX_NUM_MASTER_LISTS; i++) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (sInVisPass && enableZBuffer && i == LAYER_TRANSPARENT && sVisGfxPool.view && sVisHitboxes
            && !vis_collision_enabled()) {
            vis_draw_tag(VIS_BOXES);
        }
#endif
        if ((currList = node->listHeads[i]) != NULL) {
            gDPSetRenderMode(gDisplayListHead++, modeList->modes[i], mode2List->modes[i]);
            while (currList != NULL) {
                gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(currList->transform),
                          G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
                gSPDisplayList(gDisplayListHead++, currList->displayList);
                currList = currList->next;
            }
        }
    }
    if (enableZBuffer != 0) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        // Blend over the complete world, including decals and translucent
        // meshes. HUD, dialog and transitions remain above the debug draws.
        if (sInVisPass && sVisGfxPool.view) {
            if (vis_collision_enabled()) {
                vis_draw_collision(node);
                if (sVisHitboxes) vis_draw_tag(VIS_BOXES);
            }
            if (vis_trail_enabled()) vis_draw_tag(VIS_TRAIL);
            sVisGfxPool.view = NULL;
        }
#endif
        gDPPipeSync(gDisplayListHead++);
        gSPClearGeometryMode(gDisplayListHead++, G_ZBUFFER);
    }
}

/**
 * Appends the display list to one of the master lists based on the layer
 * parameter. Look at the RenderModeContainer struct to see the corresponding
 * render modes of layers.
 */
#ifdef HEADLESS_VERSION
/*
 * When not drawing, the walk leaves out the parts of the scene graph that
 * change nothing the game reads: most of a model only draws. What a node's
 * subtree holds is cached per node until a new node is made, which may reuse
 * a cached node's memory (geo_cache_invalidate). The flags are in the low
 * byte, the number of animated parts the walk goes through above it.
 */
#define GEO_HAS_STATE 1   // geo functions, cameras, objects: walked as when drawing
#define GEO_HAS_SHADOW 2  // its find_floor can clear gFindFloorIncludeSurfaceIntangible
#define GEO_HAS_ANIM 4    // animated parts move gCurrAnimAttribute along for the parts after
#define GEO_HAS_CHOICE 8  // which parts are walked can change (switch, level of detail, inactive)
#define GEO_FLAGS(contents) ((contents) & 0xFF)
#define GEO_ANIM_PARTS(contents) ((contents) >> 8)
#define GEO_CACHE_SIZE 4096

struct GeoCacheEntry {
    struct GraphNode *node;
    u32 generation;
    s32 contents;
};

static struct GeoCacheEntry sGeoCache[GEO_CACHE_SIZE];
static u32 sGeoCacheGeneration = 1;
static u32 sGeoCacheCount;

void geo_cache_invalidate(void) {
    sGeoCacheGeneration++;
    sGeoCacheCount = 0;
}

static s32 geo_siblings_contents(struct GraphNode *firstNode);

/**
 * What the subtree of a node holds: GEO_HAS_* flags and animated parts.
 */
static s32 geo_node_contents(struct GraphNode *node) {
    u32 slot = ((u32) (uintptr_t) node * 2654435761u) >> 20;
    s32 contents;
    s32 children;

    while (sGeoCache[slot].generation == sGeoCacheGeneration) {
        if (sGeoCache[slot].node == node) {
            return sGeoCache[slot].contents;
        }
        slot = (slot + 1) % GEO_CACHE_SIZE;
    }

    switch (node->type) {
        case GRAPH_NODE_TYPE_SHADOW:
            contents = GEO_HAS_SHADOW;
            break;
        case GRAPH_NODE_TYPE_ANIMATED_PART:
            contents = GEO_HAS_ANIM | ((node->flags & GRAPH_RENDER_CHILDREN_FIRST) ? 0 : 1 << 8);
            break;
        case GRAPH_NODE_TYPE_SWITCH_CASE:
            contents = ((struct FnGraphNode *) node)->func != NULL ? GEO_HAS_STATE : GEO_HAS_CHOICE;
            break;
        case GRAPH_NODE_TYPE_LEVEL_OF_DETAIL:
            contents = GEO_HAS_CHOICE;
            break;
        case GRAPH_NODE_TYPE_BACKGROUND: // only draws, see geo_process_background
        case GRAPH_NODE_TYPE_DISPLAY_LIST:
        case GRAPH_NODE_TYPE_TRANSLATION_ROTATION:
        case GRAPH_NODE_TYPE_TRANSLATION:
        case GRAPH_NODE_TYPE_ROTATION:
        case GRAPH_NODE_TYPE_SCALE:
        case GRAPH_NODE_TYPE_BILLBOARD:
        case GRAPH_NODE_TYPE_CULLING_RADIUS:
        case GRAPH_NODE_TYPE_START:
            contents = 0;
            break;
        default:
            contents = GEO_HAS_STATE;
            break;
    }
    if (node == &gObjParentGraphNode) {
        contents = GEO_HAS_STATE; // its children, the objects, change all the time
    }
    if (!(node->flags & GRAPH_RENDER_ACTIVE)) {
        contents |= GEO_HAS_CHOICE;
    }
    if (!(contents & GEO_HAS_STATE) && node->children != NULL) {
        children = geo_siblings_contents(node->children);
        contents = (GEO_FLAGS(contents) | GEO_FLAGS(children))
                   + ((GEO_ANIM_PARTS(contents) + GEO_ANIM_PARTS(children)) << 8);
    }

    if (sGeoCacheCount < GEO_CACHE_SIZE / 2) {
        // The walk above may have filled slots: look again.
        while (sGeoCache[slot].generation == sGeoCacheGeneration) {
            slot = (slot + 1) % GEO_CACHE_SIZE;
        }
        sGeoCache[slot].node = node;
        sGeoCache[slot].generation = sGeoCacheGeneration;
        sGeoCache[slot].contents = contents;
        sGeoCacheCount++;
    }
    return contents;
}

static s32 geo_siblings_contents(struct GraphNode *firstNode) {
    struct GraphNode *node = firstNode;
    s32 flags = 0;
    s32 animParts = 0;
    s32 contents;

    do {
        contents = geo_node_contents(node);
        flags |= GEO_FLAGS(contents);
        animParts += GEO_ANIM_PARTS(contents);
    } while (!(flags & GEO_HAS_STATE) && (node = node->next) != firstNode);
    return flags | (animParts << 8);
}

/**
 * Whether the walk can leave out a subtree with these contents when not drawing.
 */
static s32 geo_only_draws(s32 contents) {
    if (contents & GEO_HAS_STATE) {
        return FALSE;
    }
    if ((contents & GEO_HAS_SHADOW) && gFindFloorIncludeSurfaceIntangible) {
        return FALSE;
    }
    return !((contents & GEO_HAS_ANIM) && (contents & GEO_HAS_CHOICE));
}

/**
 * Moves the animation along as walking animParts animated parts does (see
 * geo_process_animated_part): each reads three rotation values, the first one
 * after an object's animation starts also its translation (three values' worth).
 */
static void geo_skip_animated_parts(s32 animParts) {
    if (animParts > 0 && gCurAnimType != ANIM_TYPE_NONE) {
        gCurrAnimAttribute += 6 * animParts + (gCurAnimType != ANIM_TYPE_ROTATION ? 6 : 0);
        gCurAnimType = ANIM_TYPE_ROTATION;
    }
}
#endif

/**
 * A fixed point matrix for the display lists, or NULL when not drawing.
 */
static Mtx *geo_alloc_mtx(void) {
    return GEO_DRAW ? alloc_display_list(sizeof(Mtx)) : NULL;
}

/**
 * Converts the top of the matrix stack to fixed point for the display lists,
 * unless not drawing.
 */
static void geo_set_fixed_mtx(Mtx *mtx) {
    if (mtx != NULL) {
        mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    }
    gMatStackFixed[gMatStackIndex] = mtx;
}

static void geo_append_display_list(void *displayList, s16 layer) {
    if (!GEO_DRAW) {
        return;
    }
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (sInVisPass && vis_replace_terrain() && gCurGraphNodeCamera
        && !gCurGraphNodeObject && displayList != sVisGfxPool.particles) return;
#endif

#ifdef F3DEX_GBI_2
    gSPLookAt(gDisplayListHead++, &lookAt);
#endif
    if (gCurGraphNodeMasterList != 0) {
        struct DisplayListNode *listNode;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (sInVisPass) {
            struct VisDisplayList *draw = sm64_vis_alloc(sizeof(*draw));
            draw->slot = vis_object_slot(gCurGraphNodeHeldObject ? gCurGraphNodeHeldObject->objNode
                                                                : (struct Object *) gCurGraphNodeObject);
            listNode = &draw->node;
        } else
#endif
        listNode = alloc_only_pool_alloc(gDisplayListHeap, sizeof(struct DisplayListNode));

        listNode->transform = gMatStackFixed[gMatStackIndex];
        listNode->displayList = displayList;
        listNode->next = 0;
        if (gCurGraphNodeMasterList->listHeads[layer] == 0) {
            gCurGraphNodeMasterList->listHeads[layer] = listNode;
        } else {
            gCurGraphNodeMasterList->listTails[layer]->next = listNode;
        }
        gCurGraphNodeMasterList->listTails[layer] = listNode;
    }
}

/**
 * Process the master list node.
 */
static void geo_process_master_list(struct GraphNodeMasterList *node) {
    s32 i;
    UNUSED s32 sp1C;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (sInVisPass) {
        struct GraphNodeMasterList *scratch = sm64_vis_alloc(sizeof(*node));
        *scratch = *node;
        node = scratch;
    }
#endif

    if (gCurGraphNodeMasterList == NULL && node->node.children != NULL) {
        gCurGraphNodeMasterList = node;
        for (i = 0; i < GFX_NUM_MASTER_LISTS; i++) {
            node->listHeads[i] = NULL;
        }
        geo_process_node_and_siblings(node->node.children);
        geo_process_master_list_sub(node);
#ifdef HEADLESS_VERSION
        // The lists are used up: forget them, so that the graph is the same
        // whether or not the frame drew.
        for (i = 0; i < GFX_NUM_MASTER_LISTS; i++) {
            node->listHeads[i] = NULL;
            node->listTails[i] = NULL;
        }
#endif
        gCurGraphNodeMasterList = NULL;
    }
}

/**
 * Process an orthographic projection node.
 */
static void geo_process_ortho_projection(struct GraphNodeOrthoProjection *node) {
    if (node->node.children != NULL) {
        Mtx *mtx = alloc_display_list(sizeof(*mtx));
        f32 left = (gCurGraphNodeRoot->x - gCurGraphNodeRoot->width) / 2.0f * node->scale;
        f32 right = (gCurGraphNodeRoot->x + gCurGraphNodeRoot->width) / 2.0f * node->scale;
        f32 top = (gCurGraphNodeRoot->y - gCurGraphNodeRoot->height) / 2.0f * node->scale;
        f32 bottom = (gCurGraphNodeRoot->y + gCurGraphNodeRoot->height) / 2.0f * node->scale;

        guOrtho(mtx, left, right, bottom, top, -2.0f, 2.0f, 1.0f);
        gSPPerspNormalize(gDisplayListHead++, 0xFFFF);
        gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(mtx), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH);

        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Process a perspective projection node.
 */
static void geo_process_perspective(struct GraphNodePerspective *node) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (!sInVisPass)
#endif
    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    if (node->fnNode.node.children != NULL) {
        u16 perspNorm;
        Mtx *mtx = alloc_display_list(sizeof(*mtx));

#ifdef VERSION_EU
        f32 aspect = ((f32) gCurGraphNodeRoot->width / (f32) gCurGraphNodeRoot->height) * 1.1f;
#else
        f32 aspect = (f32) gCurGraphNodeRoot->width / (f32) gCurGraphNodeRoot->height;
#endif

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        // The level stores a signed 16-bit distance. Only extend the local
        // floating-point projection used by the viewer, never Lakitu's node.
        if (sInVisPass && sVisInfiniteDraw) {
            guPerspective(mtx, &perspNorm, node->fov, aspect, node->near, 250000.0f, 1.0f);
        } else
#endif
        guPerspective(mtx, &perspNorm, node->fov, aspect, node->near, node->far, 1.0f);
        gSPPerspNormalize(gDisplayListHead++, perspNorm);

        gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(mtx), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH);

        gCurGraphNodeCamFrustum = node;
        geo_process_node_and_siblings(node->fnNode.node.children);
        gCurGraphNodeCamFrustum = NULL;
    }
}

/**
 * Process a level of detail node. From the current transformation matrix,
 * the perpendicular distance to the camera is extracted and the children
 * of this node are only processed if that distance is within the render
 * range of this node.
 */
static void geo_process_level_of_detail(struct GraphNodeLevelOfDetail *node) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    // The game walk always uses the port's full-detail range. Only the
    // viewer's finite-distance pass uses the current camera's depth. Keep
    // it in float so a distant freecam can't wrap around into a near LOD.
    f32 distanceFromCam = sInVisPass && !sVisInfiniteDraw ? -gMatStack[gMatStackIndex][3][2] : 0.0f;
#elif !defined(TARGET_N64)
    // We assume modern hardware is powerful enough to draw the most detailed variant
    // (and the fixed point matrix is not there when not drawing)
    s16 distanceFromCam = 0;
#elif defined(GBI_FLOATS)
    Mtx *mtx = gMatStackFixed[gMatStackIndex];
    s16 distanceFromCam = (s32) -mtx->m[3][2]; // z-component of the translation column
#else
    // The fixed point Mtx type is defined as 16 longs, but it's actually 16
    // shorts for the integer parts followed by 16 shorts for the fraction parts
    Mtx *mtx = gMatStackFixed[gMatStackIndex];
    s16 distanceFromCam = -GET_HIGH_S16_OF_32(mtx->m[1][3]); // z-component of the translation column
#endif

    if (node->minDistance <= distanceFromCam && distanceFromCam < node->maxDistance) {
        if (node->node.children != 0) {
            geo_process_node_and_siblings(node->node.children);
        }
    }
}

/**
 * Process a switch case node. The node's selection function is called
 * if it is 0, and among the node's children, only the selected child is
 * processed next.
 */
static void geo_process_switch(struct GraphNodeSwitchCase *node) {
    struct GraphNode *selectedChild = node->fnNode.node.children;
    s32 i;

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    struct GraphNodeSwitchCase choice;
    if (sInVisPass) {
        // Coin, box and enemy models share switch nodes across all instances.
        // Use this object's selector without writing the shared node or object.
        if (node->fnNode.func == geo_switch_anim_state && gCurGraphNodeObject) {
            struct Object *obj = gCurGraphNodeHeldObject ? gCurGraphNodeHeldObject->objNode
                                                        : (struct Object *) gCurGraphNodeObject;
            choice = *node;
            choice.selectedCase = obj->oAnimState < choice.numCases ? obj->oAnimState : 0;
            node = &choice;
        }
    } else
#endif
    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    for (i = 0; selectedChild != NULL && node->selectedCase > i; i++) {
        selectedChild = selectedChild->next;
    }
    if (selectedChild != NULL) {
        geo_process_node_and_siblings(selectedChild);
    }
}

/**
 * Process a camera node.
 */
static void geo_process_camera(struct GraphNodeCamera *node) {
    Mat4 cameraTransform;
    Mtx *rollMtx = alloc_display_list(sizeof(*rollMtx));
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    struct GraphNodeCamera visualCamera;
    if (sInVisPass) {
        visualCamera = *node;
        node = &visualCamera;
        if (sVisFreecamEnabled) {
            node->roll = sFreecamRoll;
            node->rollScreen = 0;
        }
        sVisGfxPool.view = mtx;
    } else
#endif
    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    mtxf_rotate_xy(rollMtx, node->rollScreen);

    gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(rollMtx), G_MTX_PROJECTION | G_MTX_MUL | G_MTX_NOPUSH);

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (sInVisPass && sVisFreecamEnabled) {
        mtxf_lookat(cameraTransform, sFreecamPos, sFreecamFocus, sFreecamRoll);
    } else
#endif
    mtxf_lookat(cameraTransform, node->pos, node->focus, node->roll);
    mtxf_mul(gMatStack[gMatStackIndex + 1], cameraTransform, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->fnNode.node.children != 0) {
        gCurGraphNodeCamera = node;
        node->matrixPtr = &gMatStack[gMatStackIndex];
        geo_process_node_and_siblings(node->fnNode.node.children);
        gCurGraphNodeCamera = NULL;
    }
    gMatStackIndex--;
}

/**
 * Process a translation / rotation node. A transformation matrix based
 * on the node's translation and rotation is created and pushed on both
 * the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_translation_rotation(struct GraphNodeTranslationRotation *node) {
    Mat4 mtxf;
    Vec3f translation;
    Mtx *mtx = geo_alloc_mtx();

    vec3s_to_vec3f(translation, node->translation);
    mtxf_rotate_zxy_and_translate(mtxf, translation, node->rotation);
    mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    geo_set_fixed_mtx(mtx);
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a translation node. A transformation matrix based on the node's
 * translation is created and pushed on both the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_translation(struct GraphNodeTranslation *node) {
    Mat4 mtxf;
    Vec3f translation;
    Mtx *mtx = geo_alloc_mtx();

    vec3s_to_vec3f(translation, node->translation);
    mtxf_rotate_zxy_and_translate(mtxf, translation, gVec3sZero);
    mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    geo_set_fixed_mtx(mtx);
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a rotation node. A transformation matrix based on the node's
 * rotation is created and pushed on both the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_rotation(struct GraphNodeRotation *node) {
    Mat4 mtxf;
    Mtx *mtx = geo_alloc_mtx();

    mtxf_rotate_zxy_and_translate(mtxf, gVec3fZero, node->rotation);
    mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    geo_set_fixed_mtx(mtx);
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a scaling node. A transformation matrix based on the node's
 * scale is created and pushed on both the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_scale(struct GraphNodeScale *node) {
    UNUSED Mat4 transform;
    Vec3f scaleVec;
    Mtx *mtx = geo_alloc_mtx();

    vec3f_set(scaleVec, node->scale, node->scale, node->scale);
    mtxf_scale_vec3f(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex], scaleVec);
    gMatStackIndex++;
    geo_set_fixed_mtx(mtx);
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a billboard node. A transformation matrix is created that makes its
 * children face the camera, and it is pushed on the floating point and fixed
 * point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_billboard(struct GraphNodeBillboard *node) {
    Vec3f translation;
    Mtx *mtx = geo_alloc_mtx();

    gMatStackIndex++;
    vec3s_to_vec3f(translation, node->translation);
    mtxf_billboard(gMatStack[gMatStackIndex], gMatStack[gMatStackIndex - 1], translation,
                   gCurGraphNodeCamera->roll);
    if (gCurGraphNodeHeldObject != NULL) {
        mtxf_scale_vec3f(gMatStack[gMatStackIndex], gMatStack[gMatStackIndex],
                         gCurGraphNodeHeldObject->objNode->header.gfx.scale);
    } else if (gCurGraphNodeObject != NULL) {
        mtxf_scale_vec3f(gMatStack[gMatStackIndex], gMatStack[gMatStackIndex],
                         gCurGraphNodeObject->scale);
    }

    geo_set_fixed_mtx(mtx);
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a display list node. It draws a display list without first pushing
 * a transformation on the stack, so all transformations are inherited from the
 * parent node. It processes its children if it has them.
 */
static void geo_process_display_list(struct GraphNodeDisplayList *node) {
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Process a generated list. Instead of storing a pointer to a display list,
 * the list is generated on the fly by a function.
 */
static void geo_process_generated_list(struct GraphNodeGenerated *node) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (sInVisPass) {
        const struct PresentedList *draw = vis_frame_list(&node->fnNode.node);
        if (draw) {
            Gfx *list = draw->list;
            if (node->fnNode.func == (GraphNodeFunc) geo_envfx_main) {
                // geo_envfx_main prepends Lakitu's modelview. The master
                // list already loads the new one before each display list.
                sVisGfxPool.particles = ++list;
            }
            geo_append_display_list(list, draw->layer);
        }
    } else
#endif
    if (node->fnNode.func != NULL) {
        Gfx *list = node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node,
                                     (struct AllocOnlyPool *) gMatStack[gMatStackIndex]);

        if (list != NULL) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
            vis_record_list(&node->fnNode.node, list, node->fnNode.node.flags >> 8);
#endif
            geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(list), node->fnNode.node.flags >> 8);
        }
    }
    if (node->fnNode.node.children != NULL) {
        geo_process_node_and_siblings(node->fnNode.node.children);
    }
}

/**
 * Process a background node. Tries to retrieve a background display list from
 * the function of the node. If that function is null or returns null, a black
 * rectangle is drawn instead.
 */
static void geo_process_background(struct GraphNodeBackground *node) {
    Gfx *list = NULL;

    if (!GEO_DRAW) {
        // The background (the skybox, or a fill) only draws.
    }
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    else if (sInVisPass && sVisFreecamEnabled && node->fnNode.func == (GraphNodeFunc) geo_skybox_main) {
        list = create_skybox_facing_camera(0, node->background, 90,
                sFreecamPos[0], sFreecamPos[1], sFreecamPos[2],
                sFreecamFocus[0], sFreecamFocus[1], sFreecamFocus[2]);
    }
#endif
    else if (node->fnNode.func != NULL) {
        list = node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node,
                                 (struct AllocOnlyPool *) gMatStack[gMatStackIndex]);
    }
    if (list != NULL) {
        geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(list), node->fnNode.node.flags >> 8);
    } else if (GEO_DRAW && gCurGraphNodeMasterList != NULL) {
#ifndef F3DEX_GBI_2E
        Gfx *gfxStart = alloc_display_list(sizeof(Gfx) * 7);
#else
        Gfx *gfxStart = alloc_display_list(sizeof(Gfx) * 8);
#endif
        Gfx *gfx = gfxStart;

        gDPPipeSync(gfx++);
        gDPSetCycleType(gfx++, G_CYC_FILL);
        gDPSetFillColor(gfx++, node->background);
        gDPFillRectangle(gfx++, GFX_DIMENSIONS_RECT_FROM_LEFT_EDGE(0), BORDER_HEIGHT,
        GFX_DIMENSIONS_RECT_FROM_RIGHT_EDGE(0) - 1, SCREEN_HEIGHT - BORDER_HEIGHT - 1);
        gDPPipeSync(gfx++);
        gDPSetCycleType(gfx++, G_CYC_1CYCLE);
        gSPEndDisplayList(gfx++);

        geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(gfxStart), 0);
    }
    if (node->fnNode.node.children != NULL) {
        geo_process_node_and_siblings(node->fnNode.node.children);
    }
}

/**
 * Render an animated part. The current animation state is not part of the node
 * but set in global variables. If an animated part is skipped, everything afterwards desyncs.
 */
static void geo_process_animated_part(struct GraphNodeAnimatedPart *node) {
    Mat4 matrix;
    Vec3s rotation;
    Vec3f translation;
    Mtx *matrixPtr = geo_alloc_mtx();

    vec3s_copy(rotation, gVec3sZero);
    vec3f_set(translation, node->translation[0], node->translation[1], node->translation[2]);
    if (gCurAnimType == ANIM_TYPE_TRANSLATION) {
        translation[0] += gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                          * gCurAnimTranslationMultiplier;
        translation[1] += gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                          * gCurAnimTranslationMultiplier;
        translation[2] += gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                          * gCurAnimTranslationMultiplier;
        gCurAnimType = ANIM_TYPE_ROTATION;
    } else {
        if (gCurAnimType == ANIM_TYPE_LATERAL_TRANSLATION) {
            translation[0] +=
                gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                * gCurAnimTranslationMultiplier;
            gCurrAnimAttribute += 2;
            translation[2] +=
                gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                * gCurAnimTranslationMultiplier;
            gCurAnimType = ANIM_TYPE_ROTATION;
        } else {
            if (gCurAnimType == ANIM_TYPE_VERTICAL_TRANSLATION) {
                gCurrAnimAttribute += 2;
                translation[1] +=
                    gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                    * gCurAnimTranslationMultiplier;
                gCurrAnimAttribute += 2;
                gCurAnimType = ANIM_TYPE_ROTATION;
            } else if (gCurAnimType == ANIM_TYPE_NO_TRANSLATION) {
                gCurrAnimAttribute += 6;
                gCurAnimType = ANIM_TYPE_ROTATION;
            }
        }
    }

    if (gCurAnimType == ANIM_TYPE_ROTATION) {
        rotation[0] = gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)];
        rotation[1] = gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)];
        rotation[2] = gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)];
    }
    mtxf_rotate_xyz_and_translate(matrix, translation, rotation);
    mtxf_mul(gMatStack[gMatStackIndex + 1], matrix, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    geo_set_fixed_mtx(matrixPtr);
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Initialize the animation-related global variables for the currently drawn
 * object's animation.
 */
void geo_set_animation_globals(struct AnimInfo *node, s32 hasAnimation) {
    struct Animation *anim = node->curAnim;

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (!sInVisPass) {
#endif
    if (hasAnimation) {
        node->animFrame = geo_update_animation_frame(node, &node->animFrameAccelAssist);
    }
    node->animTimer = gAreaUpdateCounter;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    }
#endif
    if (anim->flags & ANIM_FLAG_HOR_TRANS) {
        gCurAnimType = ANIM_TYPE_VERTICAL_TRANSLATION;
    } else if (anim->flags & ANIM_FLAG_VERT_TRANS) {
        gCurAnimType = ANIM_TYPE_LATERAL_TRANSLATION;
    } else if (anim->flags & ANIM_FLAG_6) {
        gCurAnimType = ANIM_TYPE_NO_TRANSLATION;
    } else {
        gCurAnimType = ANIM_TYPE_TRANSLATION;
    }

    gCurrAnimFrame = node->animFrame;
    gCurAnimEnabled = (anim->flags & ANIM_FLAG_5) == 0;
    gCurrAnimAttribute = segmented_to_virtual((void *) anim->index);
    gCurAnimData = segmented_to_virtual((void *) anim->values);

    if (anim->animYTransDivisor == 0) {
        gCurAnimTranslationMultiplier = 1.0f;
    } else {
        gCurAnimTranslationMultiplier = (f32) node->animYTrans / (f32) anim->animYTransDivisor;
    }
}

/**
 * Process a shadow node. Renders a shadow under an object offset by the
 * translation of the first animated component and rotated according to
 * the floor below it.
 */
static void geo_process_shadow(struct GraphNodeShadow *node) {
    Gfx *shadowList;
    Mat4 mtxf;
    Vec3f shadowPos;
    Vec3f animOffset;
    f32 objScale;
    f32 shadowScale;
    f32 sinAng;
    f32 cosAng;
    struct GraphNode *geo;
    Mtx *mtx;

    if (gCurGraphNodeCamera != NULL && gCurGraphNodeObject != NULL) {
        if (gCurGraphNodeHeldObject != NULL) {
            get_pos_from_transform_mtx(shadowPos, gMatStack[gMatStackIndex],
                                       *gCurGraphNodeCamera->matrixPtr);
            shadowScale = node->shadowScale;
        } else {
            vec3f_copy(shadowPos, gCurGraphNodeObject->pos);
            shadowScale = node->shadowScale * gCurGraphNodeObject->scale[0];
        }

        objScale = 1.0f;
        if (gCurAnimEnabled) {
            if (gCurAnimType == ANIM_TYPE_TRANSLATION
                || gCurAnimType == ANIM_TYPE_LATERAL_TRANSLATION) {
                geo = node->node.children;
                if (geo != NULL && geo->type == GRAPH_NODE_TYPE_SCALE) {
                    objScale = ((struct GraphNodeScale *) geo)->scale;
                }
                animOffset[0] =
                    gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                    * gCurAnimTranslationMultiplier * objScale;
                animOffset[1] = 0.0f;
                gCurrAnimAttribute += 2;
                animOffset[2] =
                    gCurAnimData[retrieve_animation_index(gCurrAnimFrame, &gCurrAnimAttribute)]
                    * gCurAnimTranslationMultiplier * objScale;
                gCurrAnimAttribute -= 6;

                // simple matrix rotation so the shadow offset rotates along with the object
                sinAng = sins(gCurGraphNodeObject->angle[1]);
                cosAng = coss(gCurGraphNodeObject->angle[1]);

                shadowPos[0] += animOffset[0] * cosAng + animOffset[2] * sinAng;
                shadowPos[2] += -animOffset[0] * sinAng + animOffset[2] * cosAng;
            }
        }

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        // Creating a shadow calls find_floor and consumes a one-shot floor
        // flag. Reproject only shadows submitted with the authentic frame.
        const struct PresentedList *shadow = NULL;
        if (sInVisPass) {
            shadow = vis_frame_list(&node->node);
            shadowList = shadow ? shadow->list : NULL;
        } else
#endif
        if (!GEO_DRAW) {
            // Building the shadow only draws, except that it starts with a
            // find_floor, which clears gFindFloorIncludeSurfaceIntangible.
            if (gFindFloorIncludeSurfaceIntangible) {
                struct Surface *floor;
                find_floor(shadowPos[0], shadowPos[1], shadowPos[2], &floor);
            }
            shadowList = NULL;
        } else {
            shadowList = create_shadow_below_xyz(shadowPos[0], shadowPos[1], shadowPos[2],
                                                 IDO_S16(shadowScale), node->shadowSolidity,
                                                 node->shadowType);
        }
        if (shadowList != NULL) {
            mtx = alloc_display_list(sizeof(*mtx));
            gMatStackIndex++;
            mtxf_translate(mtxf, shadowPos);
            mtxf_mul(gMatStack[gMatStackIndex], mtxf, *gCurGraphNodeCamera->matrixPtr);
            mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
            gMatStackFixed[gMatStackIndex] = mtx;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
            s16 layer = gShadowAboveWaterOrLava == TRUE ? LAYER_ALPHA
                      : gMarioOnIceOrCarpet == 1 ? LAYER_TRANSPARENT : LAYER_TRANSPARENT_DECAL;
            if (shadow) layer = shadow->layer;
            else vis_record_list(&node->node, shadowList, layer);
            geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), layer);
#else
            if (gShadowAboveWaterOrLava == TRUE) {
                geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), 4);
            } else if (gMarioOnIceOrCarpet == 1) {
                geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), 5);
            } else {
                geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), 6);
            }
#endif
            gMatStackIndex--;
        }
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Check whether an object is in view to determine whether it should be drawn.
 * This is known as frustum culling.
 * It checks whether the object is far away, very close / behind the camera,
 * or horizontally out of view. It does not check whether it is vertically
 * out of view. It assumes a sphere of 300 units around the object's position
 * unless the object has a culling radius node that specifies otherwise.
 *
 * The matrix parameter should be the top of the matrix stack, which is the
 * object's transformation matrix times the camera 'look-at' matrix. The math
 * is counter-intuitive, but it checks column 3 (translation vector) of this
 * matrix to determine where the origin (0,0,0) in object space will be once
 * transformed to camera space (x+ = right, y+ = up, z = 'coming out the screen').
 * In 3D graphics, you typically model the world as being moved in front of a
 * static camera instead of a moving camera through a static world, which in
 * this case simplifies calculations. Note that the perspective matrix is not
 * on the matrix stack, so there are still calculations with the fov to compute
 * the slope of the lines of the frustum.
 *
 *        z-
 *
 *  \     |     /
 *   \    |    /
 *    \   |   /
 *     \  |  /
 *      \ | /
 *       \|/
 *        C       x+
 *
 * Since (0,0,0) is unaffected by rotation, columns 0, 1 and 2 are ignored.
 */
static s32 obj_is_in_view(struct GraphNodeObject *node, Mat4 matrix) {
    s16 cullingRadius;
    s16 halfFov; // half of the fov in in-game angle units instead of degrees
    struct GraphNode *geo;
    f32 hScreenEdge;

    if (node->node.flags & GRAPH_RENDER_INVISIBLE) {
        return FALSE;
    }

    geo = node->sharedChild;

    // ! @bug The aspect ratio is not accounted for. When the fov value is 45,
    // the horizontal effective fov is actually 60 degrees, so you can see objects
    // visibly pop in or out at the edge of the screen.
    halfFov = IDO_S16((gCurGraphNodeCamFrustum->fov / 2.0f + 1.0f) * 32768.0f / 180.0f + 0.5f);

    hScreenEdge = -matrix[3][2] * sins(halfFov) / coss(halfFov);
    // -matrix[3][2] is the depth, which gets multiplied by tan(halfFov) to get
    // the amount of units between the center of the screen and the horizontal edge
    // given the distance from the object to the camera.

    // Not widened for widescreen as the PC port did: which objects are in view
    // decides which geo functions run (held objects' positions, animation
    // states), so it is game state and must match the N64.

    if (geo != NULL && geo->type == GRAPH_NODE_TYPE_CULLING_RADIUS) {
        cullingRadius =
            IDO_S16((f32)((struct GraphNodeCullingRadius *) geo)->cullingRadius); //! Why is there a f32 cast?
    } else {
        cullingRadius = 300;
    }

    // Don't render if the object is close to or behind the camera
    if (matrix[3][2] > -100.0f + cullingRadius) {
        return FALSE;
    }

    //! This makes the HOLP not update when the camera is far away, and it
    //  makes PU travel safe when the camera is locked on the main map.
    //  If Mario were rendered with a depth over 65536 it would cause overflow
    //  when converting the transformation matrix to a fixed point matrix.
    if (matrix[3][2] < -20000.0f - cullingRadius) {
        return FALSE;
    }

    // Check whether the object is horizontally in view
    if (matrix[3][0] > hScreenEdge + cullingRadius) {
        return FALSE;
    }
    if (matrix[3][0] < -hScreenEdge - cullingRadius) {
        return FALSE;
    }
    return TRUE;
}

/**
 * Process an object node.
 */
#ifdef HEADLESS_VERSION
/**
 * Whether an object's model (if any) only draws, so that walking it can be left
 * out when not drawing.
 */
static s32 geo_object_only_draws(struct Object *node) {
    if (node->header.gfx.node.children != NULL) {
        return FALSE;
    }
    // Where its animation ends up does not matter: it starts over with the next object.
    return node->header.gfx.sharedChild == NULL
           || geo_only_draws(geo_siblings_contents(node->header.gfx.sharedChild)
                             & ~GEO_HAS_ANIM);
}
#endif

static void geo_process_object(struct Object *node) {
    Mat4 mtxf;
    s32 hasAnimation = (node->header.gfx.node.flags & GRAPH_RENDER_HAS_ANIMATION) != 0;

    if (node->header.gfx.areaIndex == gCurGraphNodeRoot->areaIndex) {
#ifdef HEADLESS_VERSION
        if (!GEO_DRAW && node->header.gfx.throwMatrix == NULL
            && !(node->header.gfx.node.flags & GRAPH_RENDER_BILLBOARD) && geo_object_only_draws(node)) {
            // All the walk leaves is where the object is in camera space, the
            // translation row of its matrix below (mtxf_rotate_zxy_and_translate,
            // then mtxf_mul with the same operations; scaling leaves the row
            // as it is), and its animation.
            f32 *pos = node->header.gfx.pos;
            Mat4 *camera = &gMatStack[gMatStackIndex];
            s32 i;

            for (i = 0; i < 3; i++) {
                node->header.gfx.cameraToObject[i] = pos[0] * (*camera)[0][i] + pos[1] * (*camera)[1][i]
                                                     + pos[2] * (*camera)[2][i] + (*camera)[3][i];
            }
            if (node->header.gfx.animInfo.curAnim != NULL) {
                geo_set_animation_globals(&node->header.gfx.animInfo, hasAnimation);
            }
            gCurAnimType = ANIM_TYPE_NONE;
            return;
        }
#endif
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        int slot = vis_object_slot(node);
        int uncull = sInVisPass && sVisInfiniteDraw;
        if (uncull && !vis_object_visible(node, slot)) return;
        if (sInVisPass && slot >= 0 && vis_replace_terrain() && vis_level_geometry(node)) return;
        if (!sInVisPass && slot >= 0) sFrame.transforms[slot] = node->header.gfx.throwMatrix;
        if (sInVisPass && slot >= 0 && sFrame.transforms[slot]) {
            mtxf_mul(gMatStack[gMatStackIndex + 1], *sFrame.transforms[slot], gMatStack[gMatStackIndex]);
        } else
#endif
        if (node->header.gfx.throwMatrix != NULL) {
            mtxf_mul(gMatStack[gMatStackIndex + 1], *node->header.gfx.throwMatrix,
                     gMatStack[gMatStackIndex]);
        } else if (node->header.gfx.node.flags & GRAPH_RENDER_BILLBOARD) {
            mtxf_billboard(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex],
                           node->header.gfx.pos, gCurGraphNodeCamera->roll);
        } else {
            mtxf_rotate_zxy_and_translate(mtxf, node->header.gfx.pos, node->header.gfx.angle);
            mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
        }

        mtxf_scale_vec3f(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex + 1],
                         node->header.gfx.scale);
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (sInVisPass) {
            sVisGfxPool.objectTransform = &gMatStack[++gMatStackIndex];
        } else {
#endif
        node->header.gfx.throwMatrix = &gMatStack[++gMatStackIndex];
        node->header.gfx.cameraToObject[0] = gMatStack[gMatStackIndex][3][0];
        node->header.gfx.cameraToObject[1] = gMatStack[gMatStackIndex][3][1];
        node->header.gfx.cameraToObject[2] = gMatStack[gMatStackIndex][3][2];
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        }
#endif

        // FIXME: correct types
        if (node->header.gfx.animInfo.curAnim != NULL) {
            geo_set_animation_globals(&node->header.gfx.animInfo, hasAnimation);
        }
#ifdef HEADLESS_VERSION
        if (!GEO_DRAW && geo_object_only_draws(node)) {
            // Placed by a throw matrix or billboarded: a model that only draws
            // needs nothing more than the above.
            gMatStackIndex--;
            gCurAnimType = ANIM_TYPE_NONE;
            node->header.gfx.throwMatrix = NULL;
            return;
        }
#endif
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (uncull || obj_is_in_view(&node->header.gfx, gMatStack[gMatStackIndex])) {
#else
        if (obj_is_in_view(&node->header.gfx, gMatStack[gMatStackIndex])) {
#endif
            geo_set_fixed_mtx(geo_alloc_mtx());
            if (node->header.gfx.sharedChild != NULL) {
                gCurGraphNodeObject = (struct GraphNodeObject *) node;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
                if (sInVisPass) {
                    geo_process_node_and_siblings(node->header.gfx.sharedChild);
                } else {
#endif
                node->header.gfx.sharedChild->parent = &node->header.gfx.node;
                geo_process_node_and_siblings(node->header.gfx.sharedChild);
                node->header.gfx.sharedChild->parent = NULL;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
                }
#endif
                gCurGraphNodeObject = NULL;
            }
            if (node->header.gfx.node.children != NULL) {
                geo_process_node_and_siblings(node->header.gfx.node.children);
            }
        }

        gMatStackIndex--;
        gCurAnimType = ANIM_TYPE_NONE;
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (!sInVisPass)
#endif
        node->header.gfx.throwMatrix = NULL;
    }
}

/**
 * Process an object parent node. Temporarily assigns itself as the parent of
 * the subtree rooted at 'sharedChild' and processes the subtree, after which the
 * actual children are be processed. (in practice they are null though)
 */
static void geo_process_object_parent(struct GraphNodeObjectParent *node) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (sInVisPass) {
        if (node->sharedChild) geo_process_node_and_siblings(node->sharedChild);
    } else
#endif
    if (node->sharedChild != NULL) {
        node->sharedChild->parent = (struct GraphNode *) node;
        geo_process_node_and_siblings(node->sharedChild);
        node->sharedChild->parent = NULL;
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Process a held object node.
 */
void geo_process_held_object(struct GraphNodeHeldObject *node) {
    Mat4 mat;
    Vec3f translation;
    Mtx *mtx = geo_alloc_mtx();

#ifdef F3DEX_GBI_2
    gSPLookAt(gDisplayListHead++, &lookAt);
#endif

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
    if (!sInVisPass)
#endif
    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    if (node->objNode != NULL && node->objNode->header.gfx.sharedChild != NULL) {
        s32 hasAnimation = (node->objNode->header.gfx.node.flags & GRAPH_RENDER_HAS_ANIMATION) != 0;

        translation[0] = node->translation[0] / 4.0f;
        translation[1] = node->translation[1] / 4.0f;
        translation[2] = node->translation[2] / 4.0f;

        mtxf_translate(mat, translation);
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (sInVisPass) {
            mtxf_copy(gMatStack[gMatStackIndex + 1], *sVisGfxPool.objectTransform);
        } else
#endif
        mtxf_copy(gMatStack[gMatStackIndex + 1], *gCurGraphNodeObject->throwMatrix);
        gMatStack[gMatStackIndex + 1][3][0] = gMatStack[gMatStackIndex][3][0];
        gMatStack[gMatStackIndex + 1][3][1] = gMatStack[gMatStackIndex][3][1];
        gMatStack[gMatStackIndex + 1][3][2] = gMatStack[gMatStackIndex][3][2];
        mtxf_mul(gMatStack[gMatStackIndex + 1], mat, gMatStack[gMatStackIndex + 1]);
        mtxf_scale_vec3f(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex + 1],
                         node->objNode->header.gfx.scale);
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (!sInVisPass)
#endif
        if (node->fnNode.func != NULL) {
            node->fnNode.func(GEO_CONTEXT_HELD_OBJ, &node->fnNode.node,
                              (struct AllocOnlyPool *) gMatStack[gMatStackIndex + 1]);
        }
        gMatStackIndex++;
        geo_set_fixed_mtx(mtx);
        gGeoTempState.type = gCurAnimType;
        gGeoTempState.enabled = gCurAnimEnabled;
        gGeoTempState.frame = gCurrAnimFrame;
        gGeoTempState.translationMultiplier = gCurAnimTranslationMultiplier;
        gGeoTempState.attribute = gCurrAnimAttribute;
        gGeoTempState.data = gCurAnimData;
        gCurAnimType = 0;
        gCurGraphNodeHeldObject = (void *) node;
        if (node->objNode->header.gfx.animInfo.curAnim != NULL) {
            geo_set_animation_globals(&node->objNode->header.gfx.animInfo, hasAnimation);
        }

        geo_process_node_and_siblings(node->objNode->header.gfx.sharedChild);
        gCurGraphNodeHeldObject = NULL;
        gCurAnimType = gGeoTempState.type;
        gCurAnimEnabled = gGeoTempState.enabled;
        gCurrAnimFrame = gGeoTempState.frame;
        gCurAnimTranslationMultiplier = gGeoTempState.translationMultiplier;
        gCurrAnimAttribute = gGeoTempState.attribute;
        gCurAnimData = gGeoTempState.data;
        gMatStackIndex--;
    }

    if (node->fnNode.node.children != NULL) {
        geo_process_node_and_siblings(node->fnNode.node.children);
    }
}

/**
 * Processes the children of the given GraphNode if it has any
 */
void geo_try_process_children(struct GraphNode *node) {
    if (node->children != NULL) {
        geo_process_node_and_siblings(node->children);
    }
}

/**
 * Process a generic geo node and its siblings.
 * The first argument is the start node, and all its siblings will
 * be iterated over.
 */
void geo_process_node_and_siblings(struct GraphNode *firstNode) {
    s16 iterateChildren = TRUE;
    struct GraphNode *curGraphNode = firstNode;
    struct GraphNode *parent = curGraphNode->parent;

    // In the case of a switch node, exactly one of the children of the node is
    // processed instead of all children like usual
    if (parent != NULL) {
        iterateChildren = (parent->type != GRAPH_NODE_TYPE_SWITCH_CASE);
    }

    do {
#ifdef HEADLESS_VERSION
        if (!GEO_DRAW && (curGraphNode->flags & GRAPH_RENDER_ACTIVE)
            && curGraphNode->type != GRAPH_NODE_TYPE_OBJECT
            && (curGraphNode->children != NULL || curGraphNode->type != GRAPH_NODE_TYPE_DISPLAY_LIST)) {
            s32 contents = geo_node_contents(curGraphNode);

            if (geo_only_draws(contents)) {
                geo_skip_animated_parts(GEO_ANIM_PARTS(contents));
                continue;
            }
        }
#endif
        if (curGraphNode->flags & GRAPH_RENDER_ACTIVE) {
            if (curGraphNode->flags & GRAPH_RENDER_CHILDREN_FIRST) {
                geo_try_process_children(curGraphNode);
            } else {
                switch (curGraphNode->type) {
                    case GRAPH_NODE_TYPE_ORTHO_PROJECTION:
                        geo_process_ortho_projection((struct GraphNodeOrthoProjection *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_PERSPECTIVE:
                        geo_process_perspective((struct GraphNodePerspective *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_MASTER_LIST:
                        geo_process_master_list((struct GraphNodeMasterList *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_LEVEL_OF_DETAIL:
                        geo_process_level_of_detail((struct GraphNodeLevelOfDetail *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_SWITCH_CASE:
                        geo_process_switch((struct GraphNodeSwitchCase *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_CAMERA:
                        geo_process_camera((struct GraphNodeCamera *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_TRANSLATION_ROTATION:
                        geo_process_translation_rotation(
                            (struct GraphNodeTranslationRotation *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_TRANSLATION:
                        geo_process_translation((struct GraphNodeTranslation *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_ROTATION:
                        geo_process_rotation((struct GraphNodeRotation *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_OBJECT:
                        geo_process_object((struct Object *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_ANIMATED_PART:
                        geo_process_animated_part((struct GraphNodeAnimatedPart *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_BILLBOARD:
                        geo_process_billboard((struct GraphNodeBillboard *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_DISPLAY_LIST:
                        geo_process_display_list((struct GraphNodeDisplayList *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_SCALE:
                        geo_process_scale((struct GraphNodeScale *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_SHADOW:
                        geo_process_shadow((struct GraphNodeShadow *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_OBJECT_PARENT:
                        geo_process_object_parent((struct GraphNodeObjectParent *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_GENERATED_LIST:
                        geo_process_generated_list((struct GraphNodeGenerated *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_BACKGROUND:
                        geo_process_background((struct GraphNodeBackground *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_HELD_OBJ:
                        geo_process_held_object((struct GraphNodeHeldObject *) curGraphNode);
                        break;
                    default:
                        geo_try_process_children((struct GraphNode *) curGraphNode);
                        break;
                }
            }
        } else {
            if (curGraphNode->type == GRAPH_NODE_TYPE_OBJECT) {
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
                if (sInVisPass) {
                    // SM64 also drops distant objects before the frustum test.
                    struct Object *obj = (struct Object *) curGraphNode;
                    if (sVisInfiniteDraw && vis_distance_culled(obj)) {
                        geo_process_object(obj);
                    }
                    continue;
                }
#endif
                ((struct GraphNodeObject *) curGraphNode)->throwMatrix = NULL;
            }
        }
    } while (iterateChildren && (curGraphNode = curGraphNode->next) != firstNode);
}

/**
 * Process a root node. This is the entry point for processing the scene graph.
 * The root node itself sets up the viewport, then all its children are processed
 * to set up the projection and draw display lists.
 */
void geo_process_root(struct GraphNodeRoot *node, Vp *b, Vp *c, s32 clearColor) {
    N64_STACK_OFF();
    UNUSED s32 unused;

    if (node->node.flags & GRAPH_RENDER_ACTIVE) {
        Mtx *initialMatrix;
        Vp *viewport = alloc_display_list(sizeof(*viewport));

#ifdef USE_SYSTEM_MALLOC
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (!sInVisPass) {
            sFrame.count = 0;
            memset(sFrame.transforms, 0, sizeof(sFrame.transforms));
#endif
        gDisplayListHeap = alloc_only_pool_init_draw();
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        }
#endif
#else
        gDisplayListHeap = alloc_only_pool_init(main_pool_available() - sizeof(struct AllocOnlyPool),
                                                MEMORY_POOL_LEFT);
#endif
        initialMatrix = alloc_display_list(sizeof(*initialMatrix));
        gMatStackIndex = 0;
        gCurAnimType = 0;
        vec3s_set(viewport->vp.vtrans, node->x * 4, node->y * 4, 511);
        vec3s_set(viewport->vp.vscale, node->width * 4, node->height * 4, 511);
        if (b != NULL) {
            clear_frame_buffer(clearColor);
            make_viewport_clip_rect(b);
            *viewport = *b;
        }

        else if (c != NULL) {
            clear_frame_buffer(clearColor);
            make_viewport_clip_rect(c);
        }

        mtxf_identity(gMatStack[gMatStackIndex]);
        mtxf_to_mtx(initialMatrix, gMatStack[gMatStackIndex]);
        gMatStackFixed[gMatStackIndex] = initialMatrix;
        gSPViewport(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(viewport));
        gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(gMatStackFixed[gMatStackIndex]),
                  G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
        gCurGraphNodeRoot = node;
        if (node->node.children != NULL) {
            geo_process_node_and_siblings(node->node.children);
        }
        gCurGraphNodeRoot = NULL;
        if (gShowDebugText) {
#ifndef USE_SYSTEM_MALLOC
            print_text_fmt_int(180, 36, "MEM %d",
                               gDisplayListHeap->totalSpace - gDisplayListHeap->usedSpace);
#endif
        }
#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
        if (sInVisPass) return;
        // Everything following the root is already in screen space, including
        // dialogs, fades and the exact animated HUD. Reuse that tail verbatim.
        sFrame.hud = gDisplayListHeadInChunk;
#endif
        main_pool_free(gDisplayListHeap);
    }
}

#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
static void vis_portable_hud(void) {
    // A portable state has no previous display list. Draw the current HUD
    // with temporary labels, without calling the menu or transition handlers.
    extern struct TextLabel *sTextLabels[52];
    extern s16 sTextLabelsCount;
    struct TextLabel *saved[ARRAY_COUNT(sTextLabels)];
    s16 count = sTextLabelsCount;
    memcpy(saved, sTextLabels, sizeof(saved));
    sTextLabelsCount = 0;
    render_hud();
    render_text_labels();
    memcpy(sTextLabels, saved, sizeof(saved));
    sTextLabelsCount = count;
}

static void vis_build_scene(struct GraphNodeRoot *root, Gfx *hud) {
    // Preserve the render walk's animation cursor. No pool, camera or
    // object is swapped and the viewer never queries collision physics.
    struct GeoAnimState anim = { gCurAnimType, gCurAnimEnabled, gCurrAnimFrame,
                                 gCurAnimTranslationMultiplier, gCurrAnimAttribute, gCurAnimData };
    struct GeoAnimState held = gGeoTempState;
    LookAt savedLookAt = lookAt;
    s16 stackIndex = gMatStackIndex;
    Gfx *head = gDisplayListHeadInChunk, *end = gDisplayListEndInChunk;

    sVisGfxPool.used = 0;
    sVisGfxPool.view = NULL;
    sVisGfxPool.particles = NULL;
    gDisplayListHeadInChunk = sVisGfxPool.master;
    gDisplayListEndInChunk = sVisGfxPool.master + ARRAY_COUNT(sVisGfxPool.master);
    init_rcp();
    geo_process_root(root, NULL, NULL, 0);
    if (hud) {
        gSPBranchList(gDisplayListHead++, hud);
    } else {
        vis_portable_hud();
        gSPEndDisplayList(gDisplayListHead++);
    }

    gDisplayListHeadInChunk = head;
    gDisplayListEndInChunk = end;
    gMatStackIndex = stackIndex;
    lookAt = savedLookAt;
    gGeoTempState = held;
    gCurAnimType = anim.type;
    gCurAnimEnabled = anim.enabled;
    gCurrAnimFrame = anim.frame;
    gCurAnimTranslationMultiplier = anim.translationMultiplier;
    gCurrAnimAttribute = anim.attribute;
    gCurAnimData = anim.data;
}

void sm64_vis_render_frame(Gfx *original) {
    Gfx *commands = original;
    struct GfxDimensions saved = gfx_current_dimensions;
    // A paused resize may precede the next SDL event poll.
    int w, h;
    if (emscripten_webgl_get_drawing_buffer_size(emscripten_webgl_get_current_context(), &w, &h)
            == EMSCRIPTEN_RESULT_SUCCESS && w > 0 && h > 0) {
        gfx_current_dimensions = (struct GfxDimensions) { w, h, (float) w / h };
    }
    if (gCurrentArea && gCurrentArea->camera && gCurrentArea->unk04 && !gWarpTransition.pauseRendering
        && (!original || vis_enabled())) {
        vis_build_scene(gCurrentArea->unk04, original ? sFrame.hud : NULL);
        commands = sVisGfxPool.master;
    }
    // Menus, the title sequence and full-screen transitions have no world.
    if (commands) gfx_run(commands);
    gfx_current_dimensions = saved;
}
#endif
