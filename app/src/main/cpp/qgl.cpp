// GL tracer: sits between the game and libGLESv2.so (the game's DT_NEEDED entry is retargeted to us).
// Always logs shader sources and texture uploads once. On demand, logs every state change and draw
// call of one frame:  adb shell setprop debug.qvr.glframe 1   (set to 0 and back to 1 for another capture)
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <stdint.h>
#include <android/log.h>
#include <sys/system_properties.h>
#include <GLES2/gl2.h>

#define TAG "QGL"
static void* g_lib = NULL;
static void* real_sym(const char* n) {
    if (!g_lib) g_lib = dlopen("libGLESv2.so", RTLD_NOW);
    void* p = g_lib ? dlsym(g_lib, n) : NULL;
    if (!p) __android_log_print(ANDROID_LOG_ERROR, TAG, "missing real %s", n);
    return p;
}
#define REAL(ret, args, name) static ret (*real_##name)args = NULL; if (!real_##name) real_##name = (ret (*)args)real_sym(#name)

// ---- tracked state
static struct {
    bool blend, depth, scissor, cull, dither;
    GLenum bsrc, bdst, dfunc, active;
    GLboolean dmask;
    GLuint prog, fbo, tex[8];
    GLint vp[4], sc[4];
} S = {false, false, false, false, false, 1, 0, 0x201, 0x84C0, 1, 0, 0, {0}, {0}, {0}};

static int g_cap = 0, g_capCount = 0; static bool g_armedUsed = false; static unsigned g_clears = 0;
static int g_shaders = 0, g_texs = 0;
// ---- vertex data tracking (so a captured frame can show the actual vertices of each draw)
struct BufCopy { GLuint id; size_t size; unsigned char* data; };
static BufCopy g_bufs[128]; static int g_nbufs = 0; static GLuint g_arrayBuf = 0;
struct AttribRec { GLint size; GLenum type; GLboolean norm; GLsizei stride; const void* ptr; GLuint buf; };
static AttribRec g_attr[8];
struct AttribName { GLuint prog; GLint idx; char name[24]; };
static AttribName g_anames[64]; static int g_nanames = 0;
static void store_buf(GLuint id, const void* data, size_t size) {
    int k = -1;
    for (int i = 0; i < g_nbufs; i++) if (g_bufs[i].id == id) { k = i; break; }
    if (k < 0) { if (g_nbufs >= 128) return; k = g_nbufs++; g_bufs[k].data = NULL; }
    free(g_bufs[k].data);
    g_bufs[k].id = id; g_bufs[k].size = size; g_bufs[k].data = (unsigned char*)malloc(size);
    if (g_bufs[k].data) memcpy(g_bufs[k].data, data, size);
}
static int g_stateFix = 1;        // debug.qvr.statefix (1 = on): re-apply the game's own blend/depth/texture-unit settings at each pass start
static bool g_blendFuncSet = false, g_depthFuncSet = false; static int g_fixLogs = 0;
static uint32_t fnv(uint32_t h, const void* p, size_t n) { const unsigned char* b = (const unsigned char*)p; while (n--) { h ^= *b++; h *= 16777619u; } return h; }
static double mono_s() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

// ---- flip watch (debug.qvr.flipwatch = 1): for every eye pass, log what changed in the game's draw list since the previous pass of
// the same eye: the number of draws, and per draw the program, texture, vertex count and a hash of its vertex data.
struct FwDraw { unsigned prog, tex, count; uint32_t vh; float p[3]; };
struct FwPass { int n; GLint vx; FwDraw d[48]; };
static FwPass g_fwCur, g_fwPrev[2]; static bool g_fwPrevOk[2] = {false, false};
static int g_flipWatch = 0, g_flipLogs = 0;

