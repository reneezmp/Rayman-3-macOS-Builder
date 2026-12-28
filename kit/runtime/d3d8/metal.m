/* The Metal half of Direct3D 8: draws what d3d8.c keeps, and shows it in window.m's window. */
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <ImageIO/ImageIO.h>
#include <mach/mach.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdbool.h>
#include <unistd.h>
#include "gfx.h"
#include "com.h"
#include "d3d8.h"
int (*pk_overlay)(unsigned w, unsigned h, PkOverlay *out);
static int vsync_wanted(void);

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

static const char *shader_src =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"constant int FMT [[function_constant(0)]]; constant bool LIT [[function_constant(1)]]; constant bool FOGON [[function_constant(2)]];\n"
"constant int TCI0 [[function_constant(3)]]; constant int TCI1 [[function_constant(4)]];\n"
"constant bool TTF0 [[function_constant(5)]]; constant bool TTF1 [[function_constant(6)]];\n"
"constant bool FLAT [[function_constant(7)]]; constant bool ATEST [[function_constant(8)]]; constant int AFUNC [[function_constant(9)]];\n"
"constant bool NORM [[function_constant(24)]]; constant bool VIDEO [[function_constant(25)]];\n"
"constant int OP0 [[function_constant(10)]]; constant int A10 [[function_constant(11)]]; constant int A20 [[function_constant(12)]];\n"
"constant int AOP0 [[function_constant(13)]]; constant int AA10 [[function_constant(14)]]; constant int AA20 [[function_constant(15)]]; constant bool HAS0 [[function_constant(16)]];\n"
"constant int OP1 [[function_constant(17)]]; constant int A11 [[function_constant(18)]]; constant int A21 [[function_constant(19)]];\n"
"constant int AOP1 [[function_constant(20)]]; constant int AA11 [[function_constant(21)]]; constant int AA21 [[function_constant(22)]]; constant bool HAS1 [[function_constant(23)]];\n"
"struct U { float4x4 wvp, wv, w; float4x4 tm[2]; float4 fogc; float2 size, fog; float aref; int stride; float2 vsize; int stride1; uchar pos_stream, pos_off, nrm_stream, nrm_off, col_stream, col_off; uchar tex_stream[3], tex_off[3]; float4 vrect; };\n"
"struct Light { float4 diffuse, ambient, pos, dir, att; };  /* pos.w: range, dir.w: 1 for a point light */\n"
"struct Lights { float4 diffuse, emissive, ambient, scene; int n, vertex_colour, ambient_source, emissive_source; Light l[8]; };\n"
"struct V { float4 pos [[position, invariant]]; float4 col; float4 fcol [[flat]]; float2 uv0, uv1; float fog; };\n"
"static inline float rf(device const uchar *p, int o) { return *(device const float *)(p + o); }\n"
"static inline float4 rc(device const uchar *p, int o) { return unpack_unorm4x8_to_float(*(device const uint *)(p + o)).zyxw; }\n"
"/* FMT is the register set and the declaration in U says where each input lives in the two vertex streams. */\n"
"vertex V vs(uint id [[vertex_id]], device const uchar *v0 [[buffer(0)]], device const uchar *v1 [[buffer(1)]], constant U &u [[buffer(2)]], constant Lights &li [[buffer(3)]]) {\n"
" const bool RHW = (FMT & 0xe) == 4, NRM = (FMT & 0x10) != 0; const int NTEX = FMT >> 8;\n"
" const int M0 = TCI0 & 0xffff0000, M1 = TCI1 & 0xffff0000; const int I0 = (TCI0 & 0xffff) < 3 ? (TCI0 & 0xffff) : 0, I1 = (TCI1 & 0xffff) < 3 ? (TCI1 & 0xffff) : 0; const bool GEN = M0 != 0 || M1 != 0;\n"
" V o; device const uchar *p0 = v0 + id * u.stride, *p1 = v1 + id * u.stride1; float4 c = float4(1); float2 t[3] = {float2(0), float2(0), float2(0)}; o.fog = 1;\n"
" device const uchar *pp = u.pos_stream ? p1 : p0; float3 pos = float3(rf(pp, u.pos_off), rf(pp, u.pos_off + 4), rf(pp, u.pos_off + 8));\n"
" float3 n = float3(0); if (NRM) { device const uchar *np = u.nrm_stream ? p1 : p0; n = float3(rf(np, u.nrm_off), rf(np, u.nrm_off + 4), rf(np, u.nrm_off + 8)); }\n"
" if (FMT & 0x40) { device const uchar *cp = u.col_stream ? p1 : p0; c = rc(cp, u.col_off); }\n"
" for (int i = 0; i < 3 && i < (NTEX & 15); i++) { device const uchar *tp = u.tex_stream[i] ? p1 : p0; t[i] = float2(rf(tp, u.tex_off[i]), rf(tp, u.tex_off[i] + 4)); }\n"
" float3 cp = float3(0), cn = float3(0);\n"
" if (RHW) { float w = 1 / rf(pp, u.pos_off + 12); if (VIDEO) { float sx = 2.0 / (u.vrect.z - u.vrect.x), sy = sx * (u.vsize.x / u.vsize.y); o.pos = float4((pos.x - u.vrect.x) * sx - 1, -(pos.y - (u.vrect.y + u.vrect.w) * 0.5) * sy, pos.z, 1) * w; } else { float2 at = u.vrect.x > 0 ? floor(pos.xy / u.size * u.vsize + 0.01) / u.vsize : (pos.xy + 0.5) / u.size;   /* vrect.x: a plain shape, see snap */\n"
"  o.pos = float4(at.x * 2 - 1, 1 - at.y * 2, pos.z, 1) * w; } }\n"
" else { float4 q = float4(pos, 1); o.pos = u.wvp * q; o.pos.x += o.pos.w / u.vsize.x; o.pos.y -= o.pos.w / u.vsize.y;\n"
"  if (LIT) { float3 X = u.w[0].xyz, Y = u.w[1].xyz, Z = u.w[2].xyz; float det = dot(X, cross(Y, Z));   /* normals need the inverse matrix: the game squashes and stretches its animals */\n"
"   n = det == 0 ? float3(0) : (cross(Y, Z) * n.x + cross(Z, X) * n.y + cross(X, Y) * n.z) / det; if (NORM) n /= max(length(n), 1e-20);\n"
"   float3 at = (u.w * q).xyz; float4 md = li.vertex_colour ? c : li.diffuse; float3 ma = li.ambient_source == 1 ? c.rgb : li.ambient.rgb, me = li.emissive_source == 1 ? c.rgb : li.emissive.rgb; float3 amb = li.scene.rgb, dif = float3(0);\n"
"   for (int i = 0; i < li.n; i++) { constant Light &l = li.l[i]; float3 d = -l.dir.xyz; float a = 1;\n"
"    if (l.dir.w != 0) { d = l.pos.xyz - at; float r = length(d); a = r > l.pos.w ? 0.0 : 1 / max(1e-6, l.att.x + r * (l.att.y + r * l.att.z)); d /= max(r, 1e-6); }\n"
"    amb += a * l.ambient.rgb; dif += a * l.diffuse.rgb * saturate(dot(n, d)); }\n"
"   c = float4(me + ma * amb + md.rgb * dif, md.a); }\n"
"  if (GEN) { float3 wn = n; if (!LIT && NRM) { float3 X = u.w[0].xyz, Y = u.w[1].xyz, Z = u.w[2].xyz; float det = dot(X, cross(Y, Z)); wn = det == 0 ? float3(0) : (cross(Y, Z) * n.x + cross(Z, X) * n.y + cross(X, Y) * n.z) / det; } if (NORM) wn /= max(length(wn), 1e-20); cp = (u.wv * q).xyz; cn = (u.wv * float4(wn, 0)).xyz; }\n"
"  if (FOGON) o.fog = saturate((u.fog.y - (u.wv * q).z) / (u.fog.y - u.fog.x)); }\n"
" c = saturate(c);\n"
" float2 uv0 = (M0 == 0 && I0 < (NTEX & 15)) ? t[I0] : t[0]; float2 uv1 = (M1 == 0 && I1 < (NTEX & 15)) ? t[I1] : t[0];\n"
" if (!RHW) {\n"
"  if (M0 == 0x10000) uv0 = cn.xy; else if (M0 == 0x20000) uv0 = cp.xy; else if (M0 == 0x30000) { float3 I = normalize(cp); float3 N = normalize(cn); uv0 = reflect(I, N).xy; }\n"
"  if (M1 == 0x10000) uv1 = cn.xy; else if (M1 == 0x20000) uv1 = cp.xy; else if (M1 == 0x30000) { float3 I = normalize(cp); float3 N = normalize(cn); uv1 = reflect(I, N).xy; }\n"
" }\n"
" o.col = c; o.fcol = c; o.uv0 = uv0; o.uv1 = uv1;\n"
" if (!RHW) { if (TTF0) o.uv0 = (u.tm[0] * float4(o.uv0, 1, 0)).xy; if (TTF1) o.uv1 = (u.tm[1] * float4(o.uv1, 1, 0)).xy; } return o; }\n"
"static inline float4 arg(int a, float4 d, float4 c, float4 t) { return a == 0 ? d : a == 1 ? c : t; }\n"
"static inline float4 op(int k, float4 a, float4 b, float4 c) { return k == 2 ? a : k == 3 ? b : k == 4 ? a * b : k == 5 ? saturate(a * b * 2) : c; }\n"
"fragment float4 fs(V i [[stage_in]], constant U &u [[buffer(2)]], texture2d<float> t0 [[texture(0)]], texture2d<float> t1 [[texture(1)]], sampler s0 [[sampler(0)]], sampler s1 [[sampler(1)]]) {\n"
" float4 d = FLAT ? i.fcol : i.col; float4 c = d; float4 tx0 = HAS0 ? t0.sample(s0, i.uv0) : float4(1); float4 tx1 = HAS1 ? t1.sample(s1, i.uv1) : float4(1);\n"
" if (OP0 != 1) { float4 x = op(OP0, arg(A10, d, c, tx0), arg(A20, d, c, tx0), c); float4 y = op(AOP0, arg(AA10, d, c, tx0), arg(AA20, d, c, tx0), c); c = float4(x.rgb, y.a);\n"
"  if (OP1 != 1) { x = op(OP1, arg(A11, d, c, tx1), arg(A21, d, c, tx1), c); y = op(AOP1, arg(AA11, d, c, tx1), arg(AA21, d, c, tx1), c); c = float4(x.rgb, y.a); } }\n"
" if (ATEST) { bool pass = true; if (AFUNC == 1) pass = false; else if (AFUNC == 2) pass = c.a < u.aref; else if (AFUNC == 3) pass = c.a == u.aref; else if (AFUNC == 4) pass = c.a <= u.aref; else if (AFUNC == 5) pass = c.a > u.aref; else if (AFUNC == 6) pass = c.a != u.aref; else if (AFUNC == 7) pass = c.a >= u.aref; if (!pass) discard_fragment(); }\n"
" if (FOGON) c.rgb = mix(u.fogc.rgb, c.rgb, i.fog); return c; }\n"
"struct PV { float4 pos [[position]]; float2 uv; };\n"
"vertex PV pvs(uint id [[vertex_id]], constant float4 &r [[buffer(0)]]) { float2 p[4] = {float2(-r.x, -r.y), float2(r.x, -r.y), float2(-r.x, r.y), float2(r.x, r.y)}; float2 t[4] = {float2(0, 1), float2(1, 1), float2(0, 0), float2(1, 0)}; PV o; o.pos = float4(p[id], 0, 1); o.uv = t[id]; return o; }\n"
"fragment float4 pfs(PV i [[stage_in]], texture2d<float> pic [[texture(0)]], sampler s [[sampler(0)]]) { float4 p = pic.sample(s, i.uv); return float4(p.rgb, 1); }\n"
"struct TV { float4 pos [[position]]; float2 uv; };\n"
"vertex TV tvs(uint id [[vertex_id]], constant float4 &r [[buffer(0)]]) { float2 p[4] = {float2(r.x, r.y), float2(r.z, r.y), float2(r.x, r.w), float2(r.z, r.w)}; float2 t[4] = {float2(0, 1), float2(1, 1), float2(0, 0), float2(1, 0)}; TV o; o.pos = float4(p[id], 0, 1); o.uv = t[id]; return o; }\n"
"fragment float4 tfs(TV i [[stage_in]], texture2d<float> tex [[texture(0)]], sampler s [[sampler(0)]], constant float &alpha [[buffer(1)]]) { return tex.sample(s, i.uv) * alpha; }\n"
"struct CV { float4 pos [[position]]; };\n"
"vertex CV cvs(uint id [[vertex_id]], constant float4 *c [[buffer(0)]]) { CV o; o.pos = float4((id & 1) ? 1 : -1, (id & 2) ? 1 : -1, c[1].x, 1); return o; }\n"
"fragment float4 cfs(constant float4 *c [[buffer(0)]]) { return c[0]; }\n";

