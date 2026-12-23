// Stage B: GVR -> OpenXR bridge for 32-bit Daydream apps on Meta Quest.
// Overrides the GVR C functions that matter for tracking, rendering and the controller.
// Everything else is forwarded to the real libgvr.so by assembly trampolines (qvr_tramp.c).
// If OpenXR is unavailable or the session isn't running, every override falls back to the real
// libgvr.so, so the app behaves exactly like Stage A (flat Cardboard-style window).
#include <jni.h>
#include <dlfcn.h>
#include <math.h>
#include "qcam.h"
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <android/log.h>
#include <sys/system_properties.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "QVR", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QVR", __VA_ARGS__)

// ---------------------------------------------------------------- GVR types (match gvr_types.h)
extern "C" {
typedef struct { int32_t width, height; } gvr_sizei;
typedef struct { float left, right, bottom, top; } gvr_rectf;
typedef struct { float m[4][4]; } gvr_mat4f;
typedef struct { float x, y; } gvr_vec2f;
typedef struct { float x, y, z; } gvr_vec3f;
typedef struct { float qx, qy, qz, qw; } gvr_quatf;
typedef struct { int64_t monotonic_system_time_nanos; } gvr_clock_time_point;
}

static void* g_lib = NULL;
static void* real_sym(const char* name) {
    #ifdef QVR_GENERIC
    if (!g_lib) g_lib = dlopen("libgv0.so", RTLD_NOW);       // we ARE libgvr.so; Google's original is renamed libgv0.so
#else
    if (!g_lib) g_lib = dlopen("libgvr.so", RTLD_NOW);
#endif
    void* p = g_lib ? dlsym(g_lib, name) : NULL;
    if (!p) LOGE("missing real symbol %s", name);
    return p;
}
#define REAL(ret, args, name) static ret (*real_##name)args = NULL; if (!real_##name) real_##name = (ret (*)args)real_sym(#name)

// ---------------------------------------------------------------- state
struct XrApp {
    bool tried, ok, running, frameActive, shouldRender, viewsValid;
    int failures; double nextTry;
    XrInstance instance; XrSystemId sys; XrSession session; XrSpace local, view;
    XrSessionState state;
    int32_t eyeW, eyeH; int64_t fmt;
    bool srgbWrite, linearize;
    GLint locLin;
    XrSwapchain sc[2]; XrSwapchainImageOpenGLESKHR img[2][8]; uint32_t imgCount[2];
    XrView views[2]; XrPosef head; XrFrameState fs;
    GLuint prog, fbo; GLint locRect, locTex;
    XrActionSet aset; XrAction aAim, aTrig, aSqueeze, aStick, aStickClick, aPrimary, aSecondary;
    XrPath hand[2]; XrSpace aimSpace[2];
    bool ctrlTracked[2], ctrlHasPos[2]; XrPosef aimPose[2]; float trig[2], squeeze[2], stick[2][2];
    bool stickClick[2], prim[2], sec[2];
    struct VFinger { bool down; int age; float px, py, tx, ty; } vf[2];   // virtual touchpad finger (stick units, -1..1)
    int primary;      // which hand drives the GVR controller, -1 = none
    XrPosef lastAim; bool haveLastAim;
    JavaVM* vm;
    uint32_t frameNo;
    bool handExt, aimExt, isHand[2];                  // hand tracking available / this hand's pose comes from hand tracking
    XrHandTrackerEXT tracker[2]; PFN_xrLocateHandJointsEXT locateHands;
};
static XrApp X;

static gvr_rectf g_uv[2] = {{0, 0.5f, 0, 1}, {0.5f, 1, 0, 1}};   // per-eye uv rect in the game's buffer
static const void* g_vpPtr[8]; static int g_vpEye[8]; static int g_vpCount = 0;

// ---- live settings (adb shell setprop debug.qvr.pos 0.5 / debug.qvr.scale 0.8)
static float g_posScale = 1.0f;       // 1 = full 6DoF, 0 = rotation only (original game behaviour)
static float g_renderScale = 1.0f;    // 1 = one game pixel per headset pixel
static float read_prop(const char* name, float def) {
    char v[PROP_VALUE_MAX]; v[0] = 0;
    if (__system_property_get(name, v) > 0 && v[0]) { float f = (float)atof(v); if (f >= 0.0f && f <= 4.0f) return f; }
    return def;
}
// in-game controller position (see place_controller): debug.qvr.hand 0/1, handscale, handx/handy/handz (metres)
static float g_hand = 1.0f, g_handScale = 1.0f, g_handOff[3] = {0, 0, 0};
// degrees the controller is turned to the LEFT about its own up axis (debug.qvr.handyaw, negative = right)
static float g_pad = 1.0f, g_padSize = 0.045f, g_padTouch = 0.005f, g_padX = 1.6f, g_padStill = 0.004f;   // g_padX: extra left/right gain; g_padStill: wobble ignored (m)   // palm touchpad: on/off, metres from centre to edge, touch gap
static float g_bareYaw = 0.0f, g_barePitch = -15.0f, g_bareX = -0.05f;   // hx: metres to the viewer's right
//   // same idea for a bare hand (debug.qvr.hyaw / hpitch)
static float g_handYaw = 6.0f, g_handPitch = 15.0f;   // pitch: degrees tilted UP (debug.qvr.handpitch)
static float read_degrees(const char* name, float def) {
    char v[PROP_VALUE_MAX]; v[0] = 0;
    if (__system_property_get(name, v) > 0 && v[0]) { float f = (float)atof(v); if (f >= -180.0f && f <= 180.0f) return f; }
    return def;
}
static float read_signed(const char* name, float def) {
    char v[PROP_VALUE_MAX]; v[0] = 0;
    if (__system_property_get(name, v) > 0 && v[0]) { float f = (float)atof(v); if (f >= -20.0f && f <= 20.0f) return f; }
    return def;
}
static void refresh_props() {
    g_pad = read_signed("debug.qvr.pad", 1.0f); g_padSize = read_signed("debug.qvr.padsize", 0.045f); g_padTouch = read_signed("debug.qvr.padtouch", 0.005f); g_padX = read_signed("debug.qvr.padx", 1.6f); g_padStill = read_signed("debug.qvr.padstill", 0.004f);
    if (g_padSize < 0.01f) g_padSize = 0.045f;
    g_bareX = read_signed("debug.qvr.hx", -0.05f); g_bareYaw = read_degrees("debug.qvr.hyaw", 0.0f); g_barePitch = read_degrees("debug.qvr.hpitch", -15.0f);
    #ifdef QVR_GENERIC
    g_handYaw = read_degrees("debug.qvr.handyaw", 0.0f); g_handPitch = read_degrees("debug.qvr.handpitch", 0.0f);
#else
    g_handYaw = read_degrees("debug.qvr.handyaw", 6.0f); g_handPitch = read_degrees("debug.qvr.handpitch", 15.0f);
#endif
    g_hand = read_signed("debug.qvr.hand", 1.0f); g_handScale = read_signed("debug.qvr.handscale", 1.0f);
    g_handOff[0] = read_signed("debug.qvr.handx", 0); g_handOff[1] = read_signed("debug.qvr.handy", 0); g_handOff[2] = read_signed("debug.qvr.handz", 0);
    float p = read_prop("debug.qvr.pos", 1.0f);
    if (p != g_posScale) LOGI("debug.qvr.pos = %.2f", p);
    g_posScale = p;
}

static double now_s() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

static bool xr_ok(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    char buf[XR_MAX_RESULT_STRING_SIZE]; buf[0] = 0;
    if (X.instance) xrResultToString(X.instance, r, buf);
    LOGE("%s failed: %d %s", what, (int)r, buf);
    return false;
}

// ---------------------------------------------------------------- math (row-major, column vectors)
static void quat_to_mat(const XrQuaternionf& q, float m[4][4]) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    float xx = x * x, yy = y * y, zz = z * z, xy = x * y, xz = x * z, yz = y * z, wx = w * x, wy = w * y, wz = w * z;
    m[0][0] = 1 - 2 * (yy + zz); m[0][1] = 2 * (xy - wz);     m[0][2] = 2 * (xz + wy);
    m[1][0] = 2 * (xy + wz);     m[1][1] = 1 - 2 * (xx + zz); m[1][2] = 2 * (yz - wx);
    m[2][0] = 2 * (xz - wy);     m[2][1] = 2 * (yz + wx);     m[2][2] = 1 - 2 * (xx + yy);
    m[3][0] = m[3][1] = m[3][2] = 0; m[3][3] = 1;
    m[0][3] = m[1][3] = m[2][3] = 0;
}
static void pose_to_mat(const XrPosef& p, float m[4][4]) {
    quat_to_mat(p.orientation, m);
    m[0][3] = p.position.x; m[1][3] = p.position.y; m[2][3] = p.position.z;
}
static void rigid_inverse(const float a[4][4], float o[4][4]) {
    for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) o[r][c] = a[c][r];
    for (int r = 0; r < 3; r++) o[r][3] = -(o[r][0] * a[0][3] + o[r][1] * a[1][3] + o[r][2] * a[2][3]);
    o[3][0] = o[3][1] = o[3][2] = 0; o[3][3] = 1;
}
static void mat_mul(const float a[4][4], const float b[4][4], float o[4][4]) {
    float t[4][4];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
        float s = 0; for (int k = 0; k < 4; k++) s += a[r][k] * b[k][c]; t[r][c] = s;
    }
    memcpy(o, t, sizeof(t));
}
static XrPosef identity_pose() { XrPosef p; memset(&p, 0, sizeof(p)); p.orientation.w = 1; return p; }

