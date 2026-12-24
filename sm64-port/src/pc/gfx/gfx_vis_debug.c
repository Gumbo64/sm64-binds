#if defined(TARGET_WEB) && !defined(HEADLESS_VERSION)
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <emscripten.h>
#include <SDL2/SDL_opengles2.h>

#include "sm64.h"
#include "behavior_data.h"
#include "engine/math_util.h"
#include "engine/surface_load.h"
#include "game/camera.h"
#include "game/interaction.h"
#include "game/object_list_processor.h"
#include "gfx_vis.h"

// The streamed vertices all start with position and color.
// tx/tz hold two barycentric coordinates on terrain or the signed tangent
// for a rim stroke. WebGL often only supports a line width of one, even on
// high resolution framebuffers, so rim strokes are extruded in pixels.
typedef struct { u8 r, g, b, a; } Color;
typedef struct {
    f32 x, y, z;
    Color color;
    f32 tx, tz;
} Vertex;

// Extrude along the normal to the projected tangent, in framebuffer pixels.
// Keeping clip z and w untouched lets the scene's depth test cut the stroke.
#define EXTRUDE_STROKE \
    "    vec2 t=(d.xy*p.w-p.xy*d.w)/pixels;\n" \
    "    p.xy+=vec2(-t.y,t.x)*(width*p.w/max(length(t),1e-5))*pixels;\n"

static WEBGL_STORAGE float sVisTrailData[4096 * 4];

typedef struct {
    f32 x, y, z;
    Color color;
    f32 tx, ty, tz, side;
} TrailVertex;

// WebGL 1 allows fragment shaders without highp. On those devices keep
// the default perspective interpolation instead of multiplying by clip w.
#define TRAIL_VARYINGS \
    "varying lowp vec4 tint;\n" \
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
    "varying highp vec2 stroke;\n" \
    "#else\n" \
    "varying mediump vec2 stroke;\n" \
    "#endif\n"

// detail.xyz is a full 3D tangent. The sign of detail.w selects the side,
// its magnitude carries the dash phase. Interpolate in screen space for
// regular dashes even on a steep slope toward the camera.
static const char sTrailVS[] =
    "attribute vec3 position;attribute vec4 color;attribute vec4 detail;\n"
    "uniform mat4 mvp;uniform float aspect;uniform vec2 pixels;\n"
    TRAIL_VARYINGS
    "void main(){\n"
    "  vec4 p=mvp*vec4(position,1.);p.x*=aspect;\n"
    "  vec4 d=mvp*vec4(detail.xyz,0.);d.x*=aspect;\n"
    "  float width=2.25*sign(detail.w);\n"
    EXTRUDE_STROKE
    "  stroke=vec2(width,abs(detail.w)-1.);\n"
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "  stroke*=p.w;\n"
    "#endif\n"
    "  gl_Position=p;tint=color;\n"
    "}";

static const char sTrailFS[] =
    "precision mediump float;\n"
    TRAIL_VARYINGS
    "void main(){\n"
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "  highp vec2 px=stroke*gl_FragCoord.w;\n"
    "#else\n"
    "  vec2 px=stroke;\n"
    "#endif\n"
    "  float a=1.-smoothstep(1.25,2.25,abs(px.x));\n"
    "  if(tint.a<.99){\n"
    "    float x=mod(px.y+3.,16.);\n"
    "    a*=1.-smoothstep(4.5,5.5,abs(x-8.));\n"
    "  }\n"
    "  gl_FragColor=vec4(tint.rgb,tint.a*a);\n"
    "}";

struct VisProgram {
    GLuint id;
    GLint matrix, aspect, pixels;
};

struct Trail {
    struct VisProgram program;
    int count, current;
};

// Partition the existing 24-cylinder staging budget. Terrain, hitboxes and
// the ribbon stream in order, so their scratch vertices can share storage.
// Keep the same total size, including 16-byte aligned GLSL sources, so the
// viewer's object map stays valid. The upload survives batches and seeks.
#define ALIGNED_SIZE(array) ((sizeof(array) + 15) & ~15u)
enum {
    SIDES = 64, VERTS = SIDES * 8 + 2, INDICES = SIDES * 24,
    STREAM_BYTES = 24 * VERTS * sizeof(Vertex) - sizeof(sVisTrailData)
                   - sizeof(struct Trail) - ALIGNED_SIZE(sTrailVS) - ALIGNED_SIZE(sTrailFS),
    RINGS_PER_BATCH = STREAM_BYTES / (VERTS * sizeof(Vertex))
};