typedef struct {
  float wvp[16], wv[16], w[16];
  float tm[2][16];
  float fogc[4];
  float size[2], fog[2], aref;
  int stride;
  float vsize[2];
  int stride1;
  u8 pos_stream, pos_off, nrm_stream, nrm_off, col_stream, col_off;
  u8 tex_stream[3], tex_off[3];
  float vrect[4];
} U;
_Static_assert(sizeof(U) == 400, "uniform size");
typedef struct { float diffuse[4], emissive[4], ambient[4], scene[4]; int n, vertex_colour, ambient_source, emissive_source; struct { float diffuse[4], ambient[4], pos[4], dir[4], att[4]; } l[8]; } Lights;

@interface GfxTexture : NSObject
@property (strong) id<MTLTexture> tex;
@property (strong) NSMutableDictionary<NSNumber *, id<MTLTexture>> *palettes;
@property (assign) u32 used_picture;
@property (assign) u32 dirty;
@property (assign) int same;                  /* 0 = not looked yet, else see same_everywhere */
@end
@implementation GfxTexture
@end

typedef struct { u32 lo, hi, pic; } Span;
#define SPANS 64
@interface GfxBuffer : NSObject
@property (strong) id<MTLBuffer> current;
@property (strong) NSMutableArray *retired;
@property (assign) Span *spans;              /* what was changed in the current buffer lately */
@end
@implementation GfxBuffer
- (instancetype)init { if ((self = [super init])) { _retired = [NSMutableArray new]; _spans = calloc(SPANS, sizeof(Span)); } return self; }
- (void)dealloc { free(_spans); }
@end

@interface GfxRetired : NSObject
@property (strong) id<MTLBuffer> buffer;
@property (assign) u32 picture;
@end
@implementation GfxRetired
@end

@interface GfxFlight : NSObject
@property (strong) id<MTLCommandBuffer> cb;
@property (assign) u32 picture;
@property (strong) NSMutableArray *resources;
@end
@implementation GfxFlight
@end

static id<MTLDevice> dev;
void *pk_metal_device(void) { return (__bridge void *)dev; }
static id<MTLCommandQueue> queue;
static id<MTLLibrary> lib;
static id<MTLTexture> rt, ds, white;
static id<MTLCommandBuffer> cb;
static id<MTLRenderCommandEncoder> enc;
static u32 W, H;                               /* the render target */
static u32 GW, GH;                             /* the game's own 4:3 mode */
static NSMutableDictionary *textures, *buffers;
static NSMutableArray *pipes, *depths, *samplers, *inflight;
static NSMutableArray *pending_resources;
static u32 ndraw;
static int hidden, stats_on;

static const char *shot_dir, *shot_at;
static u32 step_pic, step_n;
static double *all_ms, *cpu_ms, *gpu_ms;      /* of each picture: all the time, without waiting, graphics chip */
static double waited_ms;                      /* in this picture, for the screen or the graphics chip */
static int novsync;
static int video_on;
static u32 target_pic;
static void target_resize_now(u32 pic);
static int drawlog_on; static u32 drawlog_first, drawlog_last;
static u64 shown_ns;
static u32 stat_cap;
static u32 first_game_pic, last_picture;
static double loading_seconds, rss_loading, rss_end;
static u64 start_ns, last_present_ns;
static void *pool_token;
static u32 pool_picture;
static float cached_wv[16], cached_wvp[16], cached_wvp_wide[16];
static float cached_wide_k = 1.0f;
static int have_enc;
static id<MTLRenderPipelineState> last_ps;
static id<MTLDepthStencilState> last_zs;
static u32 last_cull, last_ref;
static id<MTLBuffer> last_v0, last_v1;
static id<MTLTexture> last_t0, last_t1;
static id<MTLSamplerState> last_s0, last_s1;
static u32 last_vp[6]; static int last_vp_valid;
static id<MTLRenderPipelineState> display_pipe;
static id<MTLSamplerState> display_sampler;
static id<MTLRenderPipelineState> overlay_pipe;
static id<MTLSamplerState> overlay_sampler;

typedef struct { u32 v[32]; } PipeKey;
typedef struct { PipeKey key; u32 obj; int used; } PipeEntry;
typedef struct { u32 v[10]; } DepthKey;
typedef struct { DepthKey key; u32 obj; int used; } DepthEntry;
typedef struct { u32 v[5]; } SamplerKey;
typedef struct { SamplerKey key; u32 obj; int used; } SamplerEntry;
#define PIPE_SIZE 1024
#define DEPTH_SIZE 256
#define SAMPLER_SIZE 128
static PipeEntry pipe_cache[PIPE_SIZE];
static DepthEntry depth_cache[DEPTH_SIZE];
static SamplerEntry sampler_cache[SAMPLER_SIZE];

static u32 hash_words(const u32 *w, u32 n) { u32 h = 2166136261u; for (u32 i = 0; i < n; i++) { h ^= w[i]; h *= 16777619u; } return h; }

static u64 now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }   /* stands still while the Mac sleeps */
static double rss_mb(void) {
  mach_task_basic_info_data_t info; mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &n)) return 0;
  return (double)info.resident_size / 1048576.0;
}
static void begin_picture(void) {
  u32 p = pk_clock_pictures() + 1;
  if (p != target_pic) {
    target_pic = p; int ch = pk_display_sync();
    novsync = vsync_wanted(); pk_window_vsync(!novsync);
    if (dev && ch) target_resize_now(p);
  }
  if (!pool_token) { pool_token = objc_autoreleasePoolPush(); pool_picture = p; }
  else if (pool_picture != p) { objc_autoreleasePoolPop(pool_token); pool_token = objc_autoreleasePoolPush(); pool_picture = p; }
}
static void end_picture(void) { if (pool_token) { objc_autoreleasePoolPop(pool_token); pool_token = 0; } }

static void ensure_stats(u32 p) {
  if (p < stat_cap) return;
  u32 nc = stat_cap ? stat_cap : 1024;
  while (nc <= p) nc *= 2;
  double *a = realloc(cpu_ms, (size_t)nc * sizeof(double));
  all_ms = realloc(all_ms, (size_t)nc * sizeof(double));
  double *b = realloc(gpu_ms, (size_t)nc * sizeof(double));
  if (!a || !b || !all_ms) pk_die("out of memory for statistics");
  cpu_ms = a; gpu_ms = b;
  memset(cpu_ms + stat_cap, 0, (size_t)(nc - stat_cap) * sizeof(double));
  memset(gpu_ms + stat_cap, 0, (size_t)(nc - stat_cap) * sizeof(double));
  stat_cap = nc;
}
static void add_gpu_time(u32 pic, id<MTLCommandBuffer> b) {
  if (pic >= stat_cap) return;
  double t = (b.GPUEndTime - b.GPUStartTime) * 1000.0;
  if (t > 0) gpu_ms[pic] += t;
}
static void wait_one(void) {
  while (inflight.count) {
    GfxFlight *f = inflight[0];
    u64 t = now_ns(); [f.cb waitUntilCompleted]; waited_ms += (double)(now_ns() - t) / 1000000.0;
    add_gpu_time(f.picture, f.cb);
    [inflight removeObjectAtIndex:0];
    return;
  }
}
static void reset_draw_state(void);
static void commit_current(u32 pic) {
  if (!cb) return;
  if (enc) { [enc endEncoding]; enc = nil; have_enc = 0; }
  while (inflight.count >= 3) wait_one();
  GfxFlight *f = [GfxFlight new]; f.cb = cb; f.picture = pic; f.resources = pending_resources; pending_resources = [NSMutableArray new]; [inflight addObject:f];
  [cb commit]; cb = nil;
}

static void reset_draw_state(void) {
  have_enc = 1;
  last_ps = nil; last_zs = nil; last_cull = 0; last_ref = 0xffffffffu;
  last_v0 = nil; last_v1 = nil; last_t0 = nil; last_t1 = nil; last_s0 = nil; last_s1 = nil;
  last_vp[0] = 0; last_vp[1] = 0; last_vp[2] = W; last_vp[3] = H; last_vp[4] = 0; last_vp[5] = 0x3f800000u; last_vp_valid = 1;
}

static void pass(u32 flags, u32 color, float depth, u32 stencil) {
  if (enc) { [enc endEncoding]; enc = nil; }
  if (!cb) cb = [queue commandBuffer];
  MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
  p.colorAttachments[0].texture = rt;
  p.colorAttachments[0].storeAction = MTLStoreActionStore;
  p.colorAttachments[0].loadAction = (flags & 1) ? MTLLoadActionClear : MTLLoadActionLoad;
  float r = (float)((color >> 16) & 255) / 255.0f, g = (float)((color >> 8) & 255) / 255.0f;
  float b = (float)(color & 255) / 255.0f, a = (float)((color >> 24) & 255) / 255.0f;
  p.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, a);
  p.depthAttachment.texture = ds; p.depthAttachment.storeAction = MTLStoreActionStore;
  p.depthAttachment.loadAction = (flags & 2) ? MTLLoadActionClear : MTLLoadActionLoad; p.depthAttachment.clearDepth = depth;
  p.stencilAttachment.texture = ds; p.stencilAttachment.storeAction = MTLStoreActionStore;
  p.stencilAttachment.loadAction = (flags & 4) ? MTLLoadActionClear : MTLLoadActionLoad; p.stencilAttachment.clearStencil = stencil;
  enc = [cb renderCommandEncoderWithDescriptor:p];
  if (!enc) pk_die("cannot make a Metal render encoder");
  [enc setFrontFacingWinding:MTLWindingClockwise];
  reset_draw_state();
}

static id<MTLRenderPipelineState> pipeline_for(const PipeKey *k);
static id<MTLDepthStencilState> depth_for(const DepthKey *k);
static id<MTLSamplerState> sampler_for(const SamplerKey *k);

static void mul(float *o, const float *a, const float *b) {
  float r[16];
  for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
    double s = 0; for (int k = 0; k < 4; k++) s += (double)a[i * 4 + k] * b[k * 4 + j];
    r[i * 4 + j] = (float)s;
  }
  memcpy(o, r, 64);
}