// ---------------------------------------------------------------- JNI helpers
static JNIEnv* get_env() {
    if (!X.vm) {
        typedef jint (*GetVMs)(JavaVM**, jsize, jsize*);
        GetVMs f = (GetVMs)dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
        if (!f) { void* h = dlopen("libnativehelper.so", RTLD_NOW); if (h) f = (GetVMs)dlsym(h, "JNI_GetCreatedJavaVMs"); }
        if (!f) { void* h = dlopen("libart.so", RTLD_NOW); if (h) f = (GetVMs)dlsym(h, "JNI_GetCreatedJavaVMs"); }
        jsize n = 0; JavaVM* vm = NULL;
        if (f && f(&vm, 1, &n) == JNI_OK && n > 0) X.vm = vm;
    }
    if (!X.vm) return NULL;
    JNIEnv* env = NULL;
    if (X.vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK) return env;
    if (X.vm->AttachCurrentThread(&env, NULL) == JNI_OK) return env;
    return NULL;
}
static void find_context(JNIEnv* env, jobject* outApp, jobject* outAct) {
    *outApp = NULL; *outAct = NULL;
    jclass at = env->FindClass("android/app/ActivityThread");
    if (!at) { env->ExceptionClear(); return; }
    jmethodID capp = env->GetStaticMethodID(at, "currentApplication", "()Landroid/app/Application;");
    if (capp) { jobject a = env->CallStaticObjectMethod(at, capp); if (a) *outApp = env->NewGlobalRef(a); }
    env->ExceptionClear();
    jmethodID cur = env->GetStaticMethodID(at, "currentActivityThread", "()Landroid/app/ActivityThread;");
    env->ExceptionClear();
    jobject thread = cur ? env->CallStaticObjectMethod(at, cur) : NULL;
    env->ExceptionClear();
    if (!thread) return;
    jfieldID fa = env->GetFieldID(at, "mActivities", "Landroid/util/ArrayMap;");
    env->ExceptionClear();
    if (!fa) return;
    jobject map = env->GetObjectField(thread, fa);
    if (!map) return;
    jclass cm = env->FindClass("android/util/ArrayMap");
    jclass cr = env->FindClass("android/app/ActivityThread$ActivityClientRecord");
    env->ExceptionClear();
    if (!cm || !cr) return;
    jmethodID msize = env->GetMethodID(cm, "size", "()I");
    jmethodID mvalue = env->GetMethodID(cm, "valueAt", "(I)Ljava/lang/Object;");
    jfieldID fact = env->GetFieldID(cr, "activity", "Landroid/app/Activity;");
    env->ExceptionClear();
    if (!msize || !mvalue || !fact) return;
    jint n = env->CallIntMethod(map, msize);
    for (jint i = 0; i < n; i++) {
        jobject rec = env->CallObjectMethod(map, mvalue, i);
        if (!rec) continue;
        jobject act = env->GetObjectField(rec, fact);
        if (act) { *outAct = env->NewGlobalRef(act); return; }
    }
    env->ExceptionClear();
}

// ---------------------------------------------------------------- GL helpers
static GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL); glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[512]; glGetShaderInfoLog(s, sizeof(log), NULL, log); LOGE("shader error: %s", log); }
    return s;
}
static bool gl_init() {
    const char* vs = "attribute vec2 p; uniform vec4 rect; varying vec2 uv;"
                     "void main(){ gl_Position = vec4(p,0.0,1.0); uv = mix(rect.xy, rect.zw, p*0.5+0.5); }";
    const char* fs = "precision highp float; varying vec2 uv; uniform sampler2D tex; uniform float lin;"
                     "void main(){ vec3 c = texture2D(tex, uv).rgb;"
                     " if (lin > 0.5) { vec3 lo = c / 12.92; vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4)); c = mix(hi, lo, step(c, vec3(0.04045))); }"
                     " gl_FragColor = vec4(c, 1.0); }";
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    X.prog = glCreateProgram();
    glAttachShader(X.prog, v); glAttachShader(X.prog, f);
    glBindAttribLocation(X.prog, 0, "p");
    glLinkProgram(X.prog);
    GLint ok = 0; glGetProgramiv(X.prog, GL_LINK_STATUS, &ok);
    if (!ok) { char log[512]; glGetProgramInfoLog(X.prog, sizeof(log), NULL, log); LOGE("link error: %s", log); return false; }
    X.locRect = glGetUniformLocation(X.prog, "rect");
    X.locTex = glGetUniformLocation(X.prog, "tex");
    X.locLin = glGetUniformLocation(X.prog, "lin");
    glGenFramebuffers(1, &X.fbo);
    return X.fbo != 0;
}

struct GlSave {
    GLint prog, arrayBuf, elemBuf, activeTex, tex2d, fbo, vp[4];
    GLboolean scissor, depth, blend, cull, stencil, dither, mask[4];
    GLboolean fbsrgb;
    GLint attr0, a0buf, a0size, a0type, a0norm, a0stride; GLvoid* a0ptr;
};
static void gl_save(GlSave& s) {
    glGetIntegerv(GL_CURRENT_PROGRAM, &s.prog);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &s.arrayBuf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &s.elemBuf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &s.activeTex);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.tex2d);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &s.fbo);
    glGetIntegerv(GL_VIEWPORT, s.vp);
    s.scissor = glIsEnabled(GL_SCISSOR_TEST); s.depth = glIsEnabled(GL_DEPTH_TEST);
    s.blend = glIsEnabled(GL_BLEND); s.cull = glIsEnabled(GL_CULL_FACE);
    s.stencil = glIsEnabled(GL_STENCIL_TEST); s.dither = glIsEnabled(GL_DITHER);
    glGetBooleanv(GL_COLOR_WRITEMASK, s.mask);
    s.fbsrgb = X.srgbWrite ? glIsEnabled(0x8DB9) : GL_FALSE;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &s.attr0);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &s.a0buf);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &s.a0size);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &s.a0type);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &s.a0norm);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &s.a0stride);
    s.a0ptr = NULL; glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &s.a0ptr);
}
static void set_cap(GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); }
static void gl_restore(const GlSave& s) {
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, s.tex2d);
    glActiveTexture(s.activeTex);
    if (s.a0buf != 0 || s.a0ptr != NULL) {          // put attribute 0's pointer back exactly as the game left it
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)s.a0buf);
        glVertexAttribPointer(0, s.a0size, (GLenum)s.a0type, (GLboolean)s.a0norm, s.a0stride, s.a0ptr);
    }
    glBindBuffer(GL_ARRAY_BUFFER, s.arrayBuf); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s.elemBuf);
    glUseProgram(s.prog);
    glBindFramebuffer(GL_FRAMEBUFFER, s.fbo);
    glViewport(s.vp[0], s.vp[1], s.vp[2], s.vp[3]);
    set_cap(GL_SCISSOR_TEST, s.scissor); set_cap(GL_DEPTH_TEST, s.depth); set_cap(GL_BLEND, s.blend);
    set_cap(GL_CULL_FACE, s.cull); set_cap(GL_STENCIL_TEST, s.stencil); set_cap(GL_DITHER, s.dither);
    glColorMask(s.mask[0], s.mask[1], s.mask[2], s.mask[3]);
    if (X.srgbWrite) set_cap(0x8DB9, s.fbsrgb);
    if (s.attr0) glEnableVertexAttribArray(0); else glDisableVertexAttribArray(0);
}