// ---- double-draw fix (debug.qvr.drawfix, default 1). The game changes animation state inside draw_menu(): the selected card's yaw
// is wrapped by -pi (that wrap is what picks the FRONT texture) and yaw, pitch are multiplied by 0.9; cards_alpha gets +20. In VR
// draw_menu() runs once per eye, so the right eye saw an already-wrapped yaw (back texture, 10% less turned). And when a 72 Hz frame
// had no game update (tick unchanged) the left eye reused that leftover yaw: the one-frame back-texture flash. So every draw now
// starts from the state the last game update left: the right eye, and frames without an update, get it restored first.
static int g_drawFix = 1;
static float *g_yaw = NULL, *g_pitch = NULL; static unsigned char* g_alpha = NULL; static int* g_tick = NULL;
static float g_keptYaw, g_keptPitch; static unsigned char g_keptAlpha[32]; static int g_keptTick; static bool g_kept = false;
static int g_lastEye = 1, g_findTries = 0;
static void draw_state_fix(int eye) {
    if (!g_drawFix) { g_kept = false; return; }
    if (!g_tick) {
        if (g_findTries >= 2000) return;
        g_findTries++;
        void* h = dlopen("libmekorama.so", RTLD_NOW | RTLD_NOLOAD);
        if (!h) return;
        g_yaw = (float*)dlsym(h, "menu_selected_yaw"); g_pitch = (float*)dlsym(h, "menu_selected_pitch");
        g_alpha = (unsigned char*)dlsym(h, "cards_alpha");
        int* t = (int*)dlsym(h, "tick");
        if (!g_yaw || !g_pitch || !g_alpha || !t) { g_findTries = 2000; __android_log_print(ANDROID_LOG_INFO, "QGL", "DRAWFIX: game variables not found, fix off"); return; }
        g_tick = t;
        __android_log_print(ANDROID_LOG_INFO, "QGL", "DRAWFIX: active");
    }
    if (eye == g_lastEye) return;                                  // a further clear within the same eye pass
    g_lastEye = eye;
    if (eye == 0 && (!g_kept || *g_tick != g_keptTick)) {          // first draw after a game update: remember what it left
        g_keptYaw = *g_yaw; g_keptPitch = *g_pitch; memcpy(g_keptAlpha, g_alpha, 32); g_keptTick = *g_tick; g_kept = true;
    } else if (g_kept) {                                           // every further draw of that update starts from the same state
        *g_yaw = g_keptYaw; *g_pitch = g_keptPitch; memcpy(g_alpha, g_keptAlpha, 32);
    }
}
static void fw_finalize() {
    if (g_flipWatch && g_fwCur.n > 0) {
        const int side = g_fwCur.vx > 0 ? 1 : 0;                       // 0 = left eye pass, 1 = right eye pass
        const double ms = mono_s() * 1000.0;
        const FwPass& p = g_fwPrev[side];
        if (g_fwPrevOk[side]) {
            if (p.n != g_fwCur.n && g_flipLogs < 400) {
                g_flipLogs++;
                char seq[300]; size_t o = 0; seq[0] = 0;
                for (int i = 0; i < g_fwCur.n && o + 24 < sizeof(seq); i++) o += snprintf(seq + o, sizeof(seq) - o, "%u:%u:%u ", g_fwCur.d[i].prog, g_fwCur.d[i].tex, g_fwCur.d[i].count);
                __android_log_print(ANDROID_LOG_INFO, "QGL", "FLIPW t=%.1fms %s pass: %d draws (was %d): %s", ms, side ? "RIGHT" : "LEFT ", g_fwCur.n, p.n, seq);
            }
            const int m = p.n < g_fwCur.n ? p.n : g_fwCur.n;
            for (int i = 0; i < m && g_flipLogs < 400; i++) {
                const FwDraw& a = p.d[i]; const FwDraw& b = g_fwCur.d[i];
                if (b.prog == 21 || b.prog == 15) continue;                // 3D objects and shadows animate every frame
                if (a.prog == b.prog && a.tex == b.tex && a.count == b.count && a.vh == b.vh) continue;
                g_flipLogs++;
                __android_log_print(ANDROID_LOG_INFO, "QGL", "FLIPW t=%.1fms %s draw %d prog %u tex %u->%u count %u->%u vh %08x->%08x first vertex (%.3f,%.3f,%.3f)",
                                    ms, side ? "RIGHT" : "LEFT ", i + 1, a.prog, a.tex, b.tex, a.count, b.count, a.vh, b.vh, b.p[0], b.p[1], b.p[2]);
            }
        }
        g_fwPrev[side] = g_fwCur; g_fwPrevOk[side] = true;
    }
    g_fwCur.n = 0;
}
// ---- live experiments (comma-separated ids). Programs: see the SHADER lines; textures: see TEXIMAGE lines.
//   debug.qvr.skip         program ids that are not drawn at all
//   debug.qvr.skiptex      texture ids (unit 0): draws using them are not drawn
//   debug.qvr.nodepth      program ids drawn with the depth test disabled
//   debug.qvr.nodepthwrite program ids drawn without writing depth
//   debug.qvr.noblend      program ids drawn with blending disabled
//   debug.qvr.skipidx      draw numbers (1,2,3... within each eye pass, game draws only) that are not drawn
struct IdList { int n; unsigned v[16]; };
static IdList g_skip, g_skipTex, g_noDepth, g_noDepthWrite, g_noBlend, g_skipIdx;
static unsigned g_passDraw = 0;
static void parse_list(const char* prop, IdList* out) {
    char v[PROP_VALUE_MAX]; v[0] = 0; IdList l; l.n = 0;
    if (__system_property_get(prop, v) > 0) {
        const char* p = v;
        while (*p && l.n < 16) { while (*p == ',' || *p == ' ') p++; if (!*p) break; l.v[l.n++] = (unsigned)strtoul(p, (char**)&p, 10); }
    }
    if (l.n != out->n || (l.n && memcmp(l.v, out->v, l.n * sizeof(unsigned)))) {
        __android_log_print(ANDROID_LOG_INFO, "QGL", "%s = %s", prop, v[0] ? v : "(none)");
    }
    *out = l;
}
static bool in_list(const IdList& l, unsigned id) { for (int i = 0; i < l.n; i++) if (l.v[i] == id) return true; return false; }
static float prop_f(const char* name, float def) {
    char v[PROP_VALUE_MAX]; v[0] = 0;
    if (__system_property_get(name, v) > 0 && v[0]) return (float)atof(v);
    return def;
}
#define CAP_MAX 1500