static void set_bool(MTLFunctionConstantValues *cv, NSUInteger idx, bool v) { [cv setConstantValue:&v type:MTLDataTypeBool atIndex:idx]; }
static void set_int(MTLFunctionConstantValues *cv, NSUInteger idx, int v) { [cv setConstantValue:&v type:MTLDataTypeInt atIndex:idx]; }
static MTLBlendFactor blend_of(u32 v) {
  switch (v) {
    case 1: return MTLBlendFactorZero; case 2: return MTLBlendFactorOne;
    case 3: return MTLBlendFactorSourceColor; case 4: return MTLBlendFactorOneMinusSourceColor;
    case 5: return MTLBlendFactorSourceAlpha; case 6: return MTLBlendFactorOneMinusSourceAlpha;
    case 7: return MTLBlendFactorDestinationAlpha; case 8: return MTLBlendFactorOneMinusDestinationAlpha;
    case 9: return MTLBlendFactorDestinationColor; case 10: return MTLBlendFactorOneMinusDestinationColor;
    case 11: return MTLBlendFactorSourceAlphaSaturated;
    default: pk_die("blend factor %u is not written yet", v);
  }
  return MTLBlendFactorZero;
}
static id<MTLRenderPipelineState> make_pipeline(const PipeKey *k) {
  MTLFunctionConstantValues *cv = [[MTLFunctionConstantValues alloc] init];
  set_int(cv, 0, (int)k->v[0]); set_bool(cv, 1, k->v[1] != 0); set_bool(cv, 2, k->v[2] != 0);
  set_int(cv, 3, (int)k->v[6]); set_int(cv, 4, (int)k->v[7]); set_bool(cv, 5, k->v[8] != 0); set_bool(cv, 6, k->v[9] != 0);
  set_bool(cv, 7, k->v[3] != 0); set_bool(cv, 8, k->v[4] != 0); set_int(cv, 9, (int)k->v[5]);
  set_int(cv, 10, (int)k->v[10]); set_int(cv, 11, (int)k->v[11]); set_int(cv, 12, (int)k->v[12]);
  set_int(cv, 13, (int)k->v[13]); set_int(cv, 14, (int)k->v[14]); set_int(cv, 15, (int)k->v[15]); set_bool(cv, 16, k->v[16] != 0);
  set_int(cv, 17, (int)k->v[17]); set_int(cv, 18, (int)k->v[18]); set_int(cv, 19, (int)k->v[19]);
  set_int(cv, 20, (int)k->v[20]); set_int(cv, 21, (int)k->v[21]); set_int(cv, 22, (int)k->v[22]); set_bool(cv, 23, k->v[23] != 0);
  set_bool(cv, 24, k->v[28] != 0);
  set_bool(cv, 25, k->v[30] != 0);
  NSError *err = nil;
  id<MTLFunction> vf = [lib newFunctionWithName:@"vs" constantValues:cv error:&err];
  if (!vf) pk_die("vertex shader failed: %s", err ? err.description.UTF8String : "?");
  err = nil;
  id<MTLFunction> ff = [lib newFunctionWithName:@"fs" constantValues:cv error:&err];
  if (!ff) pk_die("fragment shader failed: %s", err ? err.description.UTF8String : "?");
  MTLRenderPipelineDescriptor *p = [[MTLRenderPipelineDescriptor alloc] init];
  p.vertexFunction = vf; p.fragmentFunction = ff;
  p.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
  MTLColorWriteMask m = 0;
  if (k->v[27] & 1) m |= MTLColorWriteMaskRed;
  if (k->v[27] & 2) m |= MTLColorWriteMaskGreen;
  if (k->v[27] & 4) m |= MTLColorWriteMaskBlue;
  if (k->v[27] & 8) m |= MTLColorWriteMaskAlpha;
  p.colorAttachments[0].writeMask = m;
  if (k->v[24]) {
    p.colorAttachments[0].blendingEnabled = YES;
    MTLBlendFactor s = blend_of(k->v[25]), d = blend_of(k->v[26]);
    if (k->v[29]) {
      static const MTLBlendOperation ops[6] = {MTLBlendOperationAdd, MTLBlendOperationAdd, MTLBlendOperationSubtract, MTLBlendOperationReverseSubtract, MTLBlendOperationMin, MTLBlendOperationMax};
      p.colorAttachments[0].rgbBlendOperation = p.colorAttachments[0].alphaBlendOperation = ops[k->v[29]];
    }
    p.colorAttachments[0].sourceRGBBlendFactor = s; p.colorAttachments[0].destinationRGBBlendFactor = d;
    p.colorAttachments[0].sourceAlphaBlendFactor = s; p.colorAttachments[0].destinationAlphaBlendFactor = d;
  }
  p.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
  p.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
  err = nil;
  id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:p error:&err];
  if (!ps) pk_die("pipeline failed: %s", err ? err.description.UTF8String : "?");
  return ps;
}
static id<MTLRenderPipelineState> pipeline_for(const PipeKey *k) {
  u32 i = hash_words(k->v, 32) & (PIPE_SIZE - 1);
  for (;;) {
    if (!pipe_cache[i].used) {
      if (pipes.count >= PIPE_SIZE - 1) pk_die("more than %d different pipelines", PIPE_SIZE - 1);
      id<MTLRenderPipelineState> ps = make_pipeline(k);
      u32 oi = (u32)pipes.count; [pipes addObject:ps];
      pipe_cache[i].key = *k; pipe_cache[i].obj = oi; pipe_cache[i].used = 1;
      return ps;
    }
    if (!memcmp(&pipe_cache[i].key, k, sizeof *k)) return pipes[pipe_cache[i].obj];
    i = (i + 1) & (PIPE_SIZE - 1);
  }
}
static MTLStencilOperation stencil_op(u32 v) {
  switch (v) {
    case 1: return MTLStencilOperationKeep; case 2: return MTLStencilOperationZero; case 3: return MTLStencilOperationReplace;
    case 4: return MTLStencilOperationIncrementClamp; case 5: return MTLStencilOperationDecrementClamp;
    case 6: return MTLStencilOperationInvert; case 7: return MTLStencilOperationIncrementWrap;
    case 8: return MTLStencilOperationDecrementWrap;
    default: pk_die("stencil operation %u is not written yet", v);
  }
  return MTLStencilOperationKeep;
}
static id<MTLDepthStencilState> make_depth(const DepthKey *k) {
  MTLDepthStencilDescriptor *p = [[MTLDepthStencilDescriptor alloc] init];
  p.depthCompareFunction = (MTLCompareFunction)k->v[0];
  p.depthWriteEnabled = k->v[1] ? YES : NO;
  if (k->v[2]) {
    MTLStencilDescriptor *q = [[MTLStencilDescriptor alloc] init];
    q.stencilCompareFunction = (MTLCompareFunction)k->v[3];
    q.stencilFailureOperation = stencil_op(k->v[4]);
    q.depthFailureOperation = stencil_op(k->v[5]);
    q.depthStencilPassOperation = stencil_op(k->v[6]);
    q.readMask = k->v[7]; q.writeMask = k->v[8];
    p.frontFaceStencil = q; p.backFaceStencil = q;
  }
  id<MTLDepthStencilState> s = [dev newDepthStencilStateWithDescriptor:p];
  if (!s) pk_die("cannot make a Metal depth state");
  return s;
}
static id<MTLDepthStencilState> depth_for(const DepthKey *k) {
  u32 i = hash_words(k->v, 10) & (DEPTH_SIZE - 1);
  for (;;) {
    if (!depth_cache[i].used) {
      if (depths.count >= DEPTH_SIZE - 1) pk_die("more than %d different depth states", DEPTH_SIZE - 1);
      id<MTLDepthStencilState> s = make_depth(k);
      u32 oi = (u32)depths.count; [depths addObject:s];
      depth_cache[i].key = *k; depth_cache[i].obj = oi; depth_cache[i].used = 1;
      return s;
    }
    if (!memcmp(&depth_cache[i].key, k, sizeof *k)) return depths[depth_cache[i].obj];
    i = (i + 1) & (DEPTH_SIZE - 1);
  }
}
static id<MTLSamplerState> make_sampler(const SamplerKey *k) {
  MTLSamplerDescriptor *q = [[MTLSamplerDescriptor alloc] init];
  q.magFilter = k->v[2] == 1 ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
  q.minFilter = k->v[3] == 1 ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
  q.mipFilter = k->v[4] == 0 ? MTLSamplerMipFilterNotMipmapped : k->v[4] == 1 ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear;
  q.sAddressMode = k->v[0] == 3 ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
  q.tAddressMode = k->v[1] == 3 ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
  id<MTLSamplerState> s = [dev newSamplerStateWithDescriptor:q];
  if (!s) pk_die("cannot make a Metal sampler");
  return s;
}
static id<MTLSamplerState> sampler_for(const SamplerKey *k) {
  u32 i = hash_words(k->v, 5) & (SAMPLER_SIZE - 1);
  for (;;) {
    if (!sampler_cache[i].used) {
      id<MTLSamplerState> s = make_sampler(k);
      u32 oi = (u32)samplers.count; [samplers addObject:s];
      sampler_cache[i].key = *k; sampler_cache[i].obj = oi; sampler_cache[i].used = 1;
      return s;
    }
    if (!memcmp(&sampler_cache[i].key, k, sizeof *k)) return samplers[sampler_cache[i].obj];
    i = (i + 1) & (SAMPLER_SIZE - 1);
  }
}

static u32 stage_sampler_key(const Device *d, u32 stage, SamplerKey *k) {
  u32 au = d->texstage[stage][D3DTSS_ADDRESSU], av = d->texstage[stage][D3DTSS_ADDRESSV];
  u32 mag = d->texstage[stage][D3DTSS_MAGFILTER], min = d->texstage[stage][D3DTSS_MINFILTER], mip = d->texstage[stage][D3DTSS_MIPFILTER];
  if (!au) au = 1; if (!av) av = 1; if (!mag) mag = 2; if (!min) min = 2;
  if (au != 1 && au != 3) pk_die("D3DTSS_ADDRESSU value %u is not written yet", au);
  if (av != 1 && av != 3) pk_die("D3DTSS_ADDRESSV value %u is not written yet", av);
  if (mag < 1 || mag > 2) pk_die("D3DTSS_MAGFILTER value %u is not written yet", mag);
  if (min < 1 || min > 2) pk_die("D3DTSS_MINFILTER value %u is not written yet", min);
  if (mip > 2) pk_die("D3DTSS_MIPFILTER value %u is not written yet", mip);
  k->v[0] = au; k->v[1] = av; k->v[2] = mag; k->v[3] = min; k->v[4] = mip; return 0;
}

static void upload_texture_levels(Texture *t, id<MTLTexture> m, u32 mask) {
  for (u32 i = 0; i < t->levels && i < 16; i++) {
    if (!(mask & (1u << i))) continue;
    Surface *s = get_surface(t->surfaces[i]);
    [m replaceRegion:MTLRegionMake2D(0, 0, s->width, s->height) mipmapLevel:i withBytes:(const void *)(M + s->data) bytesPerRow:s->pitch];
  }
}
static id<MTLTexture> new_texture(Texture *t) {
  if (t->format != 21) pk_die("texture format %u is not written yet", t->format);
  MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:t->width height:t->height mipmapped:NO];
  d.mipmapLevelCount = t->levels;
  id<MTLTexture> m = [dev newTextureWithDescriptor:d];
  if (!m) pk_die("cannot make a Metal texture");
  return m;
}
static GfxTexture *gfx_texture(u32 obj) {
  NSNumber *key = [NSNumber numberWithUnsignedInt:obj];
  GfxTexture *g = textures[key];
  if (!g) { g = [GfxTexture new]; textures[key] = g; }
  return g;
}
/* A texture with a palette becomes one picture per palette: the ripples draw the same texture twice with two palettes.
   Every change makes a new picture, so nothing that the graphics chip may still read is overwritten. */
static id<MTLTexture> palette_texture_for(const Device *d, Texture *t, GfxTexture *g) {
  u32 n = d->palette_now;
  if (!d->palette_version[n]) pk_die("a texture uses palette %u, which has no colours", n);
  if (g.dirty || !g.palettes) { g.palettes = [NSMutableDictionary new]; g.dirty = 0; }
  NSNumber *key = [NSNumber numberWithUnsignedLongLong:(u64)d->palette_version[n] << 8 | n];
  id<MTLTexture> m = g.palettes[key];
  if (m) return m;
  if (t->levels != 1) pk_die("a palette texture with %u levels is not written yet", t->levels);
  Surface *s = get_surface(t->surfaces[0]);
  u32 colour[256];                           /* red, green, blue, flags (alpha) -> blue, green, red, alpha */
  for (int i = 0; i < 256; i++) { u32 e = d->palette[n][i]; colour[i] = (e & 0xff00ff00u) | (e & 255) << 16 | (e >> 16 & 255); }
  u32 *px = malloc((size_t)s->width * s->height * 4); if (!px) pk_die("out of memory");
  for (u32 i = 0; i < s->width * s->height; i++) px[i] = colour[M[s->data + i]];
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:t->width height:t->height mipmapped:NO];
  m = [dev newTextureWithDescriptor:td];
  if (!m) pk_die("cannot make a Metal texture");
  [m replaceRegion:MTLRegionMake2D(0, 0, t->width, t->height) mipmapLevel:0 withBytes:px bytesPerRow:(NSUInteger)t->width * 4];
  free(px);
  g.palettes[key] = m;
  return m;
}
static id<MTLTexture> texture_for(const Device *dv, u32 obj, u32 pic) {
  Texture *t = get_texture(obj); GfxTexture *g = gfx_texture(obj);
  if (t->format == 41) return palette_texture_for(dv, t, g);
  if (!g.tex) {
    g.tex = new_texture(t); upload_texture_levels(t, g.tex, (t->levels >= 32) ? 0xffffffffu : ((1u << t->levels) - 1));
    g.dirty = 0;
  } else if (g.dirty) {
    if (g.used_picture + 3 >= pic) {         /* up to three pictures may still be on their way */
      g.tex = new_texture(t);
      upload_texture_levels(t, g.tex, (t->levels >= 32) ? 0xffffffffu : ((1u << t->levels) - 1));
    } else upload_texture_levels(t, g.tex, g.dirty);
    g.dirty = 0;
  }
  g.used_picture = pic;
  return g.tex;
}
static GfxBuffer *gfx_buffer(u32 obj) {
  NSNumber *key = [NSNumber numberWithUnsignedInt:obj];
  GfxBuffer *g = buffers[key];
  if (!g) { g = [GfxBuffer new]; buffers[key] = g; }
  return g;
}
static id<MTLBuffer> take_retired(GfxBuffer *g, u32 size, u32 pic) {
  for (NSUInteger i = 0; i < g.retired.count; i++) {
    GfxRetired *r = g.retired[i];
    if (r.buffer.length == size && pic >= r.picture + 4) {
      id<MTLBuffer> b = r.buffer;
      [g.retired removeObjectAtIndex:i];
      return b;
    }
  }
  return nil;
}
static void retire_buffer(GfxBuffer *g, id<MTLBuffer> b, u32 pic) {
  if (!b) return;
  GfxRetired *r = [GfxRetired new]; r.buffer = b; r.picture = pic; [g.retired addObject:r];
  while (g.retired.count > 8) [g.retired removeObjectAtIndex:0];
}
static id<MTLBuffer> new_shared_buffer(u32 size) {
  id<MTLBuffer> b = [dev newBufferWithLength:size options:MTLResourceStorageModeShared];
  if (!b) pk_die("cannot make a Metal buffer of %u bytes", size);
  return b;
}
static id<MTLBuffer> buffer_metal(u32 obj) {
  Buffer *b = get_buffer(obj); GfxBuffer *g = gfx_buffer(obj);
  if (!g.current) {
    g.current = [dev newBufferWithBytes:(const void *)(M + b->data) length:b->size options:MTLResourceStorageModeShared];
    if (!g.current) pk_die("cannot make a Metal buffer of %u bytes", b->size);
  }
  return g.current;
}