// ---------------------------------------------------------------- OpenXR input
static XrPath path(const char* s) { XrPath p = XR_NULL_PATH; xrStringToPath(X.instance, s, &p); return p; }
static XrAction make_action(const char* name, XrActionType type) {
    XrActionCreateInfo ci = {XR_TYPE_ACTION_CREATE_INFO};
    ci.actionType = type;
    strncpy(ci.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
    strncpy(ci.localizedActionName, name, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
    ci.countSubactionPaths = 2; ci.subactionPaths = X.hand;
    XrAction a = XR_NULL_HANDLE;
    xr_ok(xrCreateAction(X.aset, &ci, &a), name);
    return a;
}
static bool input_init() {
    X.hand[0] = path("/user/hand/left"); X.hand[1] = path("/user/hand/right");
    XrActionSetCreateInfo si = {XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(si.actionSetName, "gameplay"); strcpy(si.localizedActionSetName, "Gameplay");
    if (!xr_ok(xrCreateActionSet(X.instance, &si, &X.aset), "xrCreateActionSet")) return false;
    X.aAim = make_action("aim", XR_ACTION_TYPE_POSE_INPUT);
    X.aTrig = make_action("trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    X.aSqueeze = make_action("squeeze", XR_ACTION_TYPE_FLOAT_INPUT);
    X.aStick = make_action("stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    X.aStickClick = make_action("stickclick", XR_ACTION_TYPE_BOOLEAN_INPUT);
    X.aPrimary = make_action("primary", XR_ACTION_TYPE_BOOLEAN_INPUT);
    X.aSecondary = make_action("secondary", XR_ACTION_TYPE_BOOLEAN_INPUT);

    XrActionSuggestedBinding b[16]; int n = 0;
    #define BIND(act, str) do { b[n].action = act; b[n].binding = path(str); n++; } while (0)
    BIND(X.aAim, "/user/hand/left/input/aim/pose");        BIND(X.aAim, "/user/hand/right/input/aim/pose");
    BIND(X.aTrig, "/user/hand/left/input/trigger/value");  BIND(X.aTrig, "/user/hand/right/input/trigger/value");
    BIND(X.aSqueeze, "/user/hand/left/input/squeeze/value"); BIND(X.aSqueeze, "/user/hand/right/input/squeeze/value");
    BIND(X.aStick, "/user/hand/left/input/thumbstick");    BIND(X.aStick, "/user/hand/right/input/thumbstick");
    BIND(X.aStickClick, "/user/hand/left/input/thumbstick/click"); BIND(X.aStickClick, "/user/hand/right/input/thumbstick/click");
    BIND(X.aPrimary, "/user/hand/left/input/x/click");     BIND(X.aPrimary, "/user/hand/right/input/a/click");
    BIND(X.aSecondary, "/user/hand/left/input/y/click");   BIND(X.aSecondary, "/user/hand/right/input/b/click");
    XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    sb.countSuggestedBindings = n; sb.suggestedBindings = b;
    xr_ok(xrSuggestInteractionProfileBindings(X.instance, &sb), "xrSuggestInteractionProfileBindings");

    for (int h = 0; h < 2; h++) {
        XrActionSpaceCreateInfo asi = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
        asi.action = X.aAim; asi.subactionPath = X.hand[h]; asi.poseInActionSpace = identity_pose();
        xr_ok(xrCreateActionSpace(X.session, &asi, &X.aimSpace[h]), "xrCreateActionSpace");
    }
    XrSessionActionSetsAttachInfo ai = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 1; ai.actionSets = &X.aset;
    return xr_ok(xrAttachSessionActionSets(X.session, &ai), "xrAttachSessionActionSets");
}
// Daydream's touchpad is a finger that lands, drags and lifts; the game detects swipes from how the position moves.
// A thumbstick can't be reported as an absolute position (a flick jumps in one frame, and the spring-back looks like a
// swipe the other way), so we simulate a finger: it lands at the centre, slides toward where the stick is pushed, and
// lifts without ever reporting the spring-back.
static void vf_step(int h) {
    XrApp::VFinger& f = X.vf[h];
    float sx = X.stick[h][0], sy = X.stick[h][1];
    float mag = sqrtf(sx * sx + sy * sy);
    if (!f.down) {
        if (mag > 0.55f) { f.down = true; f.age = 0; f.px = f.py = 0; f.tx = sx; f.ty = sy; }
        return;
    }
    f.age++;
    if (mag > 0.25f) { float k = mag > 1.0f ? 1.0f / mag : 1.0f; f.tx = sx * k; f.ty = sy * k; }   // follow the stick while held
    else if (f.age >= 6) { f.down = false; return; }                                              // lift (>= 6 frames so a flick registers)
    const float step = 0.3f;
    float dx = f.tx - f.px, dy = f.ty - f.py;
    f.px += dx > step ? step : (dx < -step ? -step : dx);
    f.py += dy > step ? step : (dy < -step ? -step : dy);
}

// ---- hand tracking. Right hand = the Daydream controller: position of the palm, rotation of the wrist (-Z runs toward the
// fingers, like a controller's forward). Right index pinch = touchpad click, left index pinch = app button.
static double hand_now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static XrPosef blend_pose(const XrPosef& a, const XrPosef& b, float k) {             // k = 0: a, k = 1: b
    XrPosef r;
    r.position.x = a.position.x + (b.position.x - a.position.x) * k;
    r.position.y = a.position.y + (b.position.y - a.position.y) * k;
    r.position.z = a.position.z + (b.position.z - a.position.z) * k;
    const XrQuaternionf p = a.orientation, o = b.orientation;
    const float s = p.x * o.x + p.y * o.y + p.z * o.z + p.w * o.w < 0 ? -1.0f : 1.0f;
    XrQuaternionf m = {p.x + (s * o.x - p.x) * k, p.y + (s * o.y - p.y) * k, p.z + (s * o.z - p.z) * k, p.w + (s * o.w - p.w) * k};
    const float n = sqrtf(m.x * m.x + m.y * m.y + m.z * m.z + m.w * m.w);
    if (n > 1e-6f) { m.x /= n; m.y /= n; m.z /= n; m.w /= n; } else m = o;
    r.orientation = m;
    return r;
}
// Light smoothing only, against the shaking of a bare hand (nothing is held back when pinching).
static XrPosef steady_right_hand(const XrPosef& raw) {
    static XrPosef out; static double lastSeen = 0;
    const double t = hand_now();
    out = t - lastSeen > 0.3 ? raw : blend_pose(out, raw, 0.5f);
    lastSeen = t;
    return out;
}
// ---- palm touchpad: right palm turned up = touchpad mode (the controller stays where it was); the left index fingertip on that palm
// is the finger on the Daydream pad. Pad directions are the viewer's right / forward laid onto the palm, however the hand is turned.
static XrVector3f quat_rotate(const XrQuaternionf& r, float x, float y, float z) {
    const float tx = 2.0f * (r.y * z - r.z * y), ty = 2.0f * (r.z * x - r.x * z), tz = 2.0f * (r.x * y - r.y * x);
    XrVector3f v = {x + r.w * tx + (r.y * tz - r.z * ty), y + r.w * ty + (r.z * tx - r.x * tz), z + r.w * tz + (r.x * ty - r.y * tx)};
    return v;
}
static float dot3(const XrVector3f& a, const XrVector3f& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static void hands_sync() {
    X.isHand[0] = X.isHand[1] = false;
    if (!X.handExt || !X.locateHands) return;
    bool pinch[2] = {false, false};
    XrPosef right, palm; float palmRadius = 0, tipRadius = 0; XrVector3f tip = {0, 0, 0}; bool haveTip = false;
    for (int h = 0; h < 2; h++) {
        if (!X.tracker[h]) continue;
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
        XrHandTrackingAimStateFB aim = {XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
        XrHandJointLocationsEXT locs = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        locs.next = X.aimExt ? &aim : NULL; locs.jointCount = XR_HAND_JOINT_COUNT_EXT; locs.jointLocations = joints;
        XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        li.baseSpace = X.local; li.time = X.fs.predictedDisplayTime;
        if (XR_FAILED(X.locateHands(X.tracker[h], &li, &locs)) || !locs.isActive) continue;
        const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if ((joints[XR_HAND_JOINT_PALM_EXT].locationFlags & need) != need || (joints[XR_HAND_JOINT_WRIST_EXT].locationFlags & need) != need) continue;
        X.isHand[h] = true;
        const bool systemGesture = (aim.status & XR_HAND_TRACKING_AIM_SYSTEM_GESTURE_BIT_FB) != 0;   // Quest's own menu gesture
        pinch[h] = !systemGesture && (aim.status & (XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB | (h == 0 ? XR_HAND_TRACKING_AIM_MENU_PRESSED_BIT_FB : 0))) != 0;
        if (h == 1) {
            palm = joints[XR_HAND_JOINT_PALM_EXT].pose; palmRadius = joints[XR_HAND_JOINT_PALM_EXT].radius;
            right.position = palm.position; right.orientation = joints[XR_HAND_JOINT_WRIST_EXT].pose.orientation;
        } else if ((joints[XR_HAND_JOINT_INDEX_TIP_EXT].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0) {
            tip = joints[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position; tipRadius = joints[XR_HAND_JOINT_INDEX_TIP_EXT].radius; haveTip = true;
        }
    }

    // head axes (used to place the controller and to orient the pad)
    const XrVector3f headRight = quat_rotate(X.head.orientation, 1, 0, 0);
    if (X.isHand[1]) {
        const float len = sqrtf(headRight.x * headRight.x + headRight.z * headRight.z);
        if (len > 0.1f) { right.position.x += headRight.x / len * g_bareX; right.position.z += headRight.z / len * g_bareX; }
    }

    static bool padMode = false; static XrPosef shown, padPalm; static float padRadius = 0; static double seenAt = 0;
    const double t = hand_now();
    if (X.isHand[1]) {
        const float up = -quat_rotate(palm.orientation, 0, 1, 0).y;           // +1: palm faces the ceiling (joint +Y = back of hand)
        if (!padMode && up > 0.75f && g_pad > 0.5f) {
            padMode = true;
            LOGI("hand tracking: touchpad mode on");
        } else if (padMode && (up < 0.55f || g_pad <= 0.5f)) { padMode = false; LOGI("hand tracking: touchpad mode off"); }
        padPalm = palm; padRadius = palmRadius; seenAt = t;
    } else if (padMode && t - seenAt > 0.4) { padMode = false; LOGI("hand tracking: touchpad mode off (right hand lost)"); }

    // The controller is held still only while the left index finger is near the upturned palm; otherwise it keeps tracking.
    static bool hold = false; static XrPosef past[8]; static int pastN = 0;
    bool near = false;
    if (padMode && haveTip) {
        const XrVector3f n = quat_rotate(padPalm.orientation, 0, -1, 0);
        const XrVector3f d = {tip.x - padPalm.position.x, tip.y - padPalm.position.y, tip.z - padPalm.position.z};
        const float height = dot3(d, n), side = sqrtf(fmaxf(0.0f, dot3(d, d) - height * height));
        near = height > -0.03f && height < (hold ? 0.09f : 0.07f) && side < (hold ? 0.11f : 0.09f);
    }
    if (near && !hold && pastN > 0) shown = past[pastN >= 8 ? pastN % 8 : 0];   // about 0.1 s back, before the left hand got in the way
    hold = near;

    // The pad surface is the right palm in touchpad mode (controller held while the finger is there), otherwise the BACK of the right hand.
    static bool touching = false, wasPadMode = false; static float su = 0, sv = 0; static double contactAt = 0; static int jumps = 0;
    if (wasPadMode != padMode) { touching = false; wasPadMode = padMode; }
    const bool surface = padMode || X.isHand[1];       // pad mode also bridges short moments where the left hand hides the right one
    bool contact = false;
    if (surface && haveTip && g_pad > 0.5f) {
        const XrPosef& sp = padMode ? padPalm : palm;
        const XrVector3f n = quat_rotate(sp.orientation, 0, padMode ? -1.0f : 1.0f, 0);   // out of the palm / out of the back of the hand
        const XrVector3f d = {tip.x - sp.position.x, tip.y - sp.position.y, tip.z - sp.position.z};
        const float gap = dot3(d, n) - (padMode ? padRadius : palmRadius) - tipRadius;
        const float k = dot3(headRight, n);
        XrVector3f r = {headRight.x - n.x * k, headRight.y - n.y * k, headRight.z - n.z * k};
        const float len = sqrtf(dot3(r, r));
        if (len > 0.1f) {
            r.x /= len; r.y /= len; r.z /= len;
            const XrVector3f f = {n.y * r.z - n.z * r.y, n.z * r.x - n.x * r.z, n.x * r.y - n.y * r.x};     // forward on the pad
            const float u = dot3(d, r), v = dot3(d, f);
            const float reach = touching ? 0.09f : 0.065f;
            contact = gap < (touching ? g_padTouch + 0.015f : g_padTouch) && gap > -0.05f && fabsf(u) < reach && fabsf(v) < reach;
            if (contact) {
                contactAt = t;
                const float du = u - su, dv = v - sv, m = sqrtf(du * du + dv * dv);
                if (!touching) { su = u; sv = v; jumps = 0; }
                else if (m > 0.03f && jumps < 2) jumps++;                // a sudden leap is a tracking glitch unless it stays
                else {
                    jumps = 0;
                    if (m > g_padStill) { const float a = (m - g_padStill) / m; su += du * a; sv += dv * a; }   // ignore wobble
                }
            }
        }
    }
    const bool now = contact || (touching && surface && t - contactAt < 0.1);      // a flicker of lost contact is not a lift
    if (now) {
        float px = su * g_padX / g_padSize, py = sv / g_padSize;
        const float m = sqrtf(px * px + py * py);
        if (m > 1.0f) { px /= m; py /= m; }
        X.vf[1].px = px; X.vf[1].py = py;
    }
    if (now != touching) LOGI("hand tracking: pad %s %s (%.2f %.2f)", padMode ? "palm" : "back", now ? "touch" : "lift", X.vf[1].px, X.vf[1].py);
    touching = now;
    // fingers sliding on the hand must not click or press the app button
    if (hold) pinch[0] = pinch[1] = false;
    else if (X.isHand[1] && haveTip) {
        const XrVector3f d = {tip.x - palm.position.x, tip.y - palm.position.y, tip.z - palm.position.z};
        if (dot3(d, d) < 0.08f * 0.08f) pinch[0] = false;
    }

    if (!X.isHand[0] && !X.isHand[1] && !padMode) return;
    if (X.isHand[1] || padMode) {
        const bool seen = X.isHand[1];
        X.primary = 1; X.isHand[1] = X.ctrlTracked[1] = X.ctrlHasPos[1] = true;
        if (!hold && seen) { shown = steady_right_hand(right); past[pastN % 8] = shown; pastN++; }
        X.aimPose[1] = shown; X.lastAim = shown; X.haveLastAim = true;
        X.trig[1] = pinch[1] ? 1.0f : 0.0f; X.stickClick[1] = X.prim[1] = false; X.squeeze[1] = 0; X.stick[1][0] = X.stick[1][1] = 0;
        X.vf[1].down = touching;
    }
    if (X.isHand[0] && X.primary >= 0) X.sec[X.primary] = pinch[0] || (!X.isHand[1] && X.sec[X.primary]);   // left pinch = app button
    static int lastHands = -1;
    const int which = (X.isHand[0] ? 1 : 0) | (X.isHand[1] ? 2 : 0);
    if (which != lastHands) { LOGI("hand tracking: left %d right %d", X.isHand[0] ? 1 : 0, X.isHand[1] ? 1 : 0); lastHands = which; }
    static bool was[2] = {false, false};
    for (int h = 0; h < 2; h++) { if (pinch[h] != was[h]) LOGI("hand tracking: %s pinch %s", h ? "right" : "left", pinch[h] ? "start" : "end"); was[h] = pinch[h]; }
}

static void input_sync() {
    if (!X.aset) return;
    XrActiveActionSet as = {X.aset, XR_NULL_PATH};
    XrActionsSyncInfo si = {XR_TYPE_ACTIONS_SYNC_INFO}; si.countActiveActionSets = 1; si.activeActionSets = &as;
    XrResult sr = xrSyncActions(X.session, &si);
    static XrResult lastSr = (XrResult)12345;
    if (sr != lastSr) { LOGI("controller: xrSyncActions result %d (session state %d, frame %u)", (int)sr, (int)X.state, X.frameNo); lastSr = sr; }
    if (XR_FAILED(sr)) return;
    X.primary = -1;
    for (int h = 1; h >= 0; h--) {                 // prefer the right hand
        XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO}; gi.subactionPath = X.hand[h];
        gi.action = X.aAim;
        XrActionStatePose ps = {XR_TYPE_ACTION_STATE_POSE};
        xrGetActionStatePose(X.session, &gi, &ps);
        X.ctrlTracked[h] = false;
        if (ps.isActive) {
            XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
            if (XR_SUCCEEDED(xrLocateSpace(X.aimSpace[h], X.local, X.fs.predictedDisplayTime, &loc)) &&
                (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                X.aimPose[h] = loc.pose; X.ctrlTracked[h] = true;
                X.ctrlHasPos[h] = (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
                if (X.primary < 0) { X.primary = h; X.lastAim = loc.pose; X.haveLastAim = true; }
            }
        }
        XrActionStateFloat fs = {XR_TYPE_ACTION_STATE_FLOAT};
        gi.action = X.aTrig; xrGetActionStateFloat(X.session, &gi, &fs); X.trig[h] = fs.isActive ? fs.currentState : 0;
        gi.action = X.aSqueeze; xrGetActionStateFloat(X.session, &gi, &fs); X.squeeze[h] = fs.isActive ? fs.currentState : 0;
        XrActionStateVector2f vs = {XR_TYPE_ACTION_STATE_VECTOR2F};
        gi.action = X.aStick; xrGetActionStateVector2f(X.session, &gi, &vs);
        X.stick[h][0] = vs.isActive ? vs.currentState.x : 0; X.stick[h][1] = vs.isActive ? vs.currentState.y : 0;
        vf_step(h);
        XrActionStateBoolean bs = {XR_TYPE_ACTION_STATE_BOOLEAN};
        gi.action = X.aStickClick; xrGetActionStateBoolean(X.session, &gi, &bs); X.stickClick[h] = bs.isActive && bs.currentState;
        gi.action = X.aPrimary; xrGetActionStateBoolean(X.session, &gi, &bs); X.prim[h] = bs.isActive && bs.currentState;
        gi.action = X.aSecondary; xrGetActionStateBoolean(X.session, &gi, &bs); X.sec[h] = bs.isActive && bs.currentState;
    }
    hands_sync();                                  // a tracked bare hand takes over from that side's controller
    static int lastPrimary = -2;
    if (X.primary != lastPrimary) {
        LOGI("controller: tracked hand %d -> %d (session state %d, frame %u)", lastPrimary, X.primary, (int)X.state, X.frameNo);
        lastPrimary = X.primary;
    }
    if (X.primary < 0 && X.frameNo % 300 == 0) {
        for (int h = 0; h < 2; h++) {
            XrInteractionProfileState ips = {XR_TYPE_INTERACTION_PROFILE_STATE};
            char buf[XR_MAX_PATH_LENGTH]; buf[0] = 0; uint32_t n = 0;
            if (XR_SUCCEEDED(xrGetCurrentInteractionProfile(X.session, X.hand[h], &ips)) && ips.interactionProfile != XR_NULL_PATH)
                xrPathToString(X.instance, ips.interactionProfile, sizeof(buf), &n, buf);
            LOGI("controller: no tracked hand; hand %d interaction profile: %s (session state %d)", h, buf[0] ? buf : "(none)", (int)X.state);
        }
    }
}

// ---------------------------------------------------------------- OpenXR bring-up
static void xr_teardown() {
    for (int e = 0; e < 2; e++) if (X.sc[e]) { xrDestroySwapchain(X.sc[e]); X.sc[e] = XR_NULL_HANDLE; }
    for (int h = 0; h < 2; h++) if (X.aimSpace[h]) { xrDestroySpace(X.aimSpace[h]); X.aimSpace[h] = XR_NULL_HANDLE; }
    if (X.view) { xrDestroySpace(X.view); X.view = XR_NULL_HANDLE; }
    if (X.local) { xrDestroySpace(X.local); X.local = XR_NULL_HANDLE; }
    if (X.aset) { xrDestroyActionSet(X.aset); X.aset = XR_NULL_HANDLE; }
    if (X.session) { xrDestroySession(X.session); X.session = XR_NULL_HANDLE; }    // destroys the hand trackers too
    X.tracker[0] = X.tracker[1] = XR_NULL_HANDLE;
    if (X.instance) { xrDestroyInstance(X.instance); X.instance = XR_NULL_HANDLE; }
    X.running = false; X.frameActive = false; X.ok = false;
    LOGI("OpenXR torn down after failed attempt");
}

static bool xr_create() {
    JNIEnv* env = get_env();
    if (!env) { LOGE("no JNIEnv / JavaVM"); return false; }
    jobject app = NULL, act = NULL;
    find_context(env, &app, &act);
    LOGI("android context: application=%p activity=%p", app, act);
    if (!app && !act) return false;

    PFN_xrInitializeLoaderKHR initLoader = NULL;
    if (!xr_ok(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction*)&initLoader), "get xrInitializeLoaderKHR") || !initLoader) return false;
    XrLoaderInitInfoAndroidKHR li = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    li.applicationVM = X.vm; li.applicationContext = app ? app : act;
    if (!xr_ok(initLoader((const XrLoaderInitInfoBaseHeaderKHR*)&li), "xrInitializeLoaderKHR")) return false;

    const char* exts[4] = {"XR_KHR_android_create_instance", "XR_KHR_opengl_es_enable"};
    uint32_t nExt = 2;
    X.handExt = X.aimExt = false;
    {
        uint32_t n = 0; xrEnumerateInstanceExtensionProperties(NULL, 0, &n, NULL);
        if (n > 0 && n < 1024) {
            XrExtensionProperties* p = (XrExtensionProperties*)calloc(n, sizeof(XrExtensionProperties));
            if (p) {
                for (uint32_t i = 0; i < n; i++) p[i].type = XR_TYPE_EXTENSION_PROPERTIES;
                if (XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(NULL, n, &n, p)))
                    for (uint32_t i = 0; i < n; i++) {
                        if (!strcmp(p[i].extensionName, XR_EXT_HAND_TRACKING_EXTENSION_NAME)) X.handExt = true;
                        if (!strcmp(p[i].extensionName, XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME)) X.aimExt = true;
                    }
                free(p);
            }
        }
    }
    if (X.handExt) exts[nExt++] = XR_EXT_HAND_TRACKING_EXTENSION_NAME;
    if (X.handExt && X.aimExt) exts[nExt++] = XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME; else X.aimExt = false;
    XrInstanceCreateInfoAndroidKHR ai = {XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    ai.applicationVM = X.vm; ai.applicationActivity = act ? act : app;
    XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = &ai;
    strcpy(ci.applicationInfo.applicationName, "Mekorama VR"); strcpy(ci.applicationInfo.engineName, "qvr");
    ci.applicationInfo.applicationVersion = 1; ci.applicationInfo.engineVersion = 1;
    ci.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
    ci.enabledExtensionCount = nExt; ci.enabledExtensionNames = exts;
    if (!xr_ok(xrCreateInstance(&ci, &X.instance), "xrCreateInstance")) return false;

    XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO}; sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!xr_ok(xrGetSystem(X.instance, &sgi, &X.sys), "xrGetSystem")) return false;

    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReq = NULL;
    xrGetInstanceProcAddr(X.instance, "xrGetOpenGLESGraphicsRequirementsKHR", (PFN_xrVoidFunction*)&getReq);
    if (getReq) { XrGraphicsRequirementsOpenGLESKHR req = {XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR}; getReq(X.instance, X.sys, &req); }

    EGLDisplay dpy = eglGetCurrentDisplay(); EGLContext ctx = eglGetCurrentContext();
    if (dpy == EGL_NO_DISPLAY || ctx == EGL_NO_CONTEXT) { LOGE("no current EGL context"); return false; }
    EGLint cfgId = 0; eglQueryContext(dpy, ctx, EGL_CONFIG_ID, &cfgId);
    EGLint attr[] = {EGL_CONFIG_ID, cfgId, EGL_NONE}; EGLConfig cfg = NULL; EGLint ncfg = 0;
    eglChooseConfig(dpy, attr, &cfg, 1, &ncfg);
    XrGraphicsBindingOpenGLESAndroidKHR gb = {XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    gb.display = dpy; gb.config = cfg; gb.context = ctx;
    XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO}; sci.next = &gb; sci.systemId = X.sys;
    if (!xr_ok(xrCreateSession(X.instance, &sci, &X.session), "xrCreateSession")) return false;

    XrReferenceSpaceCreateInfo rsi = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsi.poseInReferenceSpace = identity_pose();
    rsi.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (!xr_ok(xrCreateReferenceSpace(X.session, &rsi, &X.local), "local space")) return false;
    rsi.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!xr_ok(xrCreateReferenceSpace(X.session, &rsi, &X.view), "view space")) return false;

    X.tracker[0] = X.tracker[1] = XR_NULL_HANDLE; X.locateHands = NULL;
    if (X.handExt) {
        PFN_xrCreateHandTrackerEXT make = NULL;
        xrGetInstanceProcAddr(X.instance, "xrCreateHandTrackerEXT", (PFN_xrVoidFunction*)&make);
        xrGetInstanceProcAddr(X.instance, "xrLocateHandJointsEXT", (PFN_xrVoidFunction*)&X.locateHands);
        for (int h = 0; h < 2 && make; h++) {
            XrHandTrackerCreateInfoEXT ti = {XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            ti.hand = h == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT; ti.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            XrResult r = make(X.session, &ti, &X.tracker[h]);
            if (XR_FAILED(r)) X.tracker[h] = XR_NULL_HANDLE;
            LOGI("hand tracking: tracker %d result %d (pinch data %s)", h, (int)r, X.aimExt ? "yes" : "no");
        }
    } else LOGI("hand tracking: not offered by the runtime");

    XrViewConfigurationView vcv[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t nv = 0;
    if (!xr_ok(xrEnumerateViewConfigurationViews(X.instance, X.sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &nv, vcv), "view config")) return false;
    X.eyeW = (int32_t)vcv[0].recommendedImageRectWidth; X.eyeH = (int32_t)vcv[0].recommendedImageRectHeight;
    LOGI("recommended eye size %d x %d", X.eyeW, X.eyeH);

    uint32_t nf = 0; xrEnumerateSwapchainFormats(X.session, 0, &nf, NULL);
    int64_t fmts[512]; if (nf > 512) nf = 512;
    if (!xr_ok(xrEnumerateSwapchainFormats(X.session, nf, &nf, fmts), "enumerate swapchain formats")) return false;
    // Colour handling. The game's colours are display-referred ("gamma") bytes. Quest treats a plain RGBA8 swapchain as
    // LINEAR and encodes it again, which washes everything out. Two correct ways to deliver the bytes unchanged:
    //  A) an sRGB swapchain (compositor decodes it) and writing raw bytes with framebuffer-sRGB conversion switched off, or
    //  B) a plain RGBA8 swapchain and converting gamma -> linear in our copy shader.
    // debug.qvr.colorfix = 0 restores the old (washed-out) behaviour. Read at startup.
    bool has8058 = false, has8C43 = false;
    for (uint32_t i = 0; i < nf; i++) { if (fmts[i] == 0x8058) has8058 = true; if (fmts[i] == 0x8C43) has8C43 = true; }
    const char* glext = (const char*)glGetString(0x1F03 /*GL_EXTENSIONS*/);
    bool writeCtl = glext && strstr(glext, "GL_EXT_sRGB_write_control");
    int colorfix = (int)read_prop("debug.qvr.colorfix", 1.0f);
    X.fmt = 0; X.srgbWrite = false; X.linearize = false;
    if (colorfix && has8C43 && writeCtl) { X.fmt = 0x8C43; X.srgbWrite = true; }
    else if (has8058) { X.fmt = 0x8058; X.linearize = colorfix != 0; }
    else if (has8C43) { X.fmt = 0x8C43; }
    if (!X.fmt && nf) X.fmt = fmts[0];
    LOGI("colour path: colorfix=%d, sRGB write control=%d -> %s", colorfix, (int)writeCtl,
         X.srgbWrite ? "A (sRGB swapchain, raw bytes)" : X.linearize ? "B (RGBA8 swapchain, gamma->linear in shader)" : "legacy (unconverted)");
    LOGI("swapchain format 0x%llx (of %u offered)", (long long)X.fmt, nf);
    if (X.fmt != 0x8058 && X.fmt != 0x8C43) {
        for (uint32_t i = 0; i < nf && i < 80; i++) LOGI("  offered format 0x%llx", (long long)fmts[i]);
    }

    for (int e = 0; e < 2; e++) {
        XrSwapchainCreateInfo sc = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sc.format = X.fmt; sc.sampleCount = 1; sc.width = X.eyeW; sc.height = X.eyeH;
        sc.faceCount = 1; sc.arraySize = 1; sc.mipCount = 1;
        if (!xr_ok(xrCreateSwapchain(X.session, &sc, &X.sc[e]), "xrCreateSwapchain")) return false;
        uint32_t cnt = 0; xrEnumerateSwapchainImages(X.sc[e], 0, &cnt, NULL);
        if (cnt > 8) cnt = 8;
        for (uint32_t i = 0; i < cnt; i++) X.img[e][i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
        if (!xr_ok(xrEnumerateSwapchainImages(X.sc[e], cnt, &cnt, (XrSwapchainImageBaseHeader*)X.img[e]), "enumerate images")) return false;
        X.imgCount[e] = cnt;
    }
    if (!gl_init()) return false;
    if (!input_init()) LOGE("input init failed (controller disabled)");
    X.head = identity_pose();
    LOGI("OpenXR session created; waiting for READY");
    return true;
}

static void xr_poll() {
    for (;;) {
        XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};
        if (xrPollEvent(X.instance, &ev) != XR_SUCCESS) break;
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const XrEventDataSessionStateChanged* e = (const XrEventDataSessionStateChanged*)&ev;
            X.state = e->state;
            LOGI("session state -> %d", (int)e->state);
            if (e->state == XR_SESSION_STATE_READY && !X.running) {
                XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (xr_ok(xrBeginSession(X.session, &bi), "xrBeginSession")) { X.running = true; LOGI("session running"); }
            } else if (e->state == XR_SESSION_STATE_STOPPING) {
                xrEndSession(X.session); X.running = false; X.frameActive = false; LOGI("session ended");
            } else if (e->state == XR_SESSION_STATE_EXITING || e->state == XR_SESSION_STATE_LOSS_PENDING) {
                X.running = false; X.frameActive = false;
            }
        }
    }
}

// Returns true when an OpenXR frame is in flight and head/eye data are valid for this game frame.
static bool ensure_frame() {
    if (!X.ok) {
        if (X.failures >= 10) return false;
        double t = now_s();
        if (t < X.nextTry) return false;
        X.nextTry = t + 2.0;
        LOGI("OpenXR init attempt %d", X.failures + 1);
        if (xr_create()) { X.ok = true; } else { xr_teardown(); X.failures++; return false; }
    }
    xr_poll();
    if (!X.running) return false;
    if (X.frameActive) return true;

    XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO}; XrFrameState fs = {XR_TYPE_FRAME_STATE};
    if (!xr_ok(xrWaitFrame(X.session, &wi, &fs), "xrWaitFrame")) return false;
    XrFrameBeginInfo bi = {XR_TYPE_FRAME_BEGIN_INFO};
    if (!xr_ok(xrBeginFrame(X.session, &bi), "xrBeginFrame")) return false;
    X.fs = fs; X.frameActive = true; X.shouldRender = fs.shouldRender ? true : false;

    XrViewLocateInfo vli = {XR_TYPE_VIEW_LOCATE_INFO};
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = fs.predictedDisplayTime; vli.space = X.local;
    XrViewState vs = {XR_TYPE_VIEW_STATE}; uint32_t n = 0;
    X.views[0].type = XR_TYPE_VIEW; X.views[1].type = XR_TYPE_VIEW;
    X.viewsValid = XR_SUCCEEDED(xrLocateViews(X.session, &vli, &vs, 2, &n, X.views)) && n == 2 &&
                   (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);
    XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
    if (XR_SUCCEEDED(xrLocateSpace(X.view, X.local, fs.predictedDisplayTime, &loc)) &&
        (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) X.head = loc.pose;
    input_sync();
    X.frameNo++;
    if (X.frameNo % 60 == 1) refresh_props();
    if (X.frameNo <= 5 || X.frameNo % 600 == 0)
        LOGI("frame %u: shouldRender=%d viewsValid=%d head=(%.2f,%.2f,%.2f) ctrl=%d", X.frameNo,
             (int)X.shouldRender, (int)X.viewsValid, X.head.position.x, X.head.position.y, X.head.position.z, X.primary);
    return true;
}
#ifdef QVR_GENERIC
// Unity reads head and controller on its main thread, between frames: the cached values stay usable while the session runs.
static bool xr_live() { return X.ok && X.running && X.viewsValid; }
static XrFovf g_appFov[2]; static int32_t g_buf[2] = {0, 0}; static XrQuaternionf g_appRot; static bool g_appRotOk = false;
static void* egl_fn(const char* n) { return (void*)eglGetProcAddress(n); }
// GLES3 state that gl_save() doesn't know about (Unity uses vertex array objects and sampler objects)
static GLint g_vao = 0, g_sampler = 0, g_readFbo = 0;
static void es3_enter() {
    static void (*bindVao)(GLuint) = (void (*)(GLuint))egl_fn("glBindVertexArray");
    static void (*bindSampler)(GLuint, GLuint) = (void (*)(GLuint, GLuint))egl_fn("glBindSampler");
    GLint unit = GL_TEXTURE0;
    g_vao = g_sampler = g_readFbo = 0;
    glGetIntegerv(0x85B5 /* VERTEX_ARRAY_BINDING */, &g_vao); glGetIntegerv(0x8CAA /* READ_FRAMEBUFFER_BINDING */, &g_readFbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit); glActiveTexture(GL_TEXTURE0); glGetIntegerv(0x8919 /* SAMPLER_BINDING */, &g_sampler);
    if (bindSampler) bindSampler(0, 0);
    glActiveTexture((GLenum)unit);
    if (bindVao) bindVao(0);
}
static void es3_leave() {
    static void (*bindVao)(GLuint) = (void (*)(GLuint))egl_fn("glBindVertexArray");
    static void (*bindSampler)(GLuint, GLuint) = (void (*)(GLuint, GLuint))egl_fn("glBindSampler");
    if (bindSampler) bindSampler(0, (GLuint)g_sampler);
    glBindFramebuffer(0x8CA8 /* READ_FRAMEBUFFER */, (GLuint)g_readFbo);
    if (bindVao) bindVao((GLuint)g_vao);
}
#else
static bool xr_live() { return X.ok && X.running && X.frameActive && X.viewsValid; }
#endif

// ---------------------------------------------------------------- camera-scan preview: a window 1 m ahead of the head
static GLuint g_camTex = 0;
static void draw_camera_window(int e, const GLfloat* quad) {
    const float dist = 1.0f, halfW = 0.26f, halfH = halfW * 0.75f, halfIpd = 0.032f;
    const XrFovf& f = X.views[e].fov;
    const float l = tanf(f.angleLeft), r = tanf(f.angleRight), d = tanf(f.angleDown), u = tanf(f.angleUp);
    const float ex = e == 0 ? -halfIpd : halfIpd;
    const int x0 = (int)(((-halfW - ex) / dist - l) / (r - l) * X.eyeW), x1 = (int)(((halfW - ex) / dist - l) / (r - l) * X.eyeW);
    const int y0 = (int)((-halfH / dist - d) / (u - d) * X.eyeH), y1 = (int)((halfH / dist - d) / (u - d) * X.eyeH);
    glViewport(x0, y0, x1 - x0, y1 - y0);
    glBindTexture(GL_TEXTURE_2D, g_camTex);
    glUniform4f(X.locRect, 0, 1, 1, 0);                        // camera rows are top-down
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// ---------------------------------------------------------------- present: game buffer -> OpenXR swapchains
static void present_to_xr(void* frame) {
    REAL(int32_t, (const void*, int32_t), gvr_frame_get_framebuffer_object);
    if (!real_gvr_frame_get_framebuffer_object) return;
    GLint gameFbo = real_gvr_frame_get_framebuffer_object(frame, 0);

#ifdef QVR_GENERIC
    es3_enter();
#endif
    GlSave sv; gl_save(sv);
    glBindFramebuffer(GL_FRAMEBUFFER, gameFbo);
    GLint type = 0, tex = 0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &tex);
    static bool logged = false;
    if (!logged) {
        LOGI("game fbo=%d color attachment type=0x%x name=%d", gameFbo, type, tex);
        GLint dtype = 0, dname = 0, dbits = -1, sbits = -1;
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &dtype);
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &dname);
        if (dtype == GL_RENDERBUFFER && dname) {
            GLint prevRb = 0; glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRb);
            glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)dname);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_DEPTH_SIZE, &dbits);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_STENCIL_SIZE, &sbits);
            glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)prevRb);
        }
        LOGI("game depth attachment type=0x%x name=%d depth bits=%d stencil bits=%d", dtype, dname, dbits, sbits);
        logged = true;
    }
    if (type != GL_TEXTURE) {
        static bool warned = false;
        if (!warned) { LOGE("game color buffer is not a texture (type 0x%x): cannot present", type); warned = true; }
        gl_restore(sv);
#ifdef QVR_GENERIC
        es3_leave();
#endif
        return;
    }
    GLuint eyeTex[2] = {(GLuint)tex, (GLuint)tex};