static void cap(const char* fmt, ...) {
    if (g_cap != 1) return;
    char b[400]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    __android_log_print(ANDROID_LOG_INFO, TAG, "%04d %s", g_capCount, b);
    if (++g_capCount >= CAP_MAX) { g_cap = 2; __android_log_print(ANDROID_LOG_INFO, TAG, "---- capture end (limit)"); }
}
static void poll_capture() {
    g_stateFix = (int)prop_f("debug.qvr.statefix", 1.0f);
    g_drawFix = (int)prop_f("debug.qvr.drawfix", 1.0f);
    { int fw = (int)prop_f("debug.qvr.flipwatch", 0.0f); if (fw && !g_flipWatch) { g_flipLogs = 0; g_fwPrevOk[0] = g_fwPrevOk[1] = false; g_fwCur.n = 0; __android_log_print(ANDROID_LOG_INFO, "QGL", "flip watch ON"); } g_flipWatch = fw; }
    parse_list("debug.qvr.skip", &g_skip); parse_list("debug.qvr.skiptex", &g_skipTex);
    parse_list("debug.qvr.nodepth", &g_noDepth); parse_list("debug.qvr.nodepthwrite", &g_noDepthWrite);
    parse_list("debug.qvr.noblend", &g_noBlend); parse_list("debug.qvr.skipidx", &g_skipIdx);
    char v[PROP_VALUE_MAX]; v[0] = 0;
    if (__system_property_get("debug.qvr.glframe", v) > 0 && v[0] == '1') {
        if (g_cap == 0 && !g_armedUsed) { g_cap = 1; g_capCount = 0; g_armedUsed = true; __android_log_print(ANDROID_LOG_INFO, TAG, "---- capture start"); }
    } else { g_armedUsed = false; if (g_cap == 2) g_cap = 0; }
}
static void state_line(char* out, size_t n) {
    snprintf(out, n, "prog=%u fbo=%u blend=%d(0x%x,0x%x) depth=%d func=0x%x mask=%d scissor=%d cull=%d tex0=%u vp=%d,%d,%d,%d",
             S.prog, S.fbo, S.blend, S.bsrc, S.bdst, S.depth, S.dfunc, S.dmask, S.scissor, S.cull, S.tex[0],
             S.vp[0], S.vp[1], S.vp[2], S.vp[3]);
}
static void set_cap(GLenum c, bool on) {
    switch (c) { case 0x0BE2: S.blend = on; break; case 0x0B71: S.depth = on; break; case 0x0C11: S.scissor = on; break;
                 case 0x0B44: S.cull = on; break; case 0x0BD0: S.dither = on; break; }
}