static void clear_target_black(void) {
  id<MTLCommandBuffer> b = [queue commandBuffer];
  MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
  p.colorAttachments[0].texture = rt; p.colorAttachments[0].loadAction = MTLLoadActionClear; p.colorAttachments[0].storeAction = MTLStoreActionStore;
  p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
  p.depthAttachment.texture = ds; p.depthAttachment.loadAction = MTLLoadActionClear; p.depthAttachment.storeAction = MTLStoreActionStore; p.depthAttachment.clearDepth = 1.0;
  p.stencilAttachment.texture = ds; p.stencilAttachment.loadAction = MTLLoadActionClear; p.stencilAttachment.storeAction = MTLStoreActionStore; p.stencilAttachment.clearStencil = 0;
  id<MTLRenderCommandEncoder> e = [b renderCommandEncoderWithDescriptor:p];
  if (!e) pk_die("cannot clear the new picture");
  [e endEncoding]; [b commit]; [b waitUntilCompleted];
}
static void make_target(void) {
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; td.storageMode = MTLStorageModePrivate;
  rt = [dev newTextureWithDescriptor:td];
  MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8 width:W height:H mipmapped:NO];
  dd.usage = MTLTextureUsageRenderTarget; dd.storageMode = MTLStorageModePrivate;  /* Intel chips refuse any other for depth */
  ds = [dev newTextureWithDescriptor:dd];
  if (!rt || !ds) pk_die("cannot make the Metal render target");
  clear_target_black();
  last_vp_valid = 0;
}
static void target_resize_now(u32 pic) {
  if (enc) { [enc endEncoding]; enc = nil; have_enc = 0; }
  if (cb) commit_current(pic);
  while (inflight.count) wait_one();
  W = pk_display_target_w(); H = pk_display_target_h();
  if (!W || !H) pk_die("the display has no picture size");
  make_target();
  last_vp_valid = 0;
}
static void gfx_atexit(void);
void gfx_init(u32 width, u32 height) {
  @autoreleasepool {
    if (!width || !height) pk_die("Direct3D asked for a %u x %u picture", width, height);
    { const char *w = getenv("PK_WINDOW"); unsigned ww = 0, wh = 0; if (w && sscanf(w, "%ux%u", &ww, &wh) == 2 && ww && wh) pk_display_set_window(ww, wh); }
    if (dev) {                               /* the game makes a new device when its window becomes active again */
      if (width != GW || height != GH) { GW = width; GH = height; pk_display_set_game(width, height); }
      pk_display_sync();
      int target_changed = W != pk_display_target_w() || H != pk_display_target_h();
      if (enc) { [enc endEncoding]; enc = nil; have_enc = 0; }
      if (cb) commit_current(pk_clock_pictures() + 1);
      while (inflight.count) wait_one();
      [textures removeAllObjects]; [buffers removeAllObjects]; reset_draw_state(); have_enc = 0;
      if (target_changed) { W = pk_display_target_w(); H = pk_display_target_h(); make_target(); }
      return;
    }
    GW = width; GH = height; pk_display_set_game(width, height); pk_display_sync();
    W = pk_display_target_w(); H = pk_display_target_h();
    if (!W || !H) { W = width; H = height; }
    dev = MTLCreateSystemDefaultDevice();
    if (!dev) pk_die("there is no Metal device");
    queue = [dev newCommandQueue];
    NSError *err = nil;
    NSString *src = [NSString stringWithUTF8String:shader_src];
    MTLCompileOptions *co = [MTLCompileOptions new];
    co.preserveInvariance = YES;             /* without it, [[invariant]] (decision 22) is ignored */
    lib = [dev newLibraryWithSource:src options:co error:&err];
    if (!lib) pk_die("the Metal shader does not compile: %s", err ? err.description.UTF8String : "?");
    id<MTLFunction> pv = [lib newFunctionWithName:@"pvs"];
    id<MTLFunction> pf = [lib newFunctionWithName:@"pfs"];
    if (!pv || !pf) pk_die("the picture shader is missing");
    MTLRenderPipelineDescriptor *dp = [[MTLRenderPipelineDescriptor alloc] init];
    dp.vertexFunction = pv; dp.fragmentFunction = pf;
    dp.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    err = nil;
    display_pipe = [dev newRenderPipelineStateWithDescriptor:dp error:&err];
    if (!display_pipe) pk_die("the picture pipeline failed: %s", err ? err.description.UTF8String : "?");
    MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
    sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
    display_sampler = [dev newSamplerStateWithDescriptor:sd];
    if (!display_sampler) pk_die("cannot make the picture sampler");
    {
      NSError *terr = nil;
      MTLRenderPipelineDescriptor *tp = [[MTLRenderPipelineDescriptor alloc] init];
      tp.vertexFunction = [lib newFunctionWithName:@"tvs"];
      tp.fragmentFunction = [lib newFunctionWithName:@"tfs"];
      tp.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
      tp.colorAttachments[0].blendingEnabled = YES;
      tp.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
      tp.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      tp.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
      tp.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      if (tp.vertexFunction && tp.fragmentFunction) overlay_pipe = [dev newRenderPipelineStateWithDescriptor:tp error:&terr];
      MTLSamplerDescriptor *tsd = [[MTLSamplerDescriptor alloc] init];
      tsd.minFilter = tsd.magFilter = MTLSamplerMinMagFilterLinear;
      tsd.sAddressMode = tsd.tAddressMode = MTLSamplerAddressModeClampToEdge;
      overlay_sampler = [dev newSamplerStateWithDescriptor:tsd];
    }
    make_target();
    MTLTextureDescriptor *wd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1 height:1 mipmapped:NO];
    white = [dev newTextureWithDescriptor:wd];
    unsigned char wb[4] = {255, 255, 255, 255};
    [white replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:wb bytesPerRow:4];
    textures = [NSMutableDictionary new]; buffers = [NSMutableDictionary new];
    pipes = [NSMutableArray new]; depths = [NSMutableArray new]; samplers = [NSMutableArray new];
    inflight = [NSMutableArray new]; pending_resources = [NSMutableArray new];
    shot_dir = getenv("PK_SHOTS"); shot_at = getenv("PK_SHOT_AT");
    const char *st = getenv("PK_STEPS");
    if (st) sscanf(st, "%u/%u", &step_pic, &step_n);
    hidden = getenv("PK_HIDDEN") != 0 && strcmp(getenv("PK_HIDDEN"), "0") != 0;
    stats_on = getenv("PK_STATS") != 0;
    { const char *d = getenv("PK_DRAWLOG"); if (d) { drawlog_on = 1; if (sscanf(d, "%u,%u", &drawlog_first, &drawlog_last) != 2) { drawlog_first = 0; drawlog_last = ~0u; } } }
    start_ns = pk_start_ns();
  }
  begin_picture();
  if (stats_on) atexit(gfx_atexit);
  if (!hidden) dispatch_async(dispatch_get_main_queue(), ^{ pk_window_create((__bridge void *)dev); });
}