#ifdef QVR_GENERIC
    for (int e = 0; e < 2; e++) {
        if (g_buf[e] <= 0) continue;                                        // buffer 0 was looked up above
        GLint t2 = 0, ty = 0;
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)real_gvr_frame_get_framebuffer_object(frame, g_buf[e]));
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &ty);
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &t2);
        if (ty == GL_TEXTURE) eyeTex[e] = (GLuint)t2;
    }
    glDisable(0x8C89 /* RASTERIZER_DISCARD */);
#endif
    static const GLfloat quad[8] = {-1, -1, 1, -1, -1, 1, 1, 1};
    if (X.srgbWrite) glDisable(0x8DB9);                      // GL_FRAMEBUFFER_SRGB_EXT: store the raw bytes
    const unsigned char* cam = NULL; int camW = 0, camH = 0; bool camFresh = false;
    const bool showCam = qcam_preview(&cam, &camW, &camH, &camFresh);
    if (showCam && (camFresh || !g_camTex)) {
        if (!g_camTex) glGenTextures(1, &g_camTex);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, g_camTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLint align = 4; glGetIntegerv(GL_UNPACK_ALIGNMENT, &align); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, camW, camH, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, cam);
        glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    }
    for (int e = 0; e < 2; e++) {
        XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO}; uint32_t idx = 0;
        if (!xr_ok(xrAcquireSwapchainImage(X.sc[e], &ai, &idx), "acquire image")) continue;
        XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO}; wi.timeout = XR_INFINITE_DURATION;
        xr_ok(xrWaitSwapchainImage(X.sc[e], &wi), "wait image");
        glBindFramebuffer(GL_FRAMEBUFFER, X.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, X.img[e][idx].image, 0);
        static bool chk = false;
        if (!chk) { LOGI("xr fbo status 0x%x", glCheckFramebufferStatus(GL_FRAMEBUFFER)); chk = true; }
        glViewport(0, 0, X.eyeW, X.eyeH);
        glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glUseProgram(X.prog);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, eyeTex[e]);
        glUniform1i(X.locTex, 0);
        glUniform1f(X.locLin, X.linearize ? 1.0f : 0.0f);
        glUniform4f(X.locRect, g_uv[e].left, g_uv[e].bottom, g_uv[e].right, g_uv[e].top);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (showCam) draw_camera_window(e, quad);