static WEBGL_STORAGE struct {
    struct VisProgram program;
    GLuint elements;
    GLint terrain;
    union {
        u8 storage[STREAM_BYTES];
        Vertex vertices[STREAM_BYTES / sizeof(Vertex)];
        TrailVertex trailVertices[STREAM_BYTES / sizeof(TrailVertex)];
    };
    Vec2f circle[SIDES];
    struct Mesh *mesh;
    struct Trail trail;
} sGL;

EMSCRIPTEN_KEEPALIVE float *vis_get_trail_buffer(void) {
    return sVisTrailData;
}

EMSCRIPTEN_KEEPALIVE int vis_get_trail_capacity(void) {
    return ARRAY_COUNT(sVisTrailData) / 4;
}

EMSCRIPTEN_KEEPALIVE void vis_set_trail(int enabled, int count, int current_idx) {
    if (!enabled || count < 0) count = 0;
    if (count > vis_get_trail_capacity()) count = vis_get_trail_capacity();
    sGL.trail.count = count;
    sGL.trail.current = current_idx >= 0 && current_idx < count ? current_idx : -1;
}

int vis_trail_enabled(void) {
    return sGL.trail.count >= 2;
}

static GLuint shader(GLenum type, const char *source) {
    GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &source, NULL);
    glCompileShader(id);
    GLint ok;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char message[512];
        glGetShaderInfoLog(id, sizeof(message), NULL, message);
        fprintf(stderr, "SM64 geometry shader: %s\n", message);
        glDeleteShader(id);
        return 0;
    }
    return id;
}

static void build_indices(void) {
    // Paint each far cap in full before the sides, then the near cap. Blending
    // the caps one segment at a time would leave radial seams on the sides.
    GLushort *indices = sm64_vis_alloc(sizeof(GLushort) * INDICES * RINGS_PER_BATCH);
    GLushort *p = indices;
    for (int j = 0; j < RINGS_PER_BATCH; ++j) {
        int base = j * VERTS;
        for (int i = 0; i < SIDES; ++i) {
            int a = base + 2 + 8 * i, b = base + 2 + 8 * ((i + 1) % SIDES);
            *p++ = base;     *p++ = a + 2; *p++ = b + 2;
        }
        for (int i = 0; i < SIDES; ++i) {
            int a = base + 2 + 8 * i, b = base + 2 + 8 * ((i + 1) % SIDES);
            *p++ = a;     *p++ = a + 1; *p++ = b;
            *p++ = a + 1; *p++ = b + 1; *p++ = b;
        }
        for (int i = 0; i < SIDES; ++i) {
            int a = base + 2 + 8 * i, b = base + 2 + 8 * ((i + 1) % SIDES);
            *p++ = base + 1; *p++ = b + 3; *p++ = a + 3;
        }
        for (int i = 0; i < SIDES; ++i) {
            for (int k = 4; k < 8; k += 2) {
                int a = base + 2 + 8 * i + k, b = base + 2 + 8 * ((i + 1) % SIDES) + k;
                *p++ = a;     *p++ = a + 1; *p++ = b;
                *p++ = a + 1; *p++ = b + 1; *p++ = b;
            }
        }
    }
    glGenBuffers(1, &sGL.elements);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sGL.elements);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (p - indices) * sizeof(*indices), indices, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    for (int i = 0; i < SIDES; ++i) {
        sGL.circle[i][0] = coss(i * (65536 / SIDES));
        sGL.circle[i][1] = sins(i * (65536 / SIDES));
    }
}