static int has_depth;                           /* this picture shows a scene or a film, not only flat things such as a menu */
/* Metal clears only whole pictures. A part is drawn as a rectangle that writes just what must be cleared. */
static void clear_part(const u32 *vp, u32 flags, u32 color, float depth, u32 stencil) {
  static id<MTLRenderPipelineState> ps[2];
  if ((u64)vp[0] + vp[2] > W || (u64)vp[1] + vp[3] > H) pk_die("a viewport outside the picture: %u %u %u %u", vp[0], vp[1], vp[2], vp[3]);
  int col = (flags & 1) != 0;
  if (!ps[col]) {
    MTLRenderPipelineDescriptor *p = [[MTLRenderPipelineDescriptor alloc] init]; NSError *err = nil;
    p.vertexFunction = [lib newFunctionWithName:@"cvs"]; p.fragmentFunction = [lib newFunctionWithName:@"cfs"];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    p.colorAttachments[0].writeMask = col ? MTLColorWriteMaskAll : MTLColorWriteMaskNone;
    p.depthAttachmentPixelFormat = p.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
    ps[col] = [dev newRenderPipelineStateWithDescriptor:p error:&err];
    if (!ps[col]) pk_die("the clearing pipeline failed: %s", err ? err.description.UTF8String : "?");
  }
  if (!enc) pass(0, 0, 0, 0);
  DepthKey dk; memset(&dk, 0, sizeof dk);
  dk.v[0] = (u32)MTLCompareFunctionAlways; dk.v[1] = (flags & 2) != 0; dk.v[2] = (flags & 4) != 0;
  if (dk.v[2]) { dk.v[3] = (u32)MTLCompareFunctionAlways; dk.v[4] = dk.v[5] = dk.v[6] = 3; dk.v[7] = dk.v[8] = 0xffffffffu; }
  float c[8] = {(float)((color >> 16) & 255) / 255.0f, (float)((color >> 8) & 255) / 255.0f, (float)(color & 255) / 255.0f, (float)(color >> 24) / 255.0f, depth, 0, 0, 0};
  MTLViewport mv = {vp[0], vp[1], vp[2], vp[3], 0.0, 1.0};
  [enc setViewport:mv]; [enc setRenderPipelineState:ps[col]]; [enc setDepthStencilState:depth_for(&dk)]; [enc setCullMode:MTLCullModeNone];
  if (dk.v[2]) [enc setStencilReferenceValue:stencil & 255];
  [enc setVertexBytes:c length:sizeof c atIndex:0]; [enc setFragmentBytes:c length:sizeof c atIndex:0];
  [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  reset_draw_state(); last_vp_valid = 0; last_cull = 0xffffffffu;     /* the next draw sets everything again */
}
void gfx_clear(const u32 *vp, u32 flags, u32 color, float depth, u32 stencil) {
  begin_picture();
  if (drawlog_on) { u32 pic = pk_clock_pictures() + 1; if (pic >= drawlog_first && pic <= drawlog_last) fprintf(stderr, "CLEAR pic=%u flags=%x color=%08x vp=%u,%u,%u,%u\n", pic, flags, color, vp[0], vp[1], vp[2], vp[3]); }
  if (flags & ~7u) pk_die("clear flags %x are not written yet", flags);
  if (pk_display_wide()) { pass(flags, color, depth, stencil); return; }
  u32 vx = vp[0], vy = vp[1], vw = vp[2], vh = vp[3];
  if (!vw || !vh) { vx = 0; vy = 0; vw = GW; vh = GH; }
  if ((u64)vx + vw > GW || (u64)vy + vh > GH) pk_die("a clear viewport outside the game's picture: %u %u %u %u", vp[0], vp[1], vp[2], vp[3]);
  u32 AX, AY, AW, AH; pk_display_area(&AX, &AY, &AW, &AH);
  u32 mx = AX + (u32)((u64)vx * AW / GW), my = AY + (u32)((u64)vy * AH / GH);
  u32 mx1 = AX + (u32)((u64)(vx + vw) * AW / GW), my1 = AY + (u32)((u64)(vy + vh) * AH / GH);
  u32 mw = mx1 - mx, mh = my1 - my;
  if (mx == 0 && my == 0 && mw == W && mh == H) { pass(flags, color, depth, stencil); return; }
  u32 mv[6] = {mx, my, mw, mh, 0, 0x3f800000u};
  clear_part(mv, flags, color, depth, stencil);
}
void gfx_clear_rect(u32 x0, u32 y0, u32 x1, u32 y1, u32 flags, u32 color, float depth, u32 stencil) {
  begin_picture();
  if (flags & ~7u) pk_die("clear flags %x are not written yet", flags);
  if (x1 > GW) x1 = GW; if (y1 > GH) y1 = GH;
  if (x1 <= x0 || y1 <= y0) return;
  u32 mx, my, mx1, my1;
  if (pk_display_wide()) {
    mx = (u32)((u64)x0 * W / GW); my = (u32)((u64)y0 * H / GH);
    mx1 = (u32)((u64)x1 * W / GW); my1 = (u32)((u64)y1 * H / GH);
  } else {
    u32 AX, AY, AW, AH; pk_display_area(&AX, &AY, &AW, &AH);
    mx = AX + (u32)((u64)x0 * AW / GW); my = AY + (u32)((u64)y0 * AH / GH);
    mx1 = AX + (u32)((u64)x1 * AW / GW); my1 = AY + (u32)((u64)y1 * AH / GH);
  }
  u32 mw = mx1 - mx, mh = my1 - my;
  if (!mw || !mh) return;
  u32 mv[6] = {mx, my, mw, mh, 0, 0x3f800000u};
  clear_part(mv, flags, color, depth, stencil);
}

void gfx_texture_changed(u32 obj, u32 level) {
  begin_picture();
  GfxTexture *g = textures[[NSNumber numberWithUnsignedInt:obj]];
  if (g) { g.dirty |= 1u << level; if (!level) g.same = 0; }
}
void gfx_buffer_changed(u32 obj) {
  begin_picture();
  Buffer *b = get_buffer(obj); GfxBuffer *g = gfx_buffer(obj);
  if (!b->locked || !b->lock_size) return;
  u32 pic = pk_clock_pictures() + 1;
  u32 off = b->lock_offset, size = b->lock_size;
  if (off > b->size || size > b->size - off) pk_die("buffer lock is outside the buffer");
  const u8 *data = M + b->data;
  if (!g.current) {
    g.current = [dev newBufferWithBytes:data length:b->size options:MTLResourceStorageModeShared];
    if (!g.current) pk_die("cannot make a Metal buffer of %u bytes", b->size);
    return;
  }
  /* The game locks whole buffers and promises to overwrite nothing that is in use (0x1000), but it does not keep that promise.
     So find out what it really changed. If a picture that may not be drawn yet has data there, go on with a copy. */
  const u8 *old = g.current.contents; u32 lo = off, hi = off + size;
  if (b->lock_flags != 0x2000) {
    while (lo + 256 <= hi && !memcmp(data + lo, old + lo, 256)) lo += 256;
    while (hi >= lo + 256 && !memcmp(data + hi - 256, old + hi - 256, 256)) hi -= 256;
    while (lo < hi && data[lo] == old[lo]) lo++;
    while (hi > lo && data[hi - 1] == old[hi - 1]) hi--;
    if (lo == hi) return;
  }
  Span *sp = g.spans; int busy = b->lock_flags == 0x2000, slot = -1;
  for (int i = 0; i < SPANS; i++) {
    if (!sp[i].hi || sp[i].pic + 4 <= pic) { sp[i].hi = 0; slot = i; continue; }
    if (sp[i].lo < hi && lo < sp[i].hi) busy = 1;
  }
  if (busy) {
    retire_buffer(g, g.current, pic);
    id<MTLBuffer> nb = take_retired(g, b->size, pic); if (!nb) nb = new_shared_buffer(b->size);
    memcpy(nb.contents, data, b->size); g.current = nb;
    memset(sp, 0, SPANS * sizeof *sp); slot = 0;
  } else memcpy((u8 *)g.current.contents + lo, data + lo, hi - lo);
  for (int i = 0; i < SPANS; i++) if (sp[i].hi && sp[i].pic == pic && (sp[i].hi == lo || slot < 0)) {   /* it usually grows at the end */
    if (lo < sp[i].lo) sp[i].lo = lo; if (hi > sp[i].hi) sp[i].hi = hi; return;
  }
  if (slot < 0) { slot = 0; lo = sp[0].lo < lo ? sp[0].lo : lo; hi = sp[0].hi > hi ? sp[0].hi : hi; }
  sp[slot].lo = lo; sp[slot].hi = hi; sp[slot].pic = pic;
}
void gfx_release(u32 obj, int kind) {
  begin_picture();
  if (kind == GFX_TEXTURE) [textures removeObjectForKey:[NSNumber numberWithUnsignedInt:obj]];
  else if (kind == GFX_BUFFER) [buffers removeObjectForKey:[NSNumber numberWithUnsignedInt:obj]];
  else if (kind == GFX_DEVICE) { [textures removeAllObjects]; [buffers removeAllObjects]; }
}

static void write_shot(u32 pic, u32 step, id<MTLBuffer> staging) {
  if (!shot_dir) return;
  char name[1200]; snprintf(name, sizeof name, "%s/shot%04u-%04u.raw", shot_dir, pic, step);
  FILE *f = fopen(name, "wb"); if (!f) pk_die("cannot write %s", name);
  u32 dims[2] = {W, H}; fwrite(dims, 4, 2, f); fwrite(staging.contents, 4, (size_t)W * H, f); fclose(f);
}
static void snapshot(u32 pic, u32 step) {
  if (!shot_dir) return;
  if (enc) { [enc endEncoding]; enc = nil; }
  if (!cb) cb = [queue commandBuffer];
  id<MTLBuffer> staging = [dev newBufferWithLength:(NSUInteger)W * H * 4 options:MTLResourceStorageModeShared];
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromTexture:rt sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                 toBuffer:staging destinationOffset:0 destinationBytesPerRow:(NSUInteger)W * 4 destinationBytesPerImage:(NSUInteger)W * H * 4];
  [blit endEncoding];
  while (inflight.count >= 3) wait_one();
  id<MTLCommandBuffer> b = cb; cb = nil;
  [b commit]; [b waitUntilCompleted]; add_gpu_time(pic, b);
  write_shot(pic, step, staging);
  [pending_resources removeAllObjects];
}
static int wanted_shot(u32 pic) {
  if (!shot_at) return 0;
  const char *s = shot_at;
  while (*s) {
    char *e; long v = strtol(s, &e, 10);
    if (v == (long)pic) return 1;
    if (*e != ',') break;
    s = e + 1;
  }
  return 0;
}
static u32 sample_bgra(const u8 *p, u32 pitch, u32 w, u32 h, float fx, float fy) {
  if (!w || !h) return 0;
  if (fx < 0) fx = 0; if (fy < 0) fy = 0; if (fx > (float)(w - 1)) fx = (float)(w - 1); if (fy > (float)(h - 1)) fy = (float)(h - 1);
  u32 x0 = (u32)fx, y0 = (u32)fy; if (x0 >= w) x0 = w - 1; if (y0 >= h) y0 = h - 1;
  u32 x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0; float ax = fx - (float)x0, ay = fy - (float)y0;
  const u8 *a = p + (size_t)y0 * pitch + (size_t)x0 * 4, *b = p + (size_t)y0 * pitch + (size_t)x1 * 4;
  const u8 *c = p + (size_t)y1 * pitch + (size_t)x0 * 4, *d = p + (size_t)y1 * pitch + (size_t)x1 * 4;
  float w00 = (1 - ax) * (1 - ay), w10 = ax * (1 - ay), w01 = (1 - ax) * ay, w11 = ax * ay;
  u32 o = 0;
  for (int k = 0; k < 4; k++) { float v = a[k] * w00 + b[k] * w10 + c[k] * w01 + d[k] * w11; u32 q = (u32)(v + 0.5f); if (q > 255) q = 255; o |= q << (8 * k); }
  return o;
}
static void read_backbuffer(u8 *out, u32 pitch, u32 ow, u32 oh) {
  begin_picture();
  if (!ow || !oh) return;
  u32 pic = pk_clock_pictures() + 1;
  if (enc) { [enc endEncoding]; enc = nil; }
  if (!cb) cb = [queue commandBuffer];
  id<MTLBuffer> staging = [dev newBufferWithLength:(NSUInteger)W * H * 4 options:MTLResourceStorageModeShared];
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromTexture:rt sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                 toBuffer:staging destinationOffset:0 destinationBytesPerRow:(NSUInteger)W * 4 destinationBytesPerImage:(NSUInteger)W * H * 4];
  [blit endEncoding];
  while (inflight.count >= 3) wait_one();
  id<MTLCommandBuffer> b = cb; cb = nil;
  [b commit]; [b waitUntilCompleted]; add_gpu_time(pic, b);
  u32 AX, AY, AW, AH; pk_display_area(&AX, &AY, &AW, &AH);
  const u8 *src = (const u8 *)staging.contents;
  if (ow == AW && oh == AH) {
    for (u32 y = 0; y < oh; y++) memcpy(out + (size_t)y * pitch, src + ((size_t)(AY + y) * W + AX) * 4, (size_t)ow * 4);
  } else {
    for (u32 y = 0; y < oh; y++) for (u32 x = 0; x < ow; x++) {
      float fx = (float)AX + ((float)x + 0.5f) * (float)AW / (float)ow, fy = (float)AY + ((float)y + 0.5f) * (float)AH / (float)oh;
      u32 v = sample_bgra(src, W * 4, W, H, fx, fy); memcpy(out + (size_t)y * pitch + (size_t)x * 4, &v, 4);
    }
  }
  [pending_resources removeAllObjects];
}
void gfx_read_backbuffer(u8 *out, u32 pitch, u32 w, u32 h) { read_backbuffer(out, pitch, w, h); }
void gfx_write_backbuffer(const u8 *in, u32 pitch, u32 x, u32 y, u32 w, u32 h, u32 full_w, u32 full_h) {
  if (!w || !h || !full_w || !full_h) return;
  begin_picture();
  if (enc) { [enc endEncoding]; enc = nil; }
  if (!cb) cb = [queue commandBuffer];
  u32 AX, AY, AW, AH; pk_display_area(&AX, &AY, &AW, &AH);
  if (w > full_w - x) w = full_w - x; if (h > full_h - y) h = full_h - y;
  if (!w || !h) return;
  if (AW == full_w && AH == full_h) {       /* same size: copy the rectangle, at the content area's offset */
    id<MTLBuffer> staging = [dev newBufferWithBytes:in + (size_t)y * pitch length:(NSUInteger)pitch * h options:MTLResourceStorageModeShared];
    if (!staging) pk_die("cannot make a Metal staging buffer");
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromBuffer:staging sourceOffset:(NSUInteger)x * 4 sourceBytesPerRow:pitch sourceBytesPerImage:(NSUInteger)pitch * h
                   sourceSize:MTLSizeMake(w, h, 1) toTexture:rt destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(AX + x, AY + y, 0)];
    [blit endEncoding]; [pending_resources addObject:staging]; return;
  }
  u32 tx0 = AX + (u32)((u64)x * AW / full_w), tx1 = AX + (u32)((u64)(x + w) * AW / full_w);
  u32 ty0 = AY + (u32)((u64)y * AH / full_h), ty1 = AY + (u32)((u64)(y + h) * AH / full_h);
  u32 tw = tx1 - tx0, th = ty1 - ty0;
  if (!tw || !th) return;
  u32 *px = malloc((size_t)tw * th * 4); if (!px) pk_die("out of memory for a scaled back buffer");
  for (u32 yy = 0; yy < th; yy++) for (u32 xx = 0; xx < tw; xx++) {
    float gx = ((float)(tx0 + xx - AX) + 0.5f) * (float)full_w / (float)AW;
    float gy = ((float)(ty0 + yy - AY) + 0.5f) * (float)full_h / (float)AH;
    if (gx < (float)x) gx = (float)x; if (gx > (float)(x + w - 1)) gx = (float)(x + w - 1);
    if (gy < (float)y) gy = (float)y; if (gy > (float)(y + h - 1)) gy = (float)(y + h - 1);
    px[(size_t)yy * tw + xx] = sample_bgra(in, pitch, full_w, full_h, gx, gy);
  }
  id<MTLBuffer> staging = [dev newBufferWithBytes:px length:(NSUInteger)tw * th * 4 options:MTLResourceStorageModeShared];
  free(px);
  if (!staging) pk_die("cannot make a Metal staging buffer");
  id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
  [blit copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:(NSUInteger)tw * 4 sourceBytesPerImage:(NSUInteger)tw * th * 4
                 sourceSize:MTLSizeMake(tw, th, 1) toTexture:rt destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(tx0, ty0, 0)];
  [blit endEncoding]; [pending_resources addObject:staging];
}