#ifdef QVR_GENERIC
        if (X.frameNo % 144 == 0) {                              // diagnostic: is the app's picture itself black?
            unsigned char px[5][4] = {{0}};
            const int at[5][2] = {{X.eyeW / 2, X.eyeH / 2}, {X.eyeW / 4, X.eyeH / 4}, {3 * X.eyeW / 4, X.eyeH / 4}, {X.eyeW / 4, 3 * X.eyeH / 4}, {3 * X.eyeW / 4, 3 * X.eyeH / 4}};
            for (int i = 0; i < 5; i++) glReadPixels(at[i][0], at[i][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[i]);
            LOGI("frame %u eye %d buffer %d texture %u picture: (%d,%d,%d) (%d,%d,%d) (%d,%d,%d) (%d,%d,%d) (%d,%d,%d) glerr 0x%x", X.frameNo, e, g_buf[e], eyeTex[e],
                 px[0][0], px[0][1], px[0][2], px[1][0], px[1][1], px[1][2], px[2][0], px[2][1], px[2][2], px[3][0], px[3][1], px[3][2], px[4][0], px[4][1], px[4][2], glGetError());
        }
#endif
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xr_ok(xrReleaseSwapchainImage(X.sc[e], &ri), "release image");
    }
    glFlush();
    gl_restore(sv);