static void link_program(struct VisProgram *out, GLuint vs, GLuint fs) {
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "position");
    glBindAttribLocation(program, 1, "color");
    glBindAttribLocation(program, 2, "detail");
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char message[512];
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        fprintf(stderr, "SM64 geometry program: %s\n", message);
        glDeleteProgram(program);
        return;
    }
    out->id = program;
    out->matrix = glGetUniformLocation(program, "mvp");
    out->aspect = glGetUniformLocation(program, "aspect");
    out->pixels = glGetUniformLocation(program, "pixels");
}

static void init_program(void) {
    GLuint vs = shader(GL_VERTEX_SHADER,
        "attribute vec3 position;attribute vec4 color;attribute vec2 detail;\n"
        "uniform mat4 mvp;uniform float aspect;uniform vec2 pixels;\n"
        "uniform bool terrain;varying lowp vec4 tint;varying mediump vec3 edge;\n"
        "void main(){\n"
        "  vec4 p=mvp*vec4(position,1.);p.x*=aspect;\n"
        "  edge=vec3(detail,1.-detail.x-detail.y);\n"
        "  float width = length(detail);\n"
        "  if (!terrain && width > 0.) {\n"
        "    vec4 d=mvp*vec4(detail.x,0.,detail.y,0.);d.x*=aspect;\n"
        EXTRUDE_STROKE
        "  }\n"
        "  gl_Position = p; tint = color;\n"
        "}");
    // Compute each seam in the same fragment as the fill. Separate GL_LINES
    // interpolate a different Z on steep walls and blend shared edges twice.
    GLuint fs = shader(GL_FRAGMENT_SHADER,
        "#ifdef GL_OES_standard_derivatives\n"
        "#extension GL_OES_standard_derivatives : enable\n"
        "#define WIDTH (1.3*fwidth(edge))\n"
        "#else\n"
        "#define WIDTH vec3(.016)\n"
        "#endif\n"
        "precision mediump float;varying lowp vec4 tint;varying mediump vec3 edge;uniform bool terrain;\n"
        "void main(){\n"
        "  vec4 c=tint;\n"
        "  if (terrain) {\n"
        "    vec3 a=smoothstep(vec3(0),max(WIDTH,vec3(.0001)),edge);\n"
        "    float w=gl_FragCoord.w;\n"
        "    c.rgb*=(.8+.46*w/(w+.001))*(.32+.68*min(min(a.x,a.y),a.z));\n"
        "  }\n"
        "  gl_FragColor = c;\n"
        "}");
    link_program(&sGL.program, vs, fs);
    if (!sGL.program.id) return;
    sGL.terrain = glGetUniformLocation(sGL.program.id, "terrain");
    build_indices();
}

static Color shade(Color c, f32 light) {
    c.r = fminf(255, c.r * light);
    c.g = fminf(255, c.g * light);
    c.b = fminf(255, c.b * light);
    return c;
}

static Color surface_color(const struct Surface *s, int kind) {
    Color base;
    if (kind == VIS_WALLS) {
        base = fabsf(s->normal.x) > 0.707f ? (Color) { 76, 232, 107, 255 }
                                          : (Color) { 47, 196, 80, 255 };
    } else if (kind == VIS_CEILINGS) {
        base = (Color) { 232, 90, 90, 255 };
    } else {
        switch (s->type) {
            case SURFACE_BURNING:
                base = (Color) { 166, 114, 239, 255 }; break;
            case SURFACE_DEATH_PLANE:
            case SURFACE_VERTICAL_WIND:
                base = (Color) { 127, 113, 212, 255 }; break;
            case SURFACE_ICE:
            case SURFACE_SLIPPERY:
            case SURFACE_VERY_SLIPPERY:
            case SURFACE_HARD_SLIPPERY:
            case SURFACE_HARD_VERY_SLIPPERY:
            case SURFACE_NOISE_SLIPPERY:
            case SURFACE_NOISE_VERY_SLIPPERY:
            case SURFACE_NO_CAM_COL_SLIPPERY:
            case SURFACE_NO_CAM_COL_VERY_SLIPPERY:
                base = (Color) { 105, 158, 255, 255 }; break;
            default:
                base = (Color) { 122, 139, 255, 255 }; break;
        }
    }
    // Soft, fixed world lighting keeps the two wall projections identifiable
    // when flying around them. Give the underside a little bounced light.
    f32 key = 0.54f * s->normal.x + 0.74f * s->normal.y - 0.40f * s->normal.z;
    f32 ambient = kind == VIS_WALLS ? 1.02f : 0.94f;
    return shade(base, ambient + 0.12f * key + 0.12f * fmaxf(0, -s->normal.y));
}