static void set_lights(Device *d, int has_colour) {
  Lights li; memset(&li, 0, sizeof li);
  memcpy(li.diffuse, &d->material[0], 16); memcpy(li.ambient, &d->material[4], 16); memcpy(li.emissive, &d->material[12], 16);
  for (int i = 0; i < 3; i++) li.scene[i] = (float)((d->render[D3DRS_AMBIENT] >> (16 - 8 * i)) & 255) / 255.0f;
  li.vertex_colour = has_colour && d->render[D3DRS_COLORVERTEX] && d->render[D3DRS_DIFFUSEMATERIALSOURCE] == 1;
  /* Without a colour in the vertices, or with COLORVERTEX off, all come from the material. */
  int from_vertex = has_colour && d->render[D3DRS_COLORVERTEX];
  li.ambient_source = from_vertex && d->render[D3DRS_AMBIENTMATERIALSOURCE] == 1; li.emissive_source = from_vertex && d->render[D3DRS_EMISSIVEMATERIALSOURCE] == 1;
  for (int i = 0; i < 8; i++) if (d->light_on[i]) {
    const u32 *s = d->light[i]; const float *f = (const float *)s; int k = li.n++;
    memcpy(li.l[k].diffuse, f + 1, 16); memcpy(li.l[k].ambient, f + 9, 16); memcpy(li.l[k].pos, f + 13, 12); li.l[k].pos[3] = f[19];
    float len = sqrtf(f[16] * f[16] + f[17] * f[17] + f[18] * f[18]); if (len == 0) len = 1;
    for (int j = 0; j < 3; j++) { li.l[k].dir[j] = f[16 + j] / len; li.l[k].att[j] = f[21 + j]; }
    li.l[k].dir[3] = s[0] == 1;
  }
  [enc setVertexBytes:&li length:sizeof li atIndex:3];
}
static void fvf_vdecl(u32 fmt, VDecl *v) {
  memset(v, 0, sizeof *v);
  int rhw = (fmt & 0xe) == 4;
  u32 off = rhw ? 16 : 12;
  v->fmt = fmt; v->pos_stream = 0; v->pos_off = 0;
  if (fmt & 0x10) { v->nrm_stream = 0; v->nrm_off = (u8)off; off += 12; }
  if (fmt & 0x40) { v->col_stream = 0; v->col_off = (u8)off; off += 4; }
  if (fmt & 0x80) off += 4;
  int ntex = (int)((fmt >> 8) & 15);
  for (int i = 0; i < ntex; i++) { if (i > 2) { off += 8; continue; } v->tex_stream[i] = 0; v->tex_off[i] = (u8)off; off += 8; }
  if (off > 255) pk_die("vertex format %x is too large", fmt);
  v->max0 = (u8)off; v->max1 = 0; v->uses1 = 0;
}
static int vsync_wanted(void) {
  const char *nv = getenv("PK_NOVSYNC");
  return nv ? strcmp(nv, "0") != 0 : !pk_display_vsync();
}
static int projection_is_3d(const Device *d) {
  float a = 0, b = 1; memcpy(&a, &d->transforms[3][11], 4); memcpy(&b, &d->transforms[3][15], 4);
  return a == 1.0f && b == 0.0f;
}
/* The box around an RHW draw's vertices, in the game's pixels; 0 when it cannot be read. */
static int rhw_bounds(Device *d, u32 start, u32 n, int indexed, const VDecl *vd, float b[4]) {
  int stream = vd->pos_stream ? 1 : 0;
  Buffer *vb = d->streams[stream][0] ? get_buffer(d->streams[stream][0]) : 0;
  if (!vb || !n) return 0;
  u32 stride = d->streams[stream][1]; Buffer *ib = indexed ? get_buffer(d->indices) : 0;
  if (indexed && !ib) return 0;
  b[0] = b[1] = 1e30f; b[2] = b[3] = -1e30f;
  for (u32 k = 0; k < n; k++) {
    u32 vi = indexed ? L16(ib->data + (start + k) * 2) + d->base_vertex : start + k;
    if ((u64)vi * stride + vd->pos_off + 16 > vb->size) return 0;
    const u8 *q = M + vb->data + (u64)vi * stride + vd->pos_off; float x, y; memcpy(&x, q, 4); memcpy(&y, q + 4, 4);
    if (x < b[0]) b[0] = x; if (x > b[2]) b[2] = x; if (y < b[1]) b[1] = y; if (y > b[3]) b[3] = y;
  }
  return b[2] > b[0] && b[3] > b[1];
}
/* Fades, shadows and the black bars of cinematic shots: as wide as the game's picture, whatever their height. */
static int rhw_covers_width(Device *d, u32 start, u32 n, int indexed, const VDecl *vd) {
  float b[4]; if (!rhw_bounds(d, start, n, indexed, vd, b)) return 0;
  return b[0] <= 0.5f && b[2] >= (float)GW - 0.5f;
}
/* What a picture has in common everywhere: 3 = colour and opacity, 2 = only the opacity, 1 = nothing. */
static int same_everywhere(u32 obj) {
  Texture *t = get_texture(obj); GfxTexture *g = gfx_texture(obj); if (!t->levels) return 1;
  if (!g.same) {
    Surface *s = get_surface(t->surfaces[0]); u32 n = format_bytes(s->format); int same = s->width * n <= s->pitch ? 3 : 1; const u8 *first = M + s->data;
    for (u32 y = 0; same > 1 && y < s->height; y++) for (u32 x = 0; same > 1 && x < s->width; x++) {
      const u8 *q = first + (size_t)y * s->pitch + x * n; if (!memcmp(q, first, n)) continue;
      same = s->format == 21 && q[3] == first[3] ? 2 : 1;
    }
    g.same = same;
  }
  return g.same;
}
/* Does a texture stage's sum use the picture (2)? D3DTOP: 1 = off, 2 = only the first argument, 3 = only the second. */
static int uses_picture(u32 op, u32 a1, u32 a2) { return op == 1 ? 0 : op == 2 ? a1 == 2 : op == 3 ? a2 == 2 : a1 == 2 || a2 == 2; }
/* Is what one sees of this shape one colour, or a blend of its corners' colours? Without a picture it is a plain shape. Some fades (a game over)
   carry a picture that nobody sees: the stage does not use it, or it is the same everywhere, or black corners cover it. */