#ifdef QVR_GENERIC
    es3_leave();
#endif
}

static void end_xr_frame() {
    XrCompositionLayerProjectionView pv[2];
    XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    const XrCompositionLayerBaseHeader* layers[1] = {(const XrCompositionLayerBaseHeader*)&layer};
    bool submit = X.shouldRender && X.viewsValid;
    if (submit) {
        for (int e = 0; e < 2; e++) {
            memset(&pv[e], 0, sizeof(pv[e]));
            pv[e].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            pv[e].pose = X.views[e].pose; pv[e].fov = X.views[e].fov;
#ifdef QVR_GENERIC
            pv[e].fov = g_appFov[e];
            if (g_appRotOk) pv[e].pose.orientation = g_appRot;
#endif
            pv[e].subImage.swapchain = X.sc[e];
            pv[e].subImage.imageRect.offset.x = 0; pv[e].subImage.imageRect.offset.y = 0;
            pv[e].subImage.imageRect.extent.width = X.eyeW; pv[e].subImage.imageRect.extent.height = X.eyeH;
            pv[e].subImage.imageArrayIndex = 0;
        }
        layer.space = X.local; layer.viewCount = 2; layer.views = pv;
    }
    XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO};
    ei.displayTime = X.fs.predictedDisplayTime; ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = submit ? 1 : 0; ei.layers = layers;
    xr_ok(xrEndFrame(X.session, &ei), "xrEndFrame");
    X.frameActive = false;
}