extern "C" {

void glEnable(GLenum c) { REAL(void, (GLenum), glEnable); set_cap(c, true); cap("glEnable(0x%x)", c); real_glEnable(c); }
void glDisable(GLenum c) { REAL(void, (GLenum), glDisable); set_cap(c, false); cap("glDisable(0x%x)", c); real_glDisable(c); }
void glBlendFunc(GLenum s, GLenum d) { REAL(void, (GLenum, GLenum), glBlendFunc); g_blendFuncSet = true; S.bsrc = s; S.bdst = d; cap("glBlendFunc(0x%x,0x%x)", s, d); real_glBlendFunc(s, d); }
void glDepthFunc(GLenum f) { REAL(void, (GLenum), glDepthFunc); g_depthFuncSet = true; S.dfunc = f; cap("glDepthFunc(0x%x)", f); real_glDepthFunc(f); }
void glDepthMask(GLboolean m) { REAL(void, (GLboolean), glDepthMask); S.dmask = m; cap("glDepthMask(%d)", m); real_glDepthMask(m); }
void glUseProgram(GLuint p) { REAL(void, (GLuint), glUseProgram); S.prog = p; cap("glUseProgram(%u)", p); real_glUseProgram(p); }
void glActiveTexture(GLenum t) { REAL(void, (GLenum), glActiveTexture); S.active = t; real_glActiveTexture(t); }
void glBindTexture(GLenum target, GLuint t) {
    REAL(void, (GLenum, GLuint), glBindTexture);
    unsigned u = S.active - 0x84C0; if (u < 8) S.tex[u] = t;
    cap("glBindTexture(unit %u, %u)", u, t);
    real_glBindTexture(target, t);
}
void glBindFramebuffer(GLenum target, GLuint f) { REAL(void, (GLenum, GLuint), glBindFramebuffer); S.fbo = f; cap("glBindFramebuffer(%u)", f); real_glBindFramebuffer(target, f); }
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    REAL(void, (GLint, GLint, GLsizei, GLsizei), glViewport);
    S.vp[0] = x; S.vp[1] = y; S.vp[2] = w; S.vp[3] = h; cap("glViewport(%d,%d,%d,%d)", x, y, w, h); real_glViewport(x, y, w, h);
}
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    REAL(void, (GLint, GLint, GLsizei, GLsizei), glScissor);
    S.sc[0] = x; S.sc[1] = y; S.sc[2] = w; S.sc[3] = h; cap("glScissor(%d,%d,%d,%d)", x, y, w, h); real_glScissor(x, y, w, h);
}
static void reassert_state() {
    REAL(void, (GLenum, GLint*), glGetIntegerv);
    REAL(void, (GLenum, GLenum), glBlendFunc);
    REAL(void, (GLenum), glDepthFunc);
    REAL(void, (GLenum), glBlendEquation);
    GLint sr = 0, dr = 0, sa = 0, da = 0, er = 0, ea = 0, df = 0, au = 0;
    real_glGetIntegerv(0x84E0, &au);                                 // GL_ACTIVE_TEXTURE
    real_glGetIntegerv(0x80C9, &sr); real_glGetIntegerv(0x80C8, &dr); real_glGetIntegerv(0x80CB, &sa); real_glGetIntegerv(0x80CA, &da);
    real_glGetIntegerv(0x8009, &er); real_glGetIntegerv(0x883D, &ea); real_glGetIntegerv(0x0B74, &df);
    bool diff = (g_blendFuncSet && ((GLenum)sr != S.bsrc || (GLenum)dr != S.bdst || (GLenum)sa != S.bsrc || (GLenum)da != S.bdst)) ||
                er != 0x8006 || ea != 0x8006 || (g_depthFuncSet && (GLenum)df != S.dfunc) || (GLenum)au != S.active;
    if (diff && g_fixLogs < 30) {
        g_fixLogs++;
        __android_log_print(ANDROID_LOG_INFO, TAG, "STATE LEAK #%d: actual blend rgb=0x%x/0x%x alpha=0x%x/0x%x eq=0x%x/0x%x depthfunc=0x%x activeTexture=0x%x (game believes 0x%x); "
                            "game set blend=0x%x/0x%x (set=%d) depthfunc=0x%x (set=%d) -> %s", g_fixLogs, sr, dr, sa, da, er, ea, df, au, S.active,
                            S.bsrc, S.bdst, (int)g_blendFuncSet, S.dfunc, (int)g_depthFuncSet, g_stateFix ? "re-applying game's values" : "NOT fixing (statefix=0)");
    }
    if (!g_stateFix) return;
    if (g_blendFuncSet) real_glBlendFunc(S.bsrc, S.bdst);
    real_glBlendEquation(0x8006);                                // GL_FUNC_ADD: the game never changes it
    if (g_depthFuncSet) real_glDepthFunc(S.dfunc);
    if ((GLenum)au != S.active) { REAL(void, (GLenum), glActiveTexture); real_glActiveTexture(S.active); }   // the game's own texture unit
}
void glClear(GLbitfield mask) {
    REAL(void, (GLbitfield), glClear);
    if ((++g_clears % 30) == 1) poll_capture();
    draw_state_fix(S.vp[0] > 0 ? 1 : 0);                           // glClear is the first call of each eye's draw_menu()
    fw_finalize();
    reassert_state();
    g_passDraw = 0;
    cap("glClear(0x%x)", mask);
    real_glClear(mask);
}
void glBindBuffer(GLenum target, GLuint buf) {
    REAL(void, (GLenum, GLuint), glBindBuffer);
    if (target == 0x8892) g_arrayBuf = buf;
    real_glBindBuffer(target, buf);
}
void glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    REAL(void, (GLenum, GLsizeiptr, const void*, GLenum), glBufferData);
    if (target == 0x8892 && data && size > 0 && size <= (4 << 20) && g_arrayBuf) store_buf(g_arrayBuf, data, (size_t)size);
    real_glBufferData(target, size, data, usage);
}
void glVertexAttribPointer(GLuint idx, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* ptr) {
    REAL(void, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*), glVertexAttribPointer);
    if (idx < 8) { g_attr[idx].size = size; g_attr[idx].type = type; g_attr[idx].norm = norm; g_attr[idx].stride = stride; g_attr[idx].ptr = ptr; g_attr[idx].buf = g_arrayBuf; }
    real_glVertexAttribPointer(idx, size, type, norm, stride, ptr);
}
GLint glGetAttribLocation(GLuint prog, const GLchar* name) {
    REAL(GLint, (GLuint, const GLchar*), glGetAttribLocation);
    GLint r = real_glGetAttribLocation(prog, name);
    if (r >= 0 && g_nanames < 64) { g_anames[g_nanames].prog = prog; g_anames[g_nanames].idx = r; strncpy(g_anames[g_nanames].name, name, 23); g_anames[g_nanames].name[23] = 0; g_nanames++; }
    return r;
}