static int surface_kind(const struct Surface *s) {
    return s->normal.y > 0.01f ? VIS_FLOORS : s->normal.y < -0.01f ? VIS_CEILINGS : VIS_WALLS;
}

struct Mesh {
    int count, firstDynamic;
    u8 owners[OBJECT_POOL_CAPACITY];
    Vertex *vertices;
    const struct Surface *list[];
};

// Snapshot only references to live triangles in the private frame arena.
// A model with no loaded collision (e.g. Mario is out of range) keeps its Z.
const u8 *gfx_vis_collect(void) {
    const SpatialPartitionCell (*grids[])[NUM_CELLS] = { gStaticSurfacePartition, gDynamicSurfacePartition };
    // With system malloc the allocation counters can include earlier levels.
    // Bound scratch space by references in the two live grids instead.
    u32 refs = 0;
    for (int grid = 0; grid < 2; ++grid) {
        for (int z = 0; z < NUM_CELLS; ++z) {
            for (int x = 0; x < NUM_CELLS; ++x) {
                for (int kind = 0; kind < 3; ++kind) {
                    for (const struct SurfaceNode *n = grids[grid][z][x][kind].next; n; n = n->next) refs++;
                }
            }
        }
    }
    // A triangle can be referenced by dozens of cells. The pools aren't
    // contiguous, so hash the actual pointers and retain traversal order.
    u32 size = 256;
    while (size < 2 * refs) size *= 2;
    const struct Surface **seen = sm64_vis_alloc(size * sizeof(*seen));
    memset(seen, 0, size * sizeof(*seen));
    struct Mesh *mesh = sm64_vis_alloc(sizeof(*mesh) + refs * sizeof(*mesh->list));
    memset(mesh, 0, sizeof(*mesh));
    int hasOwners = FALSE;
    for (int grid = 0; grid < 2; ++grid) {
        if (grid == 1) mesh->firstDynamic = mesh->count;
        for (int z = 0; z < NUM_CELLS; ++z) {
            for (int x = 0; x < NUM_CELLS; ++x) {
                for (int kind = 0; kind < 3; ++kind) {
                    for (const struct SurfaceNode *n = grids[grid][z][x][kind].next; n; n = n->next) {
                        const struct Surface *s = n->surface;
                        if (!s || !(sVisColFlags & surface_kind(s))) continue;
                        u32 hash = ((uintptr_t) s >> 3) * 2654435761u;
                        u32 i = (hash ^ (hash >> 16)) & (size - 1);
                        while (seen[i] && seen[i] != s) i = (i + 1) & (size - 1);
                        if (seen[i]) continue;
                        seen[i] = s;
                        mesh->list[mesh->count++] = s;
                        if (grid == 1 && s->object) {
                            uintptr_t offset = (uintptr_t) s->object - (uintptr_t) gObjectPool;
                            if (offset < OBJECT_POOL_CAPACITY * sizeof(struct Object)) {
                                mesh->owners[offset / sizeof(struct Object)] = TRUE;
                                hasOwners = TRUE;
                            }
                        }
                    }
                }
            }
        }
    }
    if (!hasOwners) mesh->firstDynamic = mesh->count;
    sGL.mesh = mesh;
    return hasOwners ? mesh->owners : NULL;
}

static void stage_surfaces(struct Mesh *mesh) {
    const int edges = sVisColFlags & VIS_EDGES;
    const int total = 3 * mesh->count;
    Vertex *vertices = total <= (int) ARRAY_COUNT(sGL.vertices)
                           ? sGL.vertices : sm64_vis_alloc(total * sizeof(Vertex));
    mesh->vertices = vertices;
    for (int i = 0; i < mesh->count; ++i) {
        const struct Surface *s = mesh->list[i];
        const s16 *v[] = { s->vertex1, s->vertex2, s->vertex3 };
        Color face = surface_color(s, surface_kind(s));
        for (int j = 0; j < 3; ++j) {
            const s16 *p = v[j];
            f32 u = edges ? j == 0 : 1.0f / 3;
            f32 w = edges ? j == 1 : 1.0f / 3;
            vertices[3 * i + j] = (Vertex) { p[0], p[1], p[2], face, u, w };
        }
    }
}