static void* g_gvr = NULL;
static int eye_of(const void* vp) {
    for (int i = 0; i < g_vpCount; i++) if (g_vpPtr[i] == vp) return g_vpEye[i];
    return -1;
}

// ================================================================ GVR overrides
#ifdef QVR_GENERIC
static void read_layout(const void* list, const gvr_mat4f& head) {
    REAL(size_t, (const void*), gvr_buffer_viewport_list_get_size);
    REAL(void, (const void*, size_t, void*), gvr_buffer_viewport_list_get_item);
    REAL(void*, (void*), gvr_buffer_viewport_create);
    REAL(int32_t, (const void*), gvr_buffer_viewport_get_target_eye);
    REAL(int32_t, (const void*), gvr_buffer_viewport_get_source_buffer_index);
    REAL(gvr_rectf, (const void*), gvr_buffer_viewport_get_source_uv);
    REAL(gvr_rectf, (const void*), gvr_buffer_viewport_get_source_fov);
    static void* vp = NULL;
    if (!vp && g_gvr) vp = real_gvr_buffer_viewport_create(g_gvr);
    if (!vp || !list) return;
    const size_t n = real_gvr_buffer_viewport_list_get_size(list);
    bool got[2] = {false, false};
    static int logs = 0;
    for (size_t i = 0; i < n && i < 8; i++) {
        real_gvr_buffer_viewport_list_get_item(list, i, vp);
        const int e = real_gvr_buffer_viewport_get_target_eye(vp), b = real_gvr_buffer_viewport_get_source_buffer_index(vp);
        const gvr_rectf uv = real_gvr_buffer_viewport_get_source_uv(vp), f = real_gvr_buffer_viewport_get_source_fov(vp);
        if (logs < 8) { logs++; LOGI("viewport %d: eye %d buffer %d uv %.3f..%.3f x %.3f..%.3f fov l%.1f r%.1f b%.1f t%.1f", (int)i, e, b, uv.left, uv.right, uv.bottom, uv.top, f.left, f.right, f.bottom, f.top); }
        if (e < 0 || e > 1 || b < 0 || got[e]) continue;          // buffer -1: an external video surface
        got[e] = true; g_uv[e] = uv; g_buf[e] = b;
        const float r = 1.0f / 57.29577951f;
        g_appFov[e].angleLeft = -f.left * r; g_appFov[e].angleRight = f.right * r;
        g_appFov[e].angleDown = -f.bottom * r; g_appFov[e].angleUp = f.top * r;
    }
    // the rotation the app rendered with (head_from_start): the headset's reprojection needs it as start_from_head
    g_appRotOk = head.m[3][3] > 0.5f;
    if (g_appRotOk) {
        float m[3][3];
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) m[i][j] = head.m[j][i];
        XrQuaternionf o; const float tr = m[0][0] + m[1][1] + m[2][2];
        if (tr > 0) { const float s = sqrtf(tr + 1.0f) * 2; o.w = s / 4; o.x = (m[2][1] - m[1][2]) / s; o.y = (m[0][2] - m[2][0]) / s; o.z = (m[1][0] - m[0][1]) / s; }
        else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) { const float s = sqrtf(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2; o.w = (m[2][1] - m[1][2]) / s; o.x = s / 4; o.y = (m[0][1] + m[1][0]) / s; o.z = (m[0][2] + m[2][0]) / s; }
        else if (m[1][1] > m[2][2]) { const float s = sqrtf(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2; o.w = (m[0][2] - m[2][0]) / s; o.x = (m[0][1] + m[1][0]) / s; o.y = s / 4; o.z = (m[1][2] + m[2][1]) / s; }
        else { const float s = sqrtf(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2; o.w = (m[1][0] - m[0][1]) / s; o.x = (m[0][2] + m[2][0]) / s; o.y = (m[1][2] + m[2][1]) / s; o.z = s / 4; }
        const float len = sqrtf(o.x * o.x + o.y * o.y + o.z * o.z + o.w * o.w);
        if (len > 0.5f) { o.x /= len; o.y /= len; o.z /= len; o.w /= len; g_appRot = o; } else g_appRotOk = false;
    }
}
#endif
extern "C" {
#ifdef QVR_GENERIC
// the XR frame is started here, on the app's render thread
void* gvr_swap_chain_acquire_frame(void* sc) {
    REAL(void*, (void*), gvr_swap_chain_acquire_frame);
    ensure_frame();
    return real_gvr_swap_chain_acquire_frame(sc);
}
// the headset's compositor gets a plain texture; multisampled buffers may not be one
void gvr_buffer_spec_set_samples(void* spec, int32_t samples) {
    REAL(void, (void*, int32_t), gvr_buffer_spec_set_samples);
    LOGI("buffer samples %d -> 1", samples);
    real_gvr_buffer_spec_set_samples(spec, 1);
}
int32_t gvr_controller_state_get_api_status(const void* st) {
    REAL(int32_t, (const void*), gvr_controller_state_get_api_status);
    if (xr_live()) return 0;                                     // GVR_CONTROLLER_API_OK
    return real_gvr_controller_state_get_api_status(st);
}
#endif

void gvr_initialize_gl(void* gvr) {
    g_gvr = gvr;
    REAL(void, (void*), gvr_initialize_gl);
    real_gvr_initialize_gl(gvr);
    if (!X.tried) { X.tried = true; LOGI("gvr_initialize_gl: starting OpenXR bring-up early"); ensure_frame(); }
}

// Tell the game it may render at the headset's native per-eye size (side by side), for a sharp image.
#define RENDER_SCALE g_renderScale   // from debug.qvr.scale (default 1.0 = one game pixel per headset pixel)
#define GAME_SCALE 0.7f     // Mekorama multiplies the size it is offered by 0.7 (seen in the logs: 2890->2023, 3360->2352)
gvr_sizei gvr_get_maximum_effective_render_target_size(const void* gvr) {
    REAL(gvr_sizei, (const void*), gvr_get_maximum_effective_render_target_size);
    gvr_sizei real = real_gvr_get_maximum_effective_render_target_size(gvr);
#ifdef QVR_GENERIC
    {
        const float k = read_prop("debug.qvr.scale", 1.0f);
        gvr_sizei r = {(int32_t)(2 * (X.eyeW > 0 ? X.eyeW : 1680) * k) & ~1, (int32_t)((X.eyeH > 0 ? X.eyeH : 1760) * k) & ~1};
        LOGI("max render target: real %dx%d -> offering %dx%d", real.width, real.height, r.width, r.height);
        return r;
    }
#endif
    g_renderScale = read_prop("debug.qvr.scale", 1.0f); if (g_renderScale < 0.25f) g_renderScale = 0.25f;
    if (X.ok && X.eyeW > 0 && X.eyeH > 0) {
        gvr_sizei r;
        r.width = ((int32_t)(2 * X.eyeW * RENDER_SCALE / GAME_SCALE)) & ~1;
        r.height = ((int32_t)(X.eyeH * RENDER_SCALE / GAME_SCALE)) & ~1;
        LOGI("max render target: real %dx%d -> offering %dx%d (game should then render %dx%d)", real.width, real.height,
             r.width, r.height, (int)(r.width * GAME_SCALE), (int)(r.height * GAME_SCALE));
        return r;
    }
    return real;
}

void* gvr_swap_chain_create(void* gvr, const void** specs, int32_t count) {
    REAL(void*, (void*, const void**, int32_t), gvr_swap_chain_create);
    void* sc = real_gvr_swap_chain_create(gvr, specs, count);
    if (!X.tried) { X.tried = true; LOGI("swap chain created; starting OpenXR bring-up"); ensure_frame(); }
    return sc;
}

void gvr_frame_submit(void** frame, const void* list, gvr_mat4f head) {
    {
        static jobject ctx = NULL;
        JNIEnv* env = get_env();
        if (env && !ctx) { jobject app = NULL, act = NULL; find_context(env, &app, &act); ctx = act ? act : app; }
        qcam_update(env, ctx);                                 // headset-camera card scan (does nothing until the button is used)
    }
    REAL(void, (void**, const void*, gvr_mat4f), gvr_frame_submit);
#ifdef QVR_GENERIC
    read_layout(list, head);
#endif
    if (X.frameActive && frame && *frame) {
        if (X.shouldRender && X.viewsValid) present_to_xr(*frame);
        end_xr_frame();
    }
    real_gvr_frame_submit(frame, list, head);
}

void gvr_get_recommended_buffer_viewports(const void* gvr, void* list) {
    REAL(void, (const void*, void*), gvr_get_recommended_buffer_viewports);
#ifndef QVR_GENERIC
    ensure_frame();
    real_gvr_get_recommended_buffer_viewports(gvr, list);
#else
    real_gvr_get_recommended_buffer_viewports(gvr, list);
    REAL(size_t, (const void*), gvr_buffer_viewport_list_get_size);
    REAL(void, (const void*, size_t, void*), gvr_buffer_viewport_list_get_item);
    REAL(void, (void*, size_t, const void*), gvr_buffer_viewport_list_set_item);
    REAL(void*, (void*), gvr_buffer_viewport_create);
    REAL(void, (void**), gvr_buffer_viewport_destroy);
    REAL(int32_t, (const void*), gvr_buffer_viewport_get_target_eye);
    REAL(void, (void*, gvr_rectf), gvr_buffer_viewport_set_source_fov);
    void* vp = real_gvr_buffer_viewport_create((void*)gvr);
    for (size_t i = 0; vp && i < real_gvr_buffer_viewport_list_get_size(list); i++) {
        real_gvr_buffer_viewport_list_get_item(list, i, vp);
        const int e = real_gvr_buffer_viewport_get_target_eye(vp);
        if (e < 0 || e > 1) continue;
        gvr_rectf f = {e == 0 ? 54.0f : 40.0f, e == 0 ? 40.0f : 54.0f, 54.0f, 44.0f};   // typical Quest 3 values, degrees
        if (X.viewsValid) {
            const float d = 57.29577951f; const XrFovf& v = X.views[e].fov;
            f.left = -v.angleLeft * d; f.right = v.angleRight * d; f.bottom = -v.angleDown * d; f.top = v.angleUp * d;
        }
        real_gvr_buffer_viewport_set_source_fov(vp, f);
        real_gvr_buffer_viewport_list_set_item(list, i, vp);
    }
    if (vp) real_gvr_buffer_viewport_destroy(&vp);
#endif
}

#ifndef QVR_GENERIC
void gvr_buffer_viewport_list_get_item(const void* list, size_t index, void* viewport) {
    REAL(void, (const void*, size_t, void*), gvr_buffer_viewport_list_get_item);
    real_gvr_buffer_viewport_list_get_item(list, index, viewport);
    int i = 0;
    for (; i < g_vpCount; i++) if (g_vpPtr[i] == viewport) break;
    if (i == g_vpCount && g_vpCount < 8) g_vpCount++;
    if (i < 8) { g_vpPtr[i] = viewport; g_vpEye[i] = (int)index; }
}

gvr_rectf gvr_buffer_viewport_get_source_fov(const void* viewport) {
    REAL(gvr_rectf, (const void*), gvr_buffer_viewport_get_source_fov);
    int e = eye_of(viewport);
    if (xr_live() && (e == 0 || e == 1)) {
        const float d = 57.29577951f;
        gvr_rectf r;
        r.left = -X.views[e].fov.angleLeft * d; r.right = X.views[e].fov.angleRight * d;
        r.bottom = -X.views[e].fov.angleDown * d; r.top = X.views[e].fov.angleUp * d;
        return r;
    }
    return real_gvr_buffer_viewport_get_source_fov(viewport);
}

gvr_rectf gvr_buffer_viewport_get_source_uv(const void* viewport) {
    REAL(gvr_rectf, (const void*), gvr_buffer_viewport_get_source_uv);
    gvr_rectf r = real_gvr_buffer_viewport_get_source_uv(viewport);
    int e = eye_of(viewport);
    if (e == 0 || e == 1) g_uv[e] = r;
    return r;
}

#endif

gvr_mat4f gvr_get_head_space_from_start_space_rotation(const void* gvr, gvr_clock_time_point t) {
    REAL(gvr_mat4f, (const void*, gvr_clock_time_point), gvr_get_head_space_from_start_space_rotation);
#ifdef QVR_GENERIC
    if (xr_live()) {
#else
    if (ensure_frame() && xr_live()) {
#endif
        float h[4][4], inv[4][4]; pose_to_mat(X.head, h); rigid_inverse(h, inv);
        inv[0][3] = inv[1][3] = inv[2][3] = 0;               // rotation only; position comes via apply_neck_model
        gvr_mat4f out; memcpy(out.m, inv, sizeof(inv)); return out;
    }
    return real_gvr_get_head_space_from_start_space_rotation(gvr, t);
}

gvr_mat4f gvr_apply_neck_model(const void* gvr, gvr_mat4f rot, float factor) {
    REAL(gvr_mat4f, (const void*, gvr_mat4f, float), gvr_apply_neck_model);
    if (xr_live()) {
        if (g_posScale <= 0.001f) return real_gvr_apply_neck_model(gvr, rot, factor);   // rotation only + the game's own neck model
        XrPosef p = X.head;
        p.position.x *= g_posScale; p.position.y *= g_posScale; p.position.z *= g_posScale;
        float h[4][4], inv[4][4]; pose_to_mat(p, h); rigid_inverse(h, inv);              // 6DoF head-from-start
        gvr_mat4f out; memcpy(out.m, inv, sizeof(inv)); return out;
    }
    return real_gvr_apply_neck_model(gvr, rot, factor);
}

// ---- 6DoF in-game controller. A Daydream controller only reports rotation, so the game GUESSES its position with an "arm model".
// Every frame gvr_draw() calls gvr_frame_bind_buffer() and then gvr_compute_transforms(), which reads that guess: overwrite it here
// with the real position of the Touch controller (same space and scale as the head).
static void place_controller() {
    static float* (*getPos)(void*) = NULL; static void** model = NULL; static int tries = 0;
    if (g_hand < 0.5f || !xr_live() || X.primary < 0 || !X.ctrlTracked[X.primary] || !X.ctrlHasPos[X.primary]) return;
    if (!model) {
        if (tries >= 600) return;
        tries++;
        void* h = dlopen("libmekorama.so", RTLD_NOW | RTLD_NOLOAD);
        char* state = h ? (char*)dlsym(h, "state") : NULL;
        getPos = h ? (float* (*)(void*))dlsym(h, "_ZNK13gvr_arm_model10Controller21GetControllerPositionEv") : NULL;
        if (!state || !getPos) return;
        model = (void**)(state - 0xf450d4 + 0x53f078);       // the game's arm-model controller object (not exported)
        LOGI("6DoF controller: hooked the game's arm model");
    }
    if (!*model) return;
    float* p = getPos(*model);
    if (!p) return;
    const XrVector3f c = X.aimPose[X.primary].position;
    const float s = g_posScale * g_handScale;
    const float n[3] = {c.x * s + g_handOff[0], c.y * s + g_handOff[1], c.z * s + g_handOff[2]};
    if (X.frameNo % 144 == 0)
        LOGI("HAND game had (%.2f %.2f %.2f) real (%.2f %.2f %.2f) head (%.2f %.2f %.2f)", p[0], p[1], p[2], n[0], n[1], n[2],
             X.head.position.x, X.head.position.y, X.head.position.z);
    p[0] = n[0]; p[1] = n[1]; p[2] = n[2];
}

void gvr_frame_bind_buffer(void* frame, int32_t index) {
    REAL(void, (void*, int32_t), gvr_frame_bind_buffer);
    real_gvr_frame_bind_buffer(frame, index);
    place_controller();
}

gvr_mat4f gvr_get_eye_from_head_matrix(const void* gvr, int32_t eye) {
    REAL(gvr_mat4f, (const void*, int32_t), gvr_get_eye_from_head_matrix);
    if (xr_live() && (eye == 0 || eye == 1)) {
        float h[4][4], hi[4][4], e[4][4], eih[4][4], out[4][4];
        pose_to_mat(X.head, h); rigid_inverse(h, hi);
        pose_to_mat(X.views[eye].pose, e);
        mat_mul(hi, e, eih);                    // eye pose expressed in head space
        rigid_inverse(eih, out);                // eye_from_head
        gvr_mat4f r; memcpy(r.m, out, sizeof(out)); return r;
    }
    return real_gvr_get_eye_from_head_matrix(gvr, eye);
}

// ---- controller: forward the real update, then answer queries from OpenXR when it is live
void gvr_controller_state_update(void* controller, int32_t flags, void* state) {
    REAL(void, (void*, int32_t, void*), gvr_controller_state_update);
#ifndef QVR_GENERIC
    ensure_frame();                              // start the XR frame early so input is current
#endif
    real_gvr_controller_state_update(controller, flags, state);
}
static bool ctrl_live() { return xr_live(); }          // always "connected" while in VR, so the game stays in controller mode
static int ctrl_hand() { return X.primary >= 0 ? X.primary : 1; }   // fall back to the right hand's (zeroed) inputs

int32_t gvr_controller_state_get_connection_state(const void* st) {
    REAL(int32_t, (const void*), gvr_controller_state_get_connection_state);
    if (ctrl_live()) return 3;                   // GVR_CONTROLLER_CONNECTED
    return real_gvr_controller_state_get_connection_state(st);
}
gvr_quatf gvr_controller_state_get_orientation(const void* st) {
    REAL(gvr_quatf, (const void*), gvr_controller_state_get_orientation);
    if (ctrl_live()) {
        XrQuaternionf q = {0, 0, 0, 1};
        if (X.primary >= 0) q = X.aimPose[X.primary].orientation;
        else if (X.haveLastAim) q = X.lastAim.orientation;
        const bool bare = X.primary >= 0 && X.isHand[X.primary];       // a hand has its own correction
        const float half = (bare ? g_bareYaw : g_handYaw) * 3.14159265f / 360.0f, s = sinf(half), c = cosf(half);
        gvr_quatf r = {q.x * c - q.z * s, q.w * s + q.y * c, q.x * s + q.z * c, q.w * c - q.y * s};   // q * yaw
        const float ph = (bare ? g_barePitch : g_handPitch) * 3.14159265f / 360.0f, ps = sinf(ph), pc = cosf(ph);
        float a[4]; memcpy(a, &r, sizeof(a));                  // x, y, z, w
        const float t[4] = {a[0] * pc + a[3] * ps, a[1] * pc + a[2] * ps, a[2] * pc - a[1] * ps, a[3] * pc - a[0] * ps};   // then * pitch
        memcpy(&r, t, sizeof(t));
        return r;
    }
    return real_gvr_controller_state_get_orientation(st);
}
gvr_vec2f gvr_controller_state_get_touch_pos(const void* st) {
    REAL(gvr_vec2f, (const void*), gvr_controller_state_get_touch_pos);
    if (ctrl_live()) {
        int h = ctrl_hand(); gvr_vec2f r = {0.5f + 0.45f * X.vf[h].px, 0.5f - 0.45f * X.vf[h].py}; return r;   // pad: y grows downward
    }
    return real_gvr_controller_state_get_touch_pos(st);
}
bool gvr_controller_state_is_touching(const void* st) {
    REAL(bool, (const void*), gvr_controller_state_is_touching);
    if (ctrl_live()) {
        return X.vf[ctrl_hand()].down;
    }
    return real_gvr_controller_state_is_touching(st);
}
bool gvr_controller_state_get_button_state(const void* st, int32_t button) {
    REAL(bool, (const void*, int32_t), gvr_controller_state_get_button_state);
    if (ctrl_live()) {
        int h = ctrl_hand();
        if (button == 1) return X.trig[h] > 0.5f || X.stickClick[h] || X.prim[h];   // GVR_CONTROLLER_BUTTON_CLICK
        if (button == 3) return X.sec[h] || X.squeeze[h] > 0.5f;                    // GVR_CONTROLLER_BUTTON_APP
        return false;
    }
    return real_gvr_controller_state_get_button_state(st, button);
}

}  // extern "C"