static int type_bytes(GLenum t) { return t == 0x1406 ? 4 : (t == 0x1402 || t == 0x1403) ? 2 : 1; }
// one attribute element of vertex 'v' formatted into out; returns false if unavailable
static bool fmt_attr(const AttribRec& a, long v, char* out, size_t cap) {
    size_t elem = (size_t)a.size * type_bytes(a.type), stride = a.stride ? (size_t)a.stride : elem;
    const unsigned char* p;
    if (a.buf) {
        BufCopy* bc = NULL; for (int i = 0; i < g_nbufs; i++) if (g_bufs[i].id == a.buf) bc = &g_bufs[i];
        size_t off = (size_t)(uintptr_t)a.ptr + (size_t)v * stride;
        if (!bc || !bc->data || off + elem > bc->size) return false;
        p = bc->data + off;
    } else { if (!a.ptr) return false; p = (const unsigned char*)a.ptr + (size_t)v * stride; }
    size_t o = 0; out[0] = 0;
    for (int c = 0; c < a.size && o + 16 < cap; c++) {
        if (a.type == 0x1406) { float f; memcpy(&f, p + c * 4, 4); o += snprintf(out + o, cap - o, "%s%.3f", c ? "," : "", f); }
        else if (a.type == 0x1401) o += snprintf(out + o, cap - o, "%s%u", c ? "," : "", (unsigned)p[c]);
        else if (a.type == 0x1403) { uint16_t x; memcpy(&x, p + c * 2, 2); o += snprintf(out + o, cap - o, "%s%u", c ? "," : "", x); }
        else if (a.type == 0x1402) { int16_t x; memcpy(&x, p + c * 2, 2); o += snprintf(out + o, cap - o, "%s%d", c ? "," : "", x); }
        else o += snprintf(out + o, cap - o, "?");
    }
    return true;
}
static void dump_vertices(GLint first, GLsizei count) {
    int na = 0; int idxs[8]; const char* names[8];
    for (int i = 0; i < g_nanames; i++) if (g_anames[i].prog == S.prog && g_anames[i].idx >= 0 && g_anames[i].idx < 8 && na < 8) { idxs[na] = g_anames[i].idx; names[na] = g_anames[i].name; na++; }
    for (int k = 0; k < na; k++) {
        const AttribRec& a = g_attr[idxs[k]];
        cap("  attr %d '%s' size=%d type=0x%x norm=%d stride=%d buffer=%u", idxs[k], names[k], a.size, a.type, a.norm, a.stride, a.buf);
    }
    for (long v = 0; v < count; v++) {
        if (v >= 8 && v < count - 6) continue;                 // first 8 and last 6 vertices
        char line[300]; size_t o = 0; o += snprintf(line, sizeof(line), "  v%ld", v);
        for (int k = 0; k < na && o + 64 < sizeof(line); k++) {
            char val[96];
            if (fmt_attr(g_attr[idxs[k]], first + v, val, sizeof(val))) o += snprintf(line + o, sizeof(line) - o, " %s=(%s)", names[k], val);
        }
        cap("%s", line);
    }
}

