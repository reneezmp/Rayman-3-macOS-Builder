/* The graphics state that the Metal half reads, and the calls between the halves. */
#ifndef PK_D3D8_H
#define PK_D3D8_H
#include "win.h"
#include "com.h"

enum {
  D3DRS_ZENABLE = 7, D3DRS_SHADEMODE = 9, D3DRS_ZWRITEENABLE = 14, D3DRS_ALPHATESTENABLE = 15,
  D3DRS_SRCBLEND = 19, D3DRS_DESTBLEND = 20, D3DRS_CULLMODE = 22, D3DRS_ZFUNC = 23,
  D3DRS_ALPHAREF = 24, D3DRS_ALPHAFUNC = 25, D3DRS_DITHERENABLE = 26, D3DRS_ALPHABLENDENABLE = 27,
  D3DRS_FOGENABLE = 28, D3DRS_SPECULARENABLE = 29, D3DRS_FOGCOLOR = 34, D3DRS_FOGSTART = 36,
  D3DRS_FOGEND = 37, D3DRS_STENCILENABLE = 52, D3DRS_STENCILFAIL = 53, D3DRS_STENCILZFAIL = 54,
  D3DRS_STENCILPASS = 55, D3DRS_STENCILFUNC = 56, D3DRS_STENCILREF = 57, D3DRS_STENCILMASK = 58,
  D3DRS_STENCILWRITEMASK = 59, D3DRS_CLIPPING = 136, D3DRS_LIGHTING = 137, D3DRS_AMBIENT = 139, D3DRS_COLORVERTEX = 141, D3DRS_LOCALVIEWER = 142, D3DRS_FOGVERTEXMODE = 140,
  D3DRS_NORMALIZENORMALS = 143, D3DRS_DIFFUSEMATERIALSOURCE = 145, D3DRS_SPECULARMATERIALSOURCE = 146, D3DRS_AMBIENTMATERIALSOURCE = 147,
  D3DRS_EMISSIVEMATERIALSOURCE = 148, D3DRS_COLORWRITEENABLE = 168, D3DRS_BLENDOP = 171
};
enum {
  D3DTSS_COLOROP = 1, D3DTSS_COLORARG1 = 2, D3DTSS_COLORARG2 = 3, D3DTSS_ALPHAOP = 4,
  D3DTSS_ALPHAARG1 = 5, D3DTSS_ALPHAARG2 = 6, D3DTSS_TEXCOORDINDEX = 11, D3DTSS_ADDRESSU = 13,
  D3DTSS_ADDRESSV = 14, D3DTSS_MAGFILTER = 16, D3DTSS_MINFILTER = 17, D3DTSS_MIPFILTER = 18,
  D3DTSS_TEXTURETRANSFORMFLAGS = 24
};
enum {
  D3DFVF_XYZ = 2, D3DFVF_XYZRHW = 4, D3DFVF_NORMAL = 16, D3DFVF_DIFFUSE = 64,
  D3DFVF_TEX1 = 0x100, D3DFVF_TEX2 = 0x200
};

/* One parsed D3D8 vertex shader declaration: where its inputs live in the two streams. */
typedef struct {
  u32 fmt;
  u8 pos_stream, pos_off, nrm_stream, nrm_off, col_stream, col_off;
  u8 tex_stream[3], tex_off[3];
  u8 uses1, max0, max1;
} VDecl;
#define MAX_VDECL 64
typedef struct {
  ComHeader h;
  u32 d3d, backbuffer;
  u32 pp[13];
  u32 render[256];
  u32 texstage[8][32];
  u32 transforms[264][16];
  u32 material[17];
  u32 light[8][26];
  u32 light_on[8];
  u32 viewport[6];
  u32 streams[16][2];
  u32 indices, base_vertex;
  u32 textures[8];
  u32 vshader, next_vshader;
  VDecl vdecl[MAX_VDECL];
  u32 render_target, depth_surface;
  u32 matrix_dirty;
  u32 palette[16][256], palette_version[16], palette_now;   /* entries as the game gives them: red, green, blue, flags */
} Device;