static int looks_plain(Device *d, u32 start, u32 n, int indexed, const VDecl *vd, u32 fmt, u32 op0, u32 op1) {
  u32 obj = d->textures[0]; if (!obj) return 1;
  const u32 *t = d->texstage[0]; u32 a1 = t[D3DTSS_COLORARG1], a2 = t[D3DTSS_COLORARG2];
  if (op1 != 1) return 0;
  int colour = uses_picture(op0, a1, a2), opacity = op0 != 1 && uses_picture(t[D3DTSS_ALPHAOP], t[D3DTSS_ALPHAARG1], t[D3DTSS_ALPHAARG2]);
  if (!colour && !opacity) return 1;
  int same = same_everywhere(obj);
  if (opacity && same < 2) return 0;
  if (!colour || same == 3) return 1;
  if (!(fmt & 0x40) || (op0 != 4 && op0 != 5) || a1 + a2 > 3 || a1 == a2) return 0;       /* picture (2) x corner colour (0 or 1) */
  Buffer *vb = get_buffer(d->streams[0][0]), *ib = indexed ? get_buffer(d->indices) : 0; u32 stride = d->streams[0][1];
  for (u32 k = 0; k < n; k++) {
    u32 vi = indexed ? L16(ib->data + (start + k) * 2) + d->base_vertex : start + k;
    if ((u64)vi * stride + vd->col_off + 4 > vb->size) return 0;
    if (L32(vb->data + vi * stride + vd->col_off) & 0xffffff) return 0;
  }
  return 1;
}
/* A story video's frame is zoomed so its width fills the target; on while the game draws one (gfx_video_draw). */
void gfx_video_draw(int on) { video_on = on; }
/* Temporary: print what a draw is and where its first vertices land, for the display work. */
static void debug_draw(u32 pic, Device *d, u32 vs, u32 fmt, int rhw, int indexed, u32 start, const VDecl *vd) {
  float m34 = 0, m44 = 1; memcpy(&m34, &d->transforms[3][11], 4); memcpy(&m44, &d->transforms[3][15], 4);
  int stream = vd->pos_stream ? 1 : 0;
  Buffer *vb = d->streams[stream][0] ? get_buffer(d->streams[stream][0]) : 0;
  Buffer *ib = indexed ? get_buffer(d->indices) : 0;
  const u32 *vp = d->viewport;
  fprintf(stderr, "DRAW pic=%u vs=%08x fmt=%08x rhw=%d p34=%g p44=%g vp=%u,%u,%u,%u tex=%08x", pic, vs, fmt, rhw, m34, m44, vp[0], vp[1], vp[2], vp[3], d->textures[0]);
  for (int i = 0; i < 2; i++) { const u32 *s = d->texstage[i]; if (i && s[D3DTSS_COLOROP] == 1) break; fprintf(stderr, " s%d=%u(%x,%x)/%u(%x,%x)", i, s[1], s[2], s[3], s[4], s[5], s[6]); }
  if (vb && d->streams[stream][1] >= vd->pos_off + (rhw ? 16u : 12u)) {
    for (int i = 0; i < 4; i++) {
      u32 vi = start + (u32)i + (indexed ? (ib ? L16(ib->data + (start + (u32)i) * 2) + d->base_vertex : 0) : 0);
      if (indexed && ib) vi = L16(ib->data + (start + (u32)i) * 2) + d->base_vertex;
      if ((u64)vi * d->streams[stream][1] + vd->pos_off + (rhw ? 16u : 12u) > vb->size) break;
      const u8 *q = M + vb->data + (u64)vi * d->streams[stream][1] + vd->pos_off; float x, y, z, w = 0;
      memcpy(&x, q, 4); memcpy(&y, q + 4, 4); memcpy(&z, q + 8, 4); if (rhw) memcpy(&w, q + 12, 4);
      fprintf(stderr, " (%g,%g,%g%s)", x, y, z, rhw ? ",w" : "");
      if (fmt == 0x144 && d->streams[stream][1] >= 28) { u32 colour; float t[2]; memcpy(&colour, q + 16, 4); memcpy(t, q + 20, 8); fprintf(stderr, "{%08x %g %g}", colour, t[0], t[1]); }
    }
  }
  fprintf(stderr, "\n");
}
/* Metal has no triangle fans. Triangle i of a fan is (i+1, i+2, 0): the same winding, and the vertex that gives the colour in flat shading is the first. */
#define FAN_MAX 1024
static id<MTLBuffer> fan_indices(void) {
  static id<MTLBuffer> b;
  if (!b) {
    u16 ix[FAN_MAX * 3];
    for (u32 i = 0; i < FAN_MAX; i++) { ix[3 * i] = (u16)(i + 1); ix[3 * i + 1] = (u16)(i + 2); ix[3 * i + 2] = 0; }
    b = [dev newBufferWithBytes:ix length:sizeof ix options:MTLResourceStorageModeShared];
    if (!b) pk_die("cannot make the buffer for triangle fans");
  }
  return b;
}
void gfx_draw(Device *d, u32 prim, u32 start, u32 count, int indexed) {
  begin_picture();
  u32 pic = pk_clock_pictures() + 1;
  if (prim != 4 && prim != 5 && (indexed || prim != 6)) pk_die("primitive type %u is not written yet", prim);
  if (step_pic && pic == step_pic && ndraw && step_n && ndraw % step_n == 0) snapshot(pic, ndraw);
  u32 vs = d->vshader, fmt; VDecl vd; int rhw;
  if (vs >= 0xf0000001u) {
    u32 idx = vs - 0xf0000001u;
    if (idx >= (u32)d->next_vshader) pk_die("vertex shader %08x is not written yet", vs);
    vd = d->vdecl[idx]; fmt = vd.fmt; rhw = 0;
  } else { fmt = vs; rhw = (fmt & 0xe) == 4; fvf_vdecl(fmt, &vd); }
  int is3d = !rhw && projection_is_3d(d);
  u32 n = prim == 4 ? count * 3 : count + 2;
  if (indexed) {
  if (!d->indices) pk_die("a draw has no index buffer");
  Buffer *ib = get_buffer(d->indices);
  if (ib->format != 101) pk_die("index format %u is not written yet", ib->format);
  if (((u64)start + (u64)n) * 2 > ib->size) pk_die("a draw reads past its index buffer");
  if (prim == 5) {
    const u16 *ix = (const u16 *)(M + ib->data) + start;
    for (u32 i = 0; i < n; i++) if (ix[i] == 0xffff) pk_die("index 0xFFFF in a triangle strip");
  }
  }
  for (int i = 2; i < 8; i++) {
    u32 o = d->texstage[i][D3DTSS_COLOROP], a = d->texstage[i][D3DTSS_ALPHAOP];
    if ((o && o != 1) || (a && a != 1)) pk_die("a draw uses texture stage %d, which is not written yet", i);
  }
  if (!d->streams[0][0]) pk_die("a draw has no vertex stream");
  if (!d->streams[0][1]) pk_die("a draw has a zero vertex stride");
  if (!indexed && ((u64)start + (u64)n) * d->streams[0][1] > get_buffer(d->streams[0][0])->size) pk_die("a draw reads past its vertex buffer");
  if (prim == 6 && count > FAN_MAX) pk_die("a triangle fan of %u triangles is too large", count);
  if (d->streams[0][1] < vd.max0) pk_die("vertex declaration needs %u bytes in stream 0, but the stride is %u", vd.max0, d->streams[0][1]);
  if (vd.uses1 && (!d->streams[1][0] || d->streams[1][1] < vd.max1)) pk_die("vertex declaration needs %u bytes in stream 1, but the stride is %u", vd.max1, d->streams[1][1]);
  u32 op0 = d->texstage[0][D3DTSS_COLOROP]; if (!op0) op0 = 4;
  u32 op1 = d->texstage[1][D3DTSS_COLOROP]; if (!op1) op1 = 1;
  if (op0 > 5 || op1 > 5) pk_die("texture operation %u is not written yet", op0 > 5 ? op0 : op1);
  u32 aop0 = d->texstage[0][D3DTSS_ALPHAOP], aop1 = d->texstage[1][D3DTSS_ALPHAOP];
  if (aop0 > 5 || aop1 > 5) pk_die("texture operation %u is not written yet", aop0 > 5 ? aop0 : aop1);
  PipeKey k; memset(&k, 0, sizeof k);
  k.v[0] = fmt; k.v[1] = d->render[D3DRS_LIGHTING] != 0 && !rhw;
  k.v[2] = d->render[D3DRS_FOGENABLE] != 0 && !rhw;
  k.v[3] = d->render[D3DRS_SHADEMODE] == 1;
  k.v[4] = d->render[D3DRS_ALPHATESTENABLE] != 0;
  k.v[5] = d->render[D3DRS_ALPHAFUNC];
  k.v[6] = d->texstage[0][D3DTSS_TEXCOORDINDEX];
  k.v[7] = d->texstage[1][D3DTSS_TEXCOORDINDEX];
  k.v[8] = d->texstage[0][D3DTSS_TEXTURETRANSFORMFLAGS] != 0;
  k.v[9] = d->texstage[1][D3DTSS_TEXTURETRANSFORMFLAGS] != 0;
  k.v[10] = op0; k.v[11] = d->texstage[0][D3DTSS_COLORARG1]; k.v[12] = d->texstage[0][D3DTSS_COLORARG2];
  k.v[13] = aop0; k.v[14] = d->texstage[0][D3DTSS_ALPHAARG1]; k.v[15] = d->texstage[0][D3DTSS_ALPHAARG2];
  k.v[16] = d->textures[0] != 0;
  k.v[17] = op1; k.v[18] = d->texstage[1][D3DTSS_COLORARG1]; k.v[19] = d->texstage[1][D3DTSS_COLORARG2];
  k.v[20] = aop1; k.v[21] = d->texstage[1][D3DTSS_ALPHAARG1]; k.v[22] = d->texstage[1][D3DTSS_ALPHAARG2];
  k.v[23] = d->textures[1] != 0;
  k.v[24] = d->render[D3DRS_ALPHABLENDENABLE] != 0;
  k.v[25] = k.v[24] ? d->render[D3DRS_SRCBLEND] : 0;
  k.v[26] = k.v[24] ? d->render[D3DRS_DESTBLEND] : 0;
  k.v[29] = k.v[24] && d->render[D3DRS_BLENDOP] > 1 ? d->render[D3DRS_BLENDOP] : 0;   /* 1, add, is the normal one */
  k.v[27] = d->render[D3DRS_COLORWRITEENABLE]; k.v[28] = d->render[D3DRS_NORMALIZENORMALS] != 0;
  /* Values that make no difference must not make another pipeline: each new one costs milliseconds in the middle of the game. */
  if (!k.v[4]) k.v[5] = 0;
  if (op0 == 1) { k.v[11] = k.v[12] = k.v[13] = k.v[14] = k.v[15] = 0; k.v[17] = op1 = 1; }
  if (op1 == 1) k.v[7] = k.v[9] = k.v[18] = k.v[19] = k.v[20] = k.v[21] = k.v[22] = k.v[23] = 0;
  if (rhw) k.v[8] = k.v[9] = 0;
  for (int i = 10; i <= 20; i += i == 13 ? 4 : 3) { if (k.v[i] == 2) k.v[i + 2] = 0; if (k.v[i] == 3) k.v[i + 1] = 0; }
  if (k.v[2] && d->render[D3DRS_FOGVERTEXMODE] != 3) pk_die("fog mode %u is not written yet", d->render[D3DRS_FOGVERTEXMODE]);
  const u32 *vp = d->viewport;
  u32 vx = vp[0], vy = vp[1], vw = vp[2], vh = vp[3];
  if (!vw || !vh) { vx = 0; vy = 0; vw = GW; vh = GH; }
  if (drawlog_on && pic >= drawlog_first && pic <= drawlog_last) debug_draw(pic, d, vs, fmt, rhw, indexed, start, &vd);
  if (getenv("PK_TEXDUMP")) { pk_dump_texture(d->textures[0]); if (d->textures[1]) pk_dump_texture(d->textures[1]); }
  if ((u64)vx + vw > GW || (u64)vy + vh > GH || vp[4] != 0 || vp[5] != 0x3f800000u)
    pk_die("a viewport outside the game's own picture is not written yet: %u %u %u %u %08x %08x", vp[0], vp[1], vp[2], vp[3], vp[4], vp[5]);
  if (!enc) pass(0, 0, 0, 0);
  u32 AX, AY, AW, AH; pk_display_area(&AX, &AY, &AW, &AH);
  int wide3d = is3d && pk_display_wide();
  int plain = rhw && rhw_covers_width(d, start, n, indexed, &vd) && looks_plain(d, start, n, indexed, &vd, fmt, op0, op1), effect = plain && pk_display_wide();
  float vbox[4];
  int video = pk_display_wide() && video_on && rhw && rhw_bounds(d, start, n, indexed, &vd, vbox);
  u32 mx, my, mw, mh;
  if (wide3d || effect || video) {
    mx = (u32)((u64)vx * W / GW); my = (u32)((u64)vy * H / GH);
    u32 mx1 = (u32)((u64)(vx + vw) * W / GW), my1 = (u32)((u64)(vy + vh) * H / GH);
    mw = mx1 - mx; mh = my1 - my;
  } else {
    mx = AX + (u32)((u64)vx * AW / GW); my = AY + (u32)((u64)vy * AH / GH);
    u32 mx1 = AX + (u32)((u64)(vx + vw) * AW / GW), my1 = AY + (u32)((u64)(vy + vh) * AH / GH);
    mw = mx1 - mx; mh = my1 - my;
  }
  if (!mw || !mh) return;
  if (is3d || video) has_depth = 1;
  /* Half a pixel of the game is more than half a pixel of a larger target: black bars would leave a thin line of the background at their edges.
     Plain shapes begin and end on whole pixels of the target, rounded as the viewports are, so that they meet. */
  int snap = plain && !video && (mw != vw || mh != vh);
  k.v[30] = video;
  u32 want_vp[6] = {mx, my, mw, mh, vp[4], vp[5]};
  if (!last_vp_valid || memcmp(last_vp, want_vp, sizeof want_vp)) {
    MTLViewport mv; mv.originX = (double)mx; mv.originY = (double)my; mv.width = (double)mw; mv.height = (double)mh; mv.znear = 0.0; mv.zfar = 1.0;
    [enc setViewport:mv]; memcpy(last_vp, want_vp, sizeof want_vp); last_vp_valid = 1;
  }
  id<MTLRenderPipelineState> ps = pipeline_for(&k);
  DepthKey dk; memset(&dk, 0, sizeof dk);
  if (d->render[D3DRS_ZENABLE]) {
    dk.v[0] = d->render[D3DRS_ZFUNC] - 1; dk.v[1] = d->render[D3DRS_ZWRITEENABLE] != 0;
  } else { dk.v[0] = (u32)MTLCompareFunctionAlways; dk.v[1] = 0; }
  dk.v[2] = d->render[D3DRS_STENCILENABLE] != 0;
  if (dk.v[2]) {
    dk.v[3] = d->render[D3DRS_STENCILFUNC] - 1;
    dk.v[4] = d->render[D3DRS_STENCILFAIL]; dk.v[5] = d->render[D3DRS_STENCILZFAIL]; dk.v[6] = d->render[D3DRS_STENCILPASS];
    dk.v[7] = d->render[D3DRS_STENCILMASK]; dk.v[8] = d->render[D3DRS_STENCILWRITEMASK];
  }
  id<MTLDepthStencilState> zs = depth_for(&dk);
  if (ps != last_ps) { [enc setRenderPipelineState:ps]; last_ps = ps; }
  if (zs != last_zs) { [enc setDepthStencilState:zs]; last_zs = zs; }
  u32 cull = d->render[D3DRS_CULLMODE];
  if (cull != last_cull) { [enc setCullMode:cull == 2 ? MTLCullModeFront : cull == 3 ? MTLCullModeBack : MTLCullModeNone]; last_cull = cull; }
  if (dk.v[2]) { u32 ref = d->render[D3DRS_STENCILREF]; if (ref != last_ref) { [enc setStencilReferenceValue:ref]; last_ref = ref; } }
  id<MTLTexture> tx[2]; id<MTLSamplerState> sm[2];
  for (int i = 0; i < 2; i++) {
    if (d->textures[i]) tx[i] = texture_for(d, d->textures[i], pic); else tx[i] = white;
    SamplerKey sk; stage_sampler_key(d, (u32)i, &sk); sm[i] = sampler_for(&sk);
  }
  if (tx[0] != last_t0) { [enc setFragmentTexture:tx[0] atIndex:0]; last_t0 = tx[0]; }
  if (tx[1] != last_t1) { [enc setFragmentTexture:tx[1] atIndex:1]; last_t1 = tx[1]; }
  if (sm[0] != last_s0) { [enc setFragmentSamplerState:sm[0] atIndex:0]; last_s0 = sm[0]; }
  if (sm[1] != last_s1) { [enc setFragmentSamplerState:sm[1] atIndex:1]; last_s1 = sm[1]; }
  U u; memset(&u, 0, sizeof u);
  {
    const float *proj = (const float *)d->transforms[3];
    float kwide = pk_display_wide() ? (float)pk_display_k() : 1.0f;
    if (d->matrix_dirty) {
      mul(cached_wv, (const float *)d->transforms[256], (const float *)d->transforms[2]);
      mul(cached_wvp, cached_wv, proj);
      float pw[16]; memcpy(pw, proj, 64); for (int i = 0; i < 4; i++) pw[i * 4] *= kwide;
      mul(cached_wvp_wide, cached_wv, pw);
      cached_wide_k = kwide; d->matrix_dirty = 0;
    } else if (kwide != cached_wide_k) {
      float pw[16]; memcpy(pw, proj, 64); for (int i = 0; i < 4; i++) pw[i * 4] *= kwide;
      mul(cached_wvp_wide, cached_wv, pw); cached_wide_k = kwide;
    }
    memcpy(u.wvp, wide3d ? cached_wvp_wide : cached_wvp, 64);
  }
  memcpy(u.wv, cached_wv, 64); memcpy(u.w, d->transforms[256], 64);
  memcpy(u.tm[0], d->transforms[16], 64); memcpy(u.tm[1], d->transforms[17], 64);
  if (k.v[1]) set_lights(d, (fmt & 0x40) != 0);
  u.fogc[0] = (float)((d->render[D3DRS_FOGCOLOR] >> 16) & 255) / 255.0f;
  u.fogc[1] = (float)((d->render[D3DRS_FOGCOLOR] >> 8) & 255) / 255.0f;
  u.fogc[2] = (float)(d->render[D3DRS_FOGCOLOR] & 255) / 255.0f;
  u.size[0] = (float)GW; u.size[1] = (float)GH; u.vsize[0] = (float)mw; u.vsize[1] = (float)mh;
  if (video) memcpy(u.vrect, vbox, 16); else u.vrect[0] = snap; u.aref = (float)d->render[D3DRS_ALPHAREF] / 255.0f;
  u.pos_stream = vd.pos_stream; u.pos_off = vd.pos_off; u.nrm_stream = vd.nrm_stream; u.nrm_off = vd.nrm_off;
  u.col_stream = vd.col_stream; u.col_off = vd.col_off;
  memset(u.tex_stream, 0, sizeof u.tex_stream); memset(u.tex_off, 0, sizeof u.tex_off);
  for (int i = 0; i < 3; i++) { u.tex_stream[i] = vd.tex_stream[i]; u.tex_off[i] = vd.tex_off[i]; }
  memcpy(&u.fog[0], &d->render[D3DRS_FOGSTART], 4); memcpy(&u.fog[1], &d->render[D3DRS_FOGEND], 4);
  u.stride = (int)d->streams[0][1]; u.stride1 = vd.uses1 ? (int)d->streams[1][1] : 0;
  [enc setVertexBytes:&u length:sizeof u atIndex:2];
  [enc setFragmentBytes:&u length:sizeof u atIndex:2];
  id<MTLBuffer> v0 = buffer_metal(d->streams[0][0]);
  id<MTLBuffer> v1 = vd.uses1 ? buffer_metal(d->streams[1][0]) : v0;
  id<MTLBuffer> ibm = indexed ? buffer_metal(d->indices) : nil;
  if (v0 != last_v0) { [enc setVertexBuffer:v0 offset:0 atIndex:0]; last_v0 = v0; }
  if (v1 != last_v1) { [enc setVertexBuffer:v1 offset:0 atIndex:1]; last_v1 = v1; }
  NSUInteger ioff = (NSUInteger)start * 2;
  MTLPrimitiveType pt = prim == 4 ? MTLPrimitiveTypeTriangle : MTLPrimitiveTypeTriangleStrip;
  if (!indexed) {
    if (prim == 6) [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:count * 3 indexType:MTLIndexTypeUInt16 indexBuffer:fan_indices() indexBufferOffset:0
                                instanceCount:1 baseVertex:(NSInteger)start baseInstance:0];
    else [enc drawPrimitives:pt vertexStart:start vertexCount:n];
    ndraw++; return;
  }
  [enc drawIndexedPrimitives:pt indexCount:n indexType:MTLIndexTypeUInt16 indexBuffer:ibm indexBufferOffset:ioff
                  instanceCount:1 baseVertex:(NSInteger)d->base_vertex baseInstance:0];
  ndraw++;
}