static void draw_inner(GLenum mode, GLint first, GLsizei count) {
    REAL(void, (GLenum, GLint, GLsizei), glDrawArrays);
    REAL(void, (GLenum), glEnable);
    REAL(void, (GLenum), glDisable);
    if (S.prog != 3) {
        ++g_passDraw;
        if (g_skipIdx.n && in_list(g_skipIdx, g_passDraw)) return;      // hide this draw
    }
    if (g_cap == 1) {
        char st[300]; state_line(st, sizeof(st)); cap("DRAW #%u mode=%u first=%d count=%d  %s", g_passDraw, mode, first, count, st);
        if (g_passDraw == 1 || (S.prog == 12 && g_passDraw < 9)) {
            REAL(void, (GLenum, GLint*), glGetIntegerv);
            REAL(GLboolean, (GLenum), glIsEnabled);
            GLint sr = 0, dr = 0, sa = 0, da = 0, er = 0, df = 0, cm = 0, ff = 0;
            real_glGetIntegerv(0x80C9, &sr); real_glGetIntegerv(0x80C8, &dr); real_glGetIntegerv(0x80CB, &sa); real_glGetIntegerv(0x80CA, &da);
            real_glGetIntegerv(0x8009, &er); real_glGetIntegerv(0x0B74, &df); real_glGetIntegerv(0x0B45, &cm); real_glGetIntegerv(0x0B46, &ff);
            cap("  ACTUAL gl state: blend=%d rgb=0x%x/0x%x alpha=0x%x/0x%x eq=0x%x depthfunc=0x%x cull=%d mode=0x%x front=0x%x stencil=%d a2c=%d polyoff=%d",
                real_glIsEnabled(0xBE2), sr, dr, sa, da, er, df, real_glIsEnabled(0xB44), cm, ff, real_glIsEnabled(0xB90), real_glIsEnabled(0x809E), real_glIsEnabled(0x8037));
        }
        if (S.prog != 21 && S.prog != 3) dump_vertices(first, count);
    }
    if (S.prog != 3 && (g_skip.n || g_skipTex.n || g_noDepth.n || g_noDepthWrite.n || g_noBlend.n)) {
        if (in_list(g_skip, S.prog) || in_list(g_skipTex, S.tex[0])) return;            // do not draw
        REAL(void, (GLboolean), glDepthMask);
        bool offDepth = S.depth && in_list(g_noDepth, S.prog), offMask = S.dmask && in_list(g_noDepthWrite, S.prog);
        bool offBlend = S.blend && in_list(g_noBlend, S.prog);
        if (offDepth) real_glDisable(0xB71);
        if (offMask) real_glDepthMask(0);
        if (offBlend) real_glDisable(0xBE2);
        real_glDrawArrays(mode, first, count);
        if (offBlend) real_glEnable(0xBE2);
        if (offMask) real_glDepthMask(1);
        if (offDepth) real_glEnable(0xB71);
        return;
    }
    real_glDrawArrays(mode, first, count);
}
void glUniform1f(GLint l, GLfloat v) { REAL(void, (GLint, GLfloat), glUniform1f); cap("  uniform1f(loc %d)=%.3f", l, v); real_glUniform1f(l, v); }
void glUniform1i(GLint l, GLint v) { REAL(void, (GLint, GLint), glUniform1i); cap("  uniform1i(loc %d)=%d", l, v); real_glUniform1i(l, v); }
void glUniform2f(GLint l, GLfloat a, GLfloat b) { REAL(void, (GLint, GLfloat, GLfloat), glUniform2f); cap("  uniform2f(loc %d)=%.3f,%.3f", l, a, b); real_glUniform2f(l, a, b); }
void glTexParameterf(GLenum t, GLenum p, GLfloat v) {
    REAL(void, (GLenum, GLenum, GLfloat), glTexParameterf);
    if (g_texs < 400) __android_log_print(ANDROID_LOG_INFO, TAG, "TEXPARAM tex0=%u pname=0x%x value=0x%x", S.tex[S.active - 0x84C0 < 8 ? S.active - 0x84C0 : 0], p, (unsigned)v);
    real_glTexParameterf(t, p, v);
}
void glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt, GLenum type, const void* px) {
    REAL(void, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*), glTexImage2D);
    if (g_flipWatch && g_flipLogs < 300) { g_flipLogs++; __android_log_print(ANDROID_LOG_INFO, TAG, "FLIP t=%.1fms glTexImage2D tex=%u level=%d %dx%d", mono_s() * 1000.0, S.tex[S.active - 0x84C0 < 8 ? S.active - 0x84C0 : 0], level, w, h); }
    if (g_texs < 500) {
        g_texs++;
        __android_log_print(ANDROID_LOG_INFO, TAG, "TEXIMAGE tex=%u level=%d target=0x%x %dx%d internalformat=0x%x format=0x%x type=0x%x data=%s",
                            S.tex[S.active - 0x84C0 < 8 ? S.active - 0x84C0 : 0], level, target, w, h, ifmt, fmt, type, px ? "yes" : "none");
    }
    real_glTexImage2D(target, level, ifmt, w, h, border, fmt, type, px);
}
void glShaderSource(GLuint shader, GLsizei count, const GLchar* const* str, const GLint* len) {
    REAL(void, (GLuint, GLsizei, const GLchar* const*, const GLint*), glShaderSource);
    int id = ++g_shaders;
    for (GLsizei i = 0; i < count && id <= 40; i++) {
        const char* s = str[i]; size_t n = len && len[i] >= 0 ? (size_t)len[i] : strlen(s);
        __android_log_print(ANDROID_LOG_INFO, TAG, "SHADER #%d (gl id %u) part %d, %zu bytes:", id, shader, (int)i, n);
        for (size_t off = 0; off < n; ) {
            char line[700]; size_t k = 0;
            while (off < n && s[off] != '\n' && k < sizeof(line) - 1) line[k++] = s[off++];
            if (off < n && s[off] == '\n') off++;
            line[k] = 0;
            if (k) __android_log_print(ANDROID_LOG_INFO, TAG, "  | %s", line);
        }
    }
    real_glShaderSource(shader, count, str, len);
}