typedef struct {
  ComHeader h;
  u32 device, owner;
  u32 width, height, format, usage, pool, size, pitch, data;
  u32 locked, lockflags;
  u32 level;
} Surface;

typedef struct {
  ComHeader h;
  u32 device, width, height, levels, usage, format, pool;
  u32 surfaces[16];
} Texture;

typedef struct {
  ComHeader h;
  u32 device, size, usage, fvf, format, pool, data;
  u32 locked, lock_offset, lock_size, lock_flags;
} Buffer;

/* Vertex formats the renderer understands: position (2, or 4 with screen coordinates), normal, two colours, up to 8 texture coordinates of 2 numbers, of which a texture stage may use the first 3. */
static inline int fvf_known(u32 f) { return ((f & 0xe) == 2 || ((f & 0xe) == 4 && !(f & 0x10))) && !(f & ~0xfd6u) && (f >> 8) <= 8; }
static inline u32 fvf_size(u32 f) { return ((f & 0xe) == 4 ? 16 : 12) + (f & 0x10 ? 12 : 0) + (f & 0x40 ? 4 : 0) + (f & 0x80 ? 4 : 0) + 8 * (f >> 8 & 15); }

static inline Device *get_device(u32 obj) { return (Device *)(M + obj); }
static inline Surface *get_surface(u32 obj) { return (Surface *)(M + obj); }
static inline Texture *get_texture(u32 obj) { return (Texture *)(M + obj); }
static inline Buffer *get_buffer(u32 obj) { return (Buffer *)(M + obj); }

/* Formats: 21 is 32-bit colour, 41 is one byte that picks a colour from a palette (textures only, the water ripples). */
static inline u32 format_bytes(u32 f) { return f == 41 ? 1 : 4; }
void pk_dump_texture(u32 obj);

/* metal.m */

void gfx_init(u32 width, u32 height);
void gfx_clear(const u32 *vp, u32 flags, u32 color, float depth, u32 stencil);
void gfx_video_draw(int on);                  /* the next draws in screen coordinates are a film, which fills the picture's width */
void gfx_clear_rect(u32 x0, u32 y0, u32 x1, u32 y1, u32 flags, u32 color, float depth, u32 stencil);
void gfx_draw(Device *d, u32 prim, u32 start, u32 count, int indexed);   /* start: the first index, or the first vertex when not indexed */
void gfx_present(void);
void gfx_read_backbuffer(u8 *out, u32 pitch, u32 w, u32 h);
void gfx_write_backbuffer(const u8 *in, u32 pitch, u32 x, u32 y, u32 w, u32 h, u32 full_w, u32 full_h);   /* only this part */
void gfx_texture_changed(u32 obj, u32 level);
void gfx_buffer_changed(u32 obj);
enum { GFX_TEXTURE, GFX_BUFFER, GFX_DEVICE };
void gfx_release(u32 obj, int kind);
/* Display geometry (display.c): the game mode, the target picture and the 4:3 content area. */
void pk_display_settings(int wide, int height, int vsync);     /* from the game's part, at the start and when the player changes them; height 0 = the window's own */
void pk_display_set_game(u32 w, u32 h);
void pk_display_set_window(u32 w, u32 h);
int pk_display_sync(void);
int pk_display_wants_wide(void);
int pk_display_vsync(void);
int pk_display_wide(void);
u32 pk_display_game_w(void);
u32 pk_display_game_h(void);
u32 pk_display_target_w(void);
u32 pk_display_target_h(void);
void pk_display_area(u32 *x, u32 *y, u32 *w, u32 *h);
double pk_display_k(void);
/* window.m */
void pk_window_create(void *metal_device);     /* first thread */
void *pk_window_layer(void);                   /* the CAMetalLayer, 0 before there is a window */
void pk_window_vsync(int on);
void pk_window_picture(int counted);           /* a picture is about to be shown (0), was handed over (1): keys and tests */
void pk_keyboard_copy(u8 *out, u32 n);         /* DirectInput's key numbers, 0x80 = down */
int pk_window_active(void);
#endif