static void draw_overlay_overlay(id<MTLRenderCommandEncoder> e, u32 dw, u32 dh) {
  if (!overlay_pipe || !overlay_sampler) return;
  PkOverlay o;
  if (!pk_overlay || !pk_overlay(dw, dh, &o) || !o.texture || o.alpha <= 0) return;
  [e setRenderPipelineState:overlay_pipe];
  float r[4] = {o.x0, o.y0, o.x1, o.y1};
  [e setVertexBytes:r length:sizeof r atIndex:0];
  float a = o.alpha;
  [e setFragmentBytes:&a length:sizeof a atIndex:1];
  [e setFragmentTexture:(__bridge id<MTLTexture>)o.texture atIndex:0];
  [e setFragmentSamplerState:overlay_sampler atIndex:0];
  [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}
static void draw_window_picture(id<MTLRenderCommandEncoder> e, u32 dw, u32 dh) {
  [e setRenderPipelineState:display_pipe];
  float va = dh ? (float)dw / (float)dh : 1.0f, ia = (float)W / (float)H;
  float sx = 1.0f, sy = 1.0f;
  if (va > ia) sx = ia / va; else sy = va / ia;
  float r[4] = {sx, sy, 0.0f, 0.0f};
  [e setVertexBytes:r length:sizeof r atIndex:0];
  [e setFragmentTexture:rt atIndex:0];
  [e setFragmentSamplerState:display_sampler atIndex:0];
  [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  draw_overlay_overlay(e, dw, dh);
}
static void present_to_layer(u32 pic) {
  if (enc) { [enc endEncoding]; enc = nil; }
  CAMetalLayer *layer = (__bridge CAMetalLayer *)pk_window_layer();
  /* The speed test shows only as many pictures as the screen can take. Otherwise it would measure the screen. */
  if (!layer || (novsync && now_ns() - shown_ns < 20000000ull)) { commit_current(pic); return; }
  shown_ns = now_ns();
  while (inflight.count >= 3) wait_one();
  u64 t = now_ns();
  void *rest = pk_rest_begin();              /* the sound thread goes on while we wait for the screen */
  id<CAMetalDrawable> drawable = [layer nextDrawable];
  pk_rest_end(rest);
  waited_ms += (double)(now_ns() - t) / 1000000.0;
  if (!drawable) { commit_current(pic); return; }
  if (!cb) cb = [queue commandBuffer];
  MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
  p.colorAttachments[0].texture = drawable.texture;
  p.colorAttachments[0].loadAction = MTLLoadActionClear;
  p.colorAttachments[0].storeAction = MTLStoreActionStore;
  p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
  id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:p];
  if (!e) pk_die("cannot make the picture encoder");
  draw_window_picture(e, (u32)drawable.texture.width, (u32)drawable.texture.height);
  [e endEncoding];
  [cb presentDrawable:drawable];
  commit_current(pic);
}

static int overlay_shot_done;
static int overlay_shot_size(u32 *w, u32 *h) {
  const char *wt = getenv("PK_WINDOW"); unsigned ww = 0, wh = 0;
  if (wt && sscanf(wt, "%ux%u", &ww, &wh) == 2 && ww && wh) { *w = ww; *h = wh; return 1; }
  *w = pk_display_target_w(); *h = pk_display_target_h();
  if (!*w || !*h) { *w = W; *h = H; }
  return *w && *h;
}
static void overlay_write_png(const char *path, const void *px, u32 w, u32 h) {
  NSData *data = [NSData dataWithBytes:px length:(NSUInteger)w * (NSUInteger)h * 4];
  CGDataProviderRef prov = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
  CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
  CGImageRef img = prov ? CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs,
    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, prov, NULL, false, kCGRenderingIntentDefault) : NULL;
  if (prov) CGDataProviderRelease(prov);
  CGColorSpaceRelease(cs);
  if (!img) return;
  CFURLRef url = (__bridge CFURLRef)[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
  CGImageDestinationRef dst = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL);
  if (dst) { CGImageDestinationAddImage(dst, img, NULL); CGImageDestinationFinalize(dst); CFRelease(dst); }
  CGImageRelease(img);
}
static void overlay_try_shot(u32 pic) {
  if (overlay_shot_done) return;
  const char *path = getenv("PK_TROPHY_SHOT"); if (!path || !*path) return;
  u32 sw = 0, sh = 0; if (!overlay_shot_size(&sw, &sh)) return;
  PkOverlay o;
  if (!pk_overlay || !pk_overlay(sw, sh, &o) || !o.capture) return;
  if (enc) { [enc endEncoding]; enc = nil; }
  if (cb) commit_current(pic);
  while (inflight.count) wait_one();
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
    width:sw height:sh mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  td.storageMode = MTLStorageModePrivate;
  id<MTLTexture> dst = [dev newTextureWithDescriptor:td];
  id<MTLBuffer> staging = [dev newBufferWithLength:(NSUInteger)sw * sh * 4 options:MTLResourceStorageModeShared];
  if (!dst || !staging) return;
  id<MTLCommandBuffer> b = [queue commandBuffer];
  MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
  p.colorAttachments[0].texture = dst;
  p.colorAttachments[0].loadAction = MTLLoadActionClear;
  p.colorAttachments[0].storeAction = MTLStoreActionStore;
  p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
  id<MTLRenderCommandEncoder> e = [b renderCommandEncoderWithDescriptor:p];
  if (!e) return;
  draw_window_picture(e, sw, sh);
  [e endEncoding];
  id<MTLBlitCommandEncoder> blit = [b blitCommandEncoder];
  [blit copyFromTexture:dst sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(sw, sh, 1)
                 toBuffer:staging destinationOffset:0 destinationBytesPerRow:(NSUInteger)sw * 4 destinationBytesPerImage:(NSUInteger)sw * sh * 4];
  [blit endEncoding];
  [b commit];
  [b waitUntilCompleted];
  if (b.status == MTLCommandBufferStatusCompleted) {
    overlay_write_png(path, staging.contents, sw, sh);
    overlay_shot_done = 1;
  }
}
/* A menu or a loading picture is flat and fills the 4:3 area only, but the game may have cleared everything in the level's own colour: black
   beside it. Flat pictures begin half a pixel of the game inside the area, so the first column and row that this leaves open are black too. */
static void black_sides(void) {
  u32 x, y, w, h; pk_display_area(&x, &y, &w, &h);
  if (has_depth || !ndraw || (w == GW && h == GH && w == W && h == H)) return;
  u32 open_x = w > GW ? (u32)ceil(0.5 * w / GW - 0.5) : 0, open_y = h > GH ? (u32)ceil(0.5 * h / GH - 0.5) : 0;
  const u32 part[4][4] = {{0, 0, x + open_x, H}, {x + w, 0, W - x - w, H}, {0, 0, W, y + open_y}, {0, y + h, W, H - y - h}};
  for (int i = 0; i < 4; i++) { u32 v[6] = {part[i][0], part[i][1], part[i][2], part[i][3], 0, 0x3f800000u}; if (v[2] && v[3]) clear_part(v, 1, 0, 1, 0); }
}
void gfx_present(void) {
  pk_window_picture(0);
  begin_picture();
  black_sides(); has_depth = 0;
  u32 pic = pk_clock_pictures() + 1;
  ensure_stats(pic);
  u64 now = now_ns();
  all_ms[pic] = (double)(last_present_ns ? now - last_present_ns : now - start_ns) / 1000000.0;
  cpu_ms[pic] = all_ms[pic] - waited_ms; waited_ms = 0;
  last_present_ns = now;
  if (ndraw > 100 && !first_game_pic) {
    first_game_pic = pic;
    loading_seconds = (double)(now - start_ns) / 1000000000.0;
    rss_loading = rss_mb();
  }
  overlay_try_shot(pic);
  if (wanted_shot(pic)) {
    snapshot(pic, 0);
    if (!hidden) present_to_layer(pic);
  } else if (hidden) {
    commit_current(pic);
  } else {
    present_to_layer(pic);
  }
  last_picture = pic;
  pk_window_picture(1);
  ndraw = 0;
  end_picture();
}

static void stat_values(double *src, u32 first, u32 last, double *avg, double *slow1, double *slow) {
  *avg = *slow1 = *slow = 0;
  if (first > last) return;
  u32 n = last - first + 1;
  double *a = malloc((size_t)n * sizeof(double));
  if (!a) return;
  double sum = 0;
  for (u32 i = 0; i < n; i++) { a[i] = src[first + i]; sum += a[i]; }
  for (u32 i = 0; i < n; i++) for (u32 j = i + 1; j < n; j++) if (a[j] > a[i]) { double t = a[i]; a[i] = a[j]; a[j] = t; }
  u32 k = (n + 99) / 100; if (!k) k = 1; if (k > n) k = n;
  double s = 0; for (u32 i = 0; i < k; i++) s += a[i];
  *avg = sum / n; *slow1 = s / k; *slow = a[0];
  free(a);
}
static void gfx_atexit(void) {
  while (inflight.count) wait_one();
  rss_end = rss_mb();
  if (pool_token) { objc_autoreleasePoolPop(pool_token); pool_token = 0; }
  if (!stats_on) return;
  u32 first = first_game_pic ? first_game_pic + 1 : 0, last = last_picture;
  double ca, c1, cs, ga, g1, gs, aa, a1, as;
  stat_values(all_ms, first, last, &aa, &a1, &as);
  stat_values(cpu_ms, first, last, &ca, &c1, &cs);
  stat_values(gpu_ms, first, last, &ga, &g1, &gs);
  printf("stats: pictures %u, measured %u, loading %.3f s, all avg %.3f ms, slowest 1%% %.3f ms, slowest %.3f ms, processor avg %.3f ms, slowest 1%% %.3f ms, slowest %.3f ms, gpu avg %.3f ms, slowest 1%% %.3f ms, slowest %.3f ms, pipelines %u\n",
         last, first ? last - first + 1 : 0, loading_seconds, aa, a1, as, ca, c1, cs, ga, g1, gs, (u32)pipes.count);
  printf("memory: rss_loading %.1f MB, rss_end %.1f MB\n", rss_loading, rss_end);
  fflush(stdout);
}