static const unsigned char* attr_ptr(const AttribRec& a, long v, size_t* elem) {
    size_t el = (size_t)a.size * type_bytes(a.type), stride = a.stride ? (size_t)a.stride : el;
    *elem = el;
    if (a.buf) {
        BufCopy* bc = NULL; for (int i = 0; i < g_nbufs; i++) if (g_bufs[i].id == a.buf) bc = &g_bufs[i];
        size_t off = (size_t)(uintptr_t)a.ptr + (size_t)v * stride;
        if (!bc || !bc->data || off + el > bc->size) return NULL;
        return bc->data + off;
    }
    if (!a.ptr) return NULL;
    return (const unsigned char*)a.ptr + (size_t)v * stride;
}
// flip watch: remember this draw's program, texture, vertex count and a hash of its vertex data
static void fw_record(GLint first, GLsizei count) {
    const int idx = (int)g_passDraw;                              // 0-based draw number inside this pass (game draws only)
    if (idx < 0 || idx >= 48) return;
    FwDraw& d = g_fwCur.d[idx];
    d.prog = S.prog; d.tex = S.tex[0]; d.count = (unsigned)count; d.vh = 2166136261u; d.p[0] = d.p[1] = d.p[2] = 0;
    if (idx == 0) g_fwCur.vx = S.vp[0];
    int na = 0, idxs[8];
    for (int i = 0; i < g_nanames && na < 8; i++) if (g_anames[i].prog == S.prog && g_anames[i].idx >= 0 && g_anames[i].idx < 8) idxs[na++] = g_anames[i].idx;
    for (long v = 0; v < count && v < 1000; v++) {
        for (int k = 0; k < na; k++) {
            size_t e = 0; const unsigned char* p = attr_ptr(g_attr[idxs[k]], first + v, &e);
            if (!p) continue;
            d.vh = fnv(d.vh, p, e);
            if (v == 0 && k == 0 && g_attr[idxs[k]].type == 0x1406 && g_attr[idxs[k]].size >= 3) memcpy(d.p, p, 12);
        }
    }
    if (idx + 1 > g_fwCur.n) g_fwCur.n = idx + 1;
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (g_flipWatch && S.prog != 3) fw_record(first, count);
    draw_inner(mode, first, count);
}
}  // extern "C"