static void draw_surfaces(struct Mesh *mesh, int dynamic) {
    const int start = dynamic ? 3 * mesh->firstDynamic : 0;
    const int count = dynamic ? 3 * mesh->count - start : 3 * mesh->firstDynamic;
    if (!count) return;
    const int blend = !vis_replace_terrain();
    const int total = 3 * mesh->count;
    const int resolved = mesh->vertices != NULL;
    if (!resolved) stage_surfaces(mesh);
    // Model lists reuse the game's stream buffer between debug draws.
    glBufferData(GL_ARRAY_BUFFER, (start + count) * sizeof(Vertex), mesh->vertices, GL_STREAM_DRAW);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    // The game projects its vertices on the CPU, the collision shader on
    // the GPU. Allow a fraction of a pixel of slope-dependent Z error on
    // coplanar walls without pulling distant floors through other objects.
    const GLfloat slope = -0.125f;
    // Resolve both grids together before blending. Otherwise back faces
    // and stacked platforms would each tint the same pixel a second time.
    if (!resolved && (blend || dynamic)) {
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glPolygonOffset(slope, -3);
        glDrawArrays(GL_TRIANGLES, 0, total);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    if (blend) {
        glEnable(GL_BLEND);
        glBlendColor(0, 0, 0, sVisOpacity);
        glBlendFuncSeparate(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO, GL_ONE);
    }
    // One extra offset step wins against our depth prepass. Strict LESS
    // fixes the draw order of coincident faces and prevents double blends.
    glDepthFunc(GL_LESS);
    glPolygonOffset(slope, -4);
    glDrawArrays(GL_TRIANGLES, start, count);
    glDepthFunc(GL_LEQUAL);
    if (blend) {
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
}

typedef struct { Color side, cap, rim; f32 width; } Style;

static Style hitbox_style(const struct Object *o) {
    const BehaviorScript *b = o->behavior;
    if (o == gMarioObject) {
        return (Style) {{173, 141, 255, 14}, {190, 170, 255, 21}, {226, 210, 255, 136}, 1.3f};
    }
    if (b == bhvStar || b == bhvSpawnedStar || b == bhvSpawnedStarNoLevelExit
        || b == bhvStarSpawnCoordinates || b == bhvGrandStar || (o->oInteractType & INTERACT_STAR_OR_KEY)) {
        return (Style) {{255, 212, 14, 95}, {255, 235, 50, 134}, {37, 24, 3, 255}, 3.2f};
    }
    if (b == bhvExclamationBox || b == bhvBreakableBox || b == bhvBreakableBoxSmall
        || b == bhvJumpingBox || (o->oInteractType & INTERACT_BREAKABLE)) {
        return (Style) {{255, 110, 8, 104}, {255, 173, 26, 144}, {37, 14, 4, 255}, 3.2f};
    }
    if ((o->oInteractType & (INTERACT_COIN | INTERACT_CAP)) || b == bhv1Up
        || b == bhv1upWalking || b == bhv1upRunningAway || b == bhv1upSliding
        || b == bhv1upJumpOnApproach || b == bhvHidden1up || b == bhvHidden1upInPole
        || b == bhvHiddenBlueCoin || b == bhvRedCoin || b == bhvYellowCoin || b == bhvOneCoin) {
        return (Style) {{24, 246, 216, 47}, {85, 255, 231, 80}, {8, 46, 51, 215}, 1.8f};
    }
    if (!o->oInteractType && o->oIntangibleTimer < 0 && b != bhvWarp && b != bhvFadingWarp
        && b != bhvWarpPipe && b != bhvInstantActiveWarp && b != bhvAirborneWarp
        && b != bhvSmallBully && b != bhvBigBully && b != bhvBigBullyWithMinions) {
        // Even purely cosmetic objects inherit the default 50 x 100 bounds.
        // As many as 30 sparkles can overlap one star on a single frame.
        if (b == bhvSparkle || b == bhvSparkleSpawn || b == bhvSparkleParticleSpawner
            || b == bhvCelebrationStarSparkle || b == bhvCoinSparkles || b == bhvGoldenCoinSparkles
            || b == bhvMistParticleSpawner || b == bhvMistCircParticleSpawner
            || b == bhvWhitePuff1 || b == bhvWhitePuff2 || b == bhvWhitePuffSmoke
            || b == bhvWhitePuffSmoke2 || b == bhvWhitePuffExplosion) {
            return (Style) {{242, 45, 62, 1}, {255, 147, 42, 2}, {43, 16, 25, 8}, 0.8f};
        }
        return (Style) {{242, 45, 62, 5}, {255, 147, 42, 8}, {43, 16, 25, 36}, 1.0f};
    }
    return (Style) {{255, 20, 84, 103}, {255, 143, 36, 137}, {17, 6, 14, 255}, 2.8f};
}

static void cylinder(Vertex *v, const struct Object *obj, f32 scale) {
    Style style = hitbox_style(obj);
    f32 bottom = obj->oPosY - obj->hitboxDownOffset;
    f32 top = bottom + obj->hitboxHeight;
    f32 eyeY = sVisFreecamEnabled ? sFreecamPos[1] : gLakituState.pos[1];
    f32 farY = eyeY < (bottom + top) * 0.5f ? top : bottom;
    f32 nearY = farY == top ? bottom : top;
    f32 halfWidth = 0.5f * fmaxf(1, style.width * scale);
    *v++ = (Vertex) { obj->oPosX, farY, obj->oPosZ, style.cap, 0, 0 };
    *v++ = (Vertex) { obj->oPosX, nearY, obj->oPosZ, style.cap, 0, 0 };
    for (int i = 0; i < SIDES; i++) {
        f32 nx = sGL.circle[i][0], nz = sGL.circle[i][1];
        f32 x = obj->oPosX + obj->hitboxRadius * nx;
        f32 z = obj->oPosZ + obj->hitboxRadius * nz;
        f32 light = 0.95f + 0.07f * nx - 0.06f * nz;
        *v++ = (Vertex) { x, bottom, z, shade(style.side, light - 0.06f), 0, 0 };
        *v++ = (Vertex) { x, top, z, shade(style.side, light + 0.04f), 0, 0 };
        *v++ = (Vertex) { x, farY, z, style.cap, 0, 0 };
        *v++ = (Vertex) { x, nearY, z, style.cap, 0, 0 };
        for (int j = 0; j < 2; ++j) {
            f32 y = j ? top : bottom;
            *v++ = (Vertex) { x, y, z, style.rim, -nz * halfWidth, nx * halfWidth };
            *v++ = (Vertex) { x, y, z, style.rim, nz * halfWidth, -nx * halfWidth };
        }
    }
}

static void hitboxes(const float m[4][4], int height) {
    struct Box { const struct Object *obj; f32 depth; } boxes[OBJECT_POOL_CAPACITY];
    int count = 0;
    for (int i = 0; i < OBJECT_POOL_CAPACITY; ++i) {
        const struct Object *obj = &gObjectPool[i];
        if (!obj->activeFlags || !obj->hitboxHeight || !obj->hitboxRadius) continue;
        f32 y = obj->oPosY - obj->hitboxDownOffset + 0.5f * obj->hitboxHeight;
        f32 depth = obj->oPosX * m[0][3] + y * m[1][3] + obj->oPosZ * m[2][3] + m[3][3];
        int j = count++;
        while (j > 0 && boxes[j - 1].depth < depth) {
            boxes[j] = boxes[j - 1];
            --j;
        }
        boxes[j] = (struct Box) { obj, depth };
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sGL.elements);
    int used = 0;
    for (int i = 0; i < count; ++i) {
        cylinder(&sGL.vertices[used * VERTS], boxes[i].obj, fminf(2, height / 720.0f));
        if (++used == RINGS_PER_BATCH || i == count - 1) {
            glBufferData(GL_ARRAY_BUFFER, used * VERTS * sizeof(Vertex), sGL.vertices, GL_STREAM_DRAW);
            glDrawElements(GL_TRIANGLES, used * INDICES, GL_UNSIGNED_SHORT, NULL);
            used = 0;
        }
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

static Color trail_gradient(u32 from, u32 to, f32 t) {
    Color c;
    c.r = (1 - t) * (from >> 16) + t * (to >> 16) + 0.5f;
    c.g = (1 - t) * ((from >> 8) & 255) + t * ((to >> 8) & 255) + 0.5f;
    c.b = (1 - t) * (from & 255) + t * (to & 255) + 0.5f;
    c.a = 255;
    return c;
}

static Color trail_color(f32 fvel) {
    f32 v = fabsf(fvel);
    if (v < 32)  return trail_gradient(0x3b82f6, 0x06b6d4, v / 32);
    if (v < 65)  return trail_gradient(0x10b981, 0x84cc16, (v - 32) / 33);
    if (v < 160) return trail_gradient(0xfacc15, 0xf97316, (v - 65) / 95);
    if (v < 240) return trail_gradient(0xef4444, 0xf43f5e, (v - 160) / 80);
    return trail_gradient(0xf43f5e, 0xec4899, fminf(1, (v - 240) / 80));
}

static f32 trail_distance_sq(const f32 *a, const f32 *b) {
    f32 dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    return dx * dx + dy * dy + dz * dz;
}

// Smooth joins use the secant through both neighbors. At a reversal the
// secant can vanish or point backwards, so keep each segment's own tangent.
static int trail_join(const f32 *a, const f32 *b, const f32 *c) {
    return (b[0] - a[0]) * (c[0] - b[0]) + (b[1] - a[1]) * (c[1] - b[1])
         + (b[2] - a[2]) * (c[2] - b[2]) > 0;
}

static TrailVertex trail_vertex(const f32 *p, const f32 *prev, const f32 *next,
                                int future, f32 phase) {
    Color color = future ? (Color) { 177, 244, 255, 178 } : trail_color(p[3]);
    return (TrailVertex) { p[0], p[1] + 28.0f, p[2], color,
                           next[0] - prev[0], next[1] - prev[1], next[2] - prev[2], phase + 1 };
}

static f32 trail_pixel_length(const float m[4][4], f32 scaleX, f32 scaleY,
                              TrailVertex *a, TrailVertex *b) {
    // Clip the preview centerline to the near plane before dividing by w.
    // Only the two temporary vertices change, never the uploaded samples.
    f32 p[4], q[4];
    for (int i = 0; i < 4; ++i) {
        p[i] = a->x * m[0][i] + a->y * m[1][i] + a->z * m[2][i] + m[3][i];
        q[i] = b->x * m[0][i] + b->y * m[1][i] + b->z * m[2][i] + m[3][i];
    }
    f32 nearA = p[2] + p[3], nearB = q[2] + q[3];
    if (nearA < 0 && nearB < 0) return 0;
    if (nearA < 0 || nearB < 0) {
        f32 t = nearA / (nearA - nearB);
        TrailVertex *v = nearA < 0 ? a : b;
        v->x = a->x + t * (b->x - a->x);
        v->y = a->y + t * (b->y - a->y);
        v->z = a->z + t * (b->z - a->z);
        f32 *clip = nearA < 0 ? p : q;
        for (int j = 0; j < 4; ++j) clip[j] = p[j] + t * (q[j] - p[j]);
    }
    f32 dx = (q[0] / q[3] - p[0] / p[3]) * scaleX;
    f32 dy = (q[1] / q[3] - p[1] / p[3]) * scaleY;
    return sqrtf(dx * dx + dy * dy);
}

static void flush_trail(int count) {
    glBufferData(GL_ARRAY_BUFFER, count * sizeof(TrailVertex), sGL.trailVertices, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, count);
}

static void draw_trail(const float m[4][4], f32 aspect, int width, int height) {
    const struct Trail *trail = &sGL.trail;
    const f32 maxStepSq = 1500.0f * 1500.0f;
    int used = 0;
    f32 phase = 0;
    for (int i = 0; i + 1 < trail->count; ++i) {
        const f32 *p = sVisTrailData + 4 * i, *q = p + 4;
        f32 d2 = trail_distance_sq(p, q);
        if (!(d2 <= maxStepSq) || !isfinite(p[3]) || !isfinite(q[3])) {
            phase = 0;
            continue;
        }
        if (d2 == 0) continue;
        const f32 *prev = p, *next = q;
        if (i > 0 && trail_distance_sq(p - 4, p) <= maxStepSq && trail_join(p - 4, p, q)) prev = p - 4;
        if (i + 2 < trail->count && trail_distance_sq(q, q + 4) <= maxStepSq && trail_join(p, q, q + 4)) next = q + 4;
        int future = trail->current >= 0 && i >= trail->current;
        TrailVertex a = trail_vertex(p, prev, q, future, phase);
        TrailVertex b = trail_vertex(q, p, next, future, phase);
        if (future) {
            phase += trail_pixel_length(m, width * aspect * 0.5f, height * 0.5f, &a, &b);
            b.side = phase + 1;
            phase -= 16 * floorf(phase / 16);
        }
        if (used + 6 > (int) ARRAY_COUNT(sGL.trailVertices)) {
            flush_trail(used);
            used = 0;
        }
        TrailVertex *v = &sGL.trailVertices[used];
        v[0] = a; v[1] = a; v[2] = b;
        v[3] = b; v[4] = a; v[5] = b;
        v[1].side = v[4].side = -a.side;
        v[5].side = -b.side;
        used += 6;
    }
    if (used) flush_trail(used);
}

void gfx_vis_draw(uint32_t tag, const float matrix[4][4], float aspect, int width, int height) {
    if (tag == VIS_OCCLUDERS) {
        // Keep the fully textured scene as the blend destination. Only the
        // opaque/cutout depth of non-owners is replayed before VIS_DYNAMIC.
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDepthMask(GL_TRUE);
        glClear(GL_DEPTH_BUFFER_BIT);
        return;
    }
    if (tag == VIS_WORLD) glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (width <= 0 || height <= 0) return;
    const int trail = tag == VIS_TRAIL;
    const int terrain = tag == VIS_WORLD || tag == VIS_DYNAMIC;
    struct VisProgram *program = trail ? &sGL.trail.program : &sGL.program;
    if (!program->id) {
        if (trail) {
            GLuint vs = shader(GL_VERTEX_SHADER, sTrailVS);
            GLuint fs = shader(GL_FRAGMENT_SHADER, sTrailFS);
            link_program(program, vs, fs);
        } else {
            init_program();
        }
        if (!program->id) return;
    }
    // The N64 interpreter has flushed its batch. Reuse its bound streaming
    // VBO and depth attachment, then return the attributes to its shader.
    glUseProgram(program->id);
    glUniformMatrix4fv(program->matrix, 1, GL_FALSE, &matrix[0][0]);
    glUniform1f(program->aspect, aspect);
    if (!trail) glUniform1i(sGL.terrain, terrain);
    glUniform2f(program->pixels, 2.0f / width, 2.0f / height);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    for (int i = 0; i < 3; ++i) glEnableVertexAttribArray(i);
    const GLsizei stride = trail ? sizeof(TrailVertex) : sizeof(Vertex);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, NULL);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void *) offsetof(Vertex, color));
    glVertexAttribPointer(2, trail ? 4 : 2, GL_FLOAT, GL_FALSE, stride, (void *) offsetof(Vertex, tx));
    if (terrain) {
        draw_surfaces(sGL.mesh, tag == VIS_DYNAMIC);
        if (tag == VIS_DYNAMIC) glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
        glDepthMask(GL_FALSE);
        glEnable(GL_BLEND);
        if (trail) draw_trail(matrix, aspect, width, height);
        else hitboxes(matrix, height);
    }
    for (int i = 0; i < 3; ++i) glDisableVertexAttribArray(i);
}
#endif
