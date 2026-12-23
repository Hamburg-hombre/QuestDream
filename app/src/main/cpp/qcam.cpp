// The game's "scan with camera" button (menu button 1) makes it wait in state 0x2c for a result (the patched libmekorama does not
// launch a camera app, which Quest does not have). This file notices that, reads a passthrough camera with the Camera2 NDK,
// runs the game's own QR reader (ManateeWorks) on the frames and reports back exactly like the Java image-picker code does.
#include "qcam.h"
#include <android/log.h>
#include <camera/NdkCameraCaptureSession.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImageReader.h>
#include <dlfcn.h>
#include <sys/system_properties.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "QCAM", __VA_ARGS__)
static const int WAITING_STATE = 0x2c;
static const double TIMEOUT_S = 30.0;

// ---- game variables and callbacks (exported by libmekorama.so)
static int *g_state, *g_button, *g_mouse;
static void (*g_scanFinished)(const void*, int);
static void (*g_pickerFinished)(int);
static bool find_game() {
    if (g_state) return true;
    void* h = dlopen("libmekorama.so", RTLD_NOW | RTLD_NOLOAD);
    if (!h) return false;
    g_button = (int*)dlsym(h, "menu_hit_button"); g_mouse = (int*)dlsym(h, "mouse_button");
    g_scanFinished = (void (*)(const void*, int))dlsym(h, "scan_finished");
    g_pickerFinished = (void (*)(int))dlsym(h, "image_picker_finished");
    int* st = (int*)dlsym(h, "state");
    if (!st || !g_button || !g_mouse || !g_scanFinished || !g_pickerFinished) return false;
    g_state = st;
    LOG("card scanner ready");
    return true;
}
static double now_s() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

// ---- camera
static ACameraManager* g_mgr; static ACameraDevice* g_dev; static AImageReader* g_reader;
static ACaptureSessionOutputContainer* g_outputs; static ACaptureSessionOutput* g_output; static ACameraOutputTarget* g_target;
static ACaptureRequest* g_request; static ACameraCaptureSession* g_session;
static std::mutex g_lock;
static std::vector<unsigned char> g_frame, g_shown, g_result;
static int g_w, g_h; static unsigned g_frameNo, g_shownNo;
static std::atomic<bool> g_run(false), g_found(false), g_failed(false);

static void on_image(void*, AImageReader* reader) {
    AImage* img = NULL;
    if (AImageReader_acquireLatestImage(reader, &img) != AMEDIA_OK || !img) return;
    uint8_t* y = NULL; int len = 0, stride = 0, w = 0, h = 0;
    AImage_getWidth(img, &w); AImage_getHeight(img, &h); AImage_getPlaneRowStride(img, 0, &stride);
    if (AImage_getPlaneData(img, 0, &y, &len) == AMEDIA_OK && y && w > 0 && h > 0 && stride >= w && len >= stride * (h - 1) + w) {
        std::lock_guard<std::mutex> l(g_lock);
        g_frame.resize((size_t)w * h);
        for (int r = 0; r < h; r++) memcpy(&g_frame[(size_t)r * w], y + (size_t)r * stride, (size_t)w);
        g_w = w; g_h = h; g_frameNo++;
        if (g_frameNo == 1 || g_frameNo == 30 || g_frameNo == 90) {
            unsigned long sum = 0; for (size_t i = 0; i < g_frame.size(); i += 101) sum += g_frame[i];
            LOG("frame %u: %dx%d, average brightness %lu of 255", g_frameNo, w, h, sum / (g_frame.size() / 101 + 1));
        }
    }
    AImage_delete(img);
}
static void on_disconnected(void*, ACameraDevice*) { g_failed = true; }
static void on_error(void*, ACameraDevice*, int err) { LOG("camera error %d", err); g_failed = true; }
static void on_session(void*, ACameraCaptureSession*) {}
static ACameraDevice_StateCallbacks g_devCb = {NULL, on_disconnected, on_error};
static ACameraCaptureSession_stateCallbacks g_sesCb = {NULL, on_session, on_session, on_session};
static AImageReader_ImageListener g_listener = {NULL, on_image};

static void close_camera() {
    if (g_session) { ACameraCaptureSession_stopRepeating(g_session); ACameraCaptureSession_close(g_session); g_session = NULL; }
    if (g_request) { ACaptureRequest_free(g_request); g_request = NULL; }
    if (g_target) { ACameraOutputTarget_free(g_target); g_target = NULL; }
    if (g_dev) { ACameraDevice_close(g_dev); g_dev = NULL; }
    if (g_outputs) { ACaptureSessionOutputContainer_free(g_outputs); g_outputs = NULL; }
    if (g_output) { ACaptureSessionOutput_free(g_output); g_output = NULL; }
    if (g_reader) { AImageReader_delete(g_reader); g_reader = NULL; }
    if (g_mgr) { ACameraManager_delete(g_mgr); g_mgr = NULL; }
}
// largest YUV output of this camera that is not wider than 1280
static bool best_size(const char* id, int* w, int* h) {
    ACameraMetadata* md = NULL;
    if (ACameraManager_getCameraCharacteristics(g_mgr, id, &md) != ACAMERA_OK) return false;
    ACameraMetadata_const_entry e; *w = *h = 0;
    if (ACameraMetadata_getConstEntry(md, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == ACAMERA_OK)
        for (uint32_t i = 0; i + 3 < e.count; i += 4) {
            const int fmt = e.data.i32[i], cw = e.data.i32[i + 1], ch = e.data.i32[i + 2], input = e.data.i32[i + 3];
            if (fmt == AIMAGE_FORMAT_YUV_420_888 && !input && cw <= 1280 && cw * ch > *w * *h) { *w = cw; *h = ch; }
        }
    ACameraMetadata_free(md);
    return *w > 0;
}
// Quest vendor tags: camera_source 0 = a headset (passthrough) camera, position 0 = left, 1 = right
static int meta_tag(const char* id, uint32_t tag) {
    ACameraMetadata* md = NULL; int v = -1;
    if (ACameraManager_getCameraCharacteristics(g_mgr, id, &md) != ACAMERA_OK) return -1;
    ACameraMetadata_const_entry e;
    if (ACameraMetadata_getConstEntry(md, tag, &e) == ACAMERA_OK && e.count > 0)
        v = e.type == ACAMERA_TYPE_BYTE ? (int)e.data.u8[0] : e.type == ACAMERA_TYPE_INT32 ? e.data.i32[0] : -1;
    ACameraMetadata_free(md);
    return v;
}
static int camera_rank(const char* id) {                          // higher is better; 0 = never use
    const int source = meta_tag(id, 0x80004d00u), position = meta_tag(id, 0x80004d01u);
    LOG("camera %s: source=%d position=%d", id, source, position);
    if (source == 0) return position == 0 ? 4 : 3;
    if (!strcmp(id, "50")) return 2;                              // known headset camera ids, if the tags can't be read
    if (!strcmp(id, "51")) return 1;
    return 0;                                                     // e.g. camera 1: opens fine but only gives black frames
}
static bool open_camera() {
    g_mgr = ACameraManager_create();
    ACameraIdList* ids = NULL;
    if (!g_mgr || ACameraManager_getCameraIdList(g_mgr, &ids) != ACAMERA_OK || !ids) { LOG("no camera list"); return false; }
    int w = 0, h = 0; bool opened = false;
    std::vector<int> rank((size_t)ids->numCameras, 0);
    for (int i = 0; i < ids->numCameras; i++) rank[(size_t)i] = camera_rank(ids->cameraIds[i]);
    for (int want = 4; want > 0 && !opened; want--)
        for (int i = 0; i < ids->numCameras && !opened; i++) {
            const char* id = ids->cameraIds[i];
            if (rank[(size_t)i] != want || !best_size(id, &w, &h)) continue;
            camera_status_t s = ACameraManager_openCamera(g_mgr, id, &g_devCb, &g_dev);
            LOG("open camera %s (%dx%d): %d%s", id, w, h, s, s == ACAMERA_ERROR_PERMISSION_DENIED ? " PERMISSION DENIED" : "");
            opened = s == ACAMERA_OK && g_dev;
        }
    if (!opened) LOG("no headset camera could be opened");
    ACameraManager_deleteCameraIdList(ids);
    if (!opened) return false;
    ANativeWindow* win = NULL;
    if (AImageReader_new(w, h, AIMAGE_FORMAT_YUV_420_888, 4, &g_reader) != AMEDIA_OK) return false;
    AImageReader_setImageListener(g_reader, &g_listener);
    if (AImageReader_getWindow(g_reader, &win) != AMEDIA_OK) return false;
    bool ok = ACaptureSessionOutputContainer_create(&g_outputs) == ACAMERA_OK
        && ACaptureSessionOutput_create(win, &g_output) == ACAMERA_OK
        && ACaptureSessionOutputContainer_add(g_outputs, g_output) == ACAMERA_OK
        && ACameraOutputTarget_create(win, &g_target) == ACAMERA_OK
        && ACameraDevice_createCaptureRequest(g_dev, TEMPLATE_PREVIEW, &g_request) == ACAMERA_OK
        && ACaptureRequest_addTarget(g_request, g_target) == ACAMERA_OK
        && ACameraDevice_createCaptureSession(g_dev, g_outputs, &g_sesCb, &g_session) == ACAMERA_OK
        && ACameraCaptureSession_setRepeatingRequest(g_session, NULL, 1, &g_request, NULL) == ACAMERA_OK;
    if (!ok) LOG("could not start the camera stream");
    return ok;
}

// ---- Quest only opens the headset cameras with horizonos.permission.HEADSET_CAMERA, and the app has to ask the user for it
static const char* HEADSET_CAMERA = "horizonos.permission.HEADSET_CAMERA";
static bool have_permission(JNIEnv* env, jobject activity) {     // true if granted; otherwise shows the system prompt
    jclass cls = env->GetObjectClass(activity);
    jmethodID check = env->GetMethodID(cls, "checkSelfPermission", "(Ljava/lang/String;)I");
    if (!check) { env->ExceptionClear(); return true; }          // cannot tell: let openCamera decide
    jstring headset = env->NewStringUTF(HEADSET_CAMERA);
    const jint state = env->CallIntMethod(activity, check, headset);
    if (env->ExceptionCheck()) { env->ExceptionClear(); env->DeleteLocalRef(headset); return true; }
    bool ok = state == 0;                                        // PackageManager.PERMISSION_GRANTED
    if (!ok) {
        jmethodID ask = env->GetMethodID(cls, "requestPermissions", "([Ljava/lang/String;I)V");
        jclass str = env->FindClass("java/lang/String");
        if (ask && str) {
            jobjectArray names = env->NewObjectArray(2, str, NULL);
            jstring camera = env->NewStringUTF("android.permission.CAMERA");
            env->SetObjectArrayElement(names, 0, headset); env->SetObjectArrayElement(names, 1, camera);
            env->CallVoidMethod(activity, ask, names, 7001);
            env->DeleteLocalRef(camera); env->DeleteLocalRef(names);
            LOG("asked for headset camera permission; press the camera button again after allowing it");
        }
        if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    }
    env->DeleteLocalRef(headset);
    return ok;
}

// ---- QR decoding on its own thread, so the preview and the game keep running
static JavaVM* g_vm; static jclass g_scanner; static jmethodID g_scan; static std::thread g_thread;
static bool find_scanner(JNIEnv* env, jobject context) {
    if (g_scanner) return true;
    env->GetJavaVM(&g_vm);
    jclass cc = env->GetObjectClass(context);
    jmethodID gl = env->GetMethodID(cc, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = gl ? env->CallObjectMethod(context, gl) : NULL;
    if (!loader || env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    jclass lc = env->GetObjectClass(loader);
    jmethodID load = env->GetMethodID(lc, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jstring name = env->NewStringUTF("com.manateeworks.BarcodeScanner");
    jclass found = (jclass)env->CallObjectMethod(loader, load, name);
    if (!found || env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    g_scan = env->GetStaticMethodID(found, "MWBscanGrayscaleImage", "([BII)[B");
    if (!g_scan) { env->ExceptionClear(); return false; }
    g_scanner = (jclass)env->NewGlobalRef(found);
    return true;
}
static void decode_loop() {
    JNIEnv* env = NULL;
    if (g_vm->AttachCurrentThread(&env, NULL) != JNI_OK) return;
    std::vector<unsigned char> pic; unsigned seen = 0; int w = 0, h = 0, tries = 0;
    while (g_run && !g_found) {
        bool got = false;
        { std::lock_guard<std::mutex> l(g_lock); if (g_frameNo != seen) { pic = g_frame; w = g_w; h = g_h; seen = g_frameNo; got = true; } }
        if (!got) { usleep(20000); continue; }
        jbyteArray in = env->NewByteArray((jsize)pic.size());
        if (!in) { env->ExceptionClear(); break; }
        env->SetByteArrayRegion(in, 0, (jsize)pic.size(), (const jbyte*)pic.data());
        jbyteArray out = (jbyteArray)env->CallStaticObjectMethod(g_scanner, g_scan, in, w, h);
        if (env->ExceptionCheck()) { env->ExceptionClear(); out = NULL; }
        tries++;
        if (out) {
            const jsize n = env->GetArrayLength(out);
            if (n > 0) {
                std::lock_guard<std::mutex> l(g_lock);
                g_result.resize((size_t)n); env->GetByteArrayRegion(out, 0, n, (jbyte*)g_result.data());
                g_found = true;
                LOG("code read: %d bytes after %d frames", n, tries);
            }
            env->DeleteLocalRef(out);
        }
        env->DeleteLocalRef(in);
        usleep(50000);
    }
    g_vm->DetachCurrentThread();
}

// ---- after the image picker (a 2D window) has closed, ask Horizon OS to bring the VR activity back to the front, so that other 2D
// windows that reappeared with the picker may be tucked away again. debug.qvr.refocus = 0 turns this off.
static bool g_picking = false; static int g_refocusIn = 0;
static bool jni_failed(JNIEnv* env, const char* what) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe(); env->ExceptionClear(); LOG("refocus: %s failed", what);
    return true;
}
static void come_to_front(JNIEnv* env, jobject activity) {
    char v[PROP_VALUE_MAX]; v[0] = 0;
    if (__system_property_get("debug.qvr.refocus", v) > 0 && v[0] == '0') return;
    jclass actClass = env->GetObjectClass(activity);
    jclass intentClass = env->FindClass("android/content/Intent");
    if (jni_failed(env, "finding Intent") || !intentClass) return;
    jmethodID init = env->GetMethodID(intentClass, "<init>", "(Landroid/content/Context;Ljava/lang/Class;)V");
    jmethodID category = env->GetMethodID(intentClass, "addCategory", "(Ljava/lang/String;)Landroid/content/Intent;");
    jmethodID flags = env->GetMethodID(intentClass, "addFlags", "(I)Landroid/content/Intent;");
    jmethodID start = env->GetMethodID(actClass, "startActivity", "(Landroid/content/Intent;)V");
    if (jni_failed(env, "finding methods") || !init || !category || !flags || !start) return;
    jobject intent = env->NewObject(intentClass, init, activity, actClass);
    if (jni_failed(env, "creating the intent") || !intent) return;
    jstring vr = env->NewStringUTF("com.oculus.intent.category.VR");
    env->CallObjectMethod(intent, category, vr);
    env->CallObjectMethod(intent, flags, 0x20000000 | 0x00020000);   // SINGLE_TOP | REORDER_TO_FRONT: reuse this activity
    env->CallVoidMethod(activity, start, intent);
    if (!jni_failed(env, "startActivity")) LOG("refocus: asked to bring the VR activity to the front");
    // also move our task to the front (needs REORDER_TASKS, added by the patcher)
    jmethodID service = env->GetMethodID(actClass, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jmethodID taskId = env->GetMethodID(actClass, "getTaskId", "()I");
    jstring name = env->NewStringUTF("activity");
    jobject am = service ? env->CallObjectMethod(activity, service, name) : NULL;
    if (!jni_failed(env, "getSystemService") && am && taskId) {
        jmethodID move = env->GetMethodID(env->GetObjectClass(am), "moveTaskToFront", "(II)V");
        const jint id = env->CallIntMethod(activity, taskId);
        if (move && !jni_failed(env, "getTaskId")) { env->CallVoidMethod(am, move, id, 0); jni_failed(env, "moveTaskToFront"); }
    }
    env->DeleteLocalRef(name); env->DeleteLocalRef(vr); env->DeleteLocalRef(intent);
}

// ---- state machine, run once per frame on the GL thread
static bool g_active = false, g_handled = false, g_clickArmed = false; static double g_start;
// The game clears menu_hit_button in the same step in which it starts waiting, so remember the button while it is still held.
static int g_lastButton = -1;
static void stop_scan() {
    g_run = false;
    if (g_thread.joinable()) g_thread.join();
    close_camera();
    g_active = false; g_handled = true;
}
void qcam_update(JNIEnv* env, jobject context) {
    if (!find_game()) return;
    if (g_picking && *g_state != WAITING_STATE) { g_picking = false; g_refocusIn = 40; }        // picker done: ask soon, then once more
    if (g_refocusIn > 0) { --g_refocusIn; if ((g_refocusIn == 37 || g_refocusIn == 0) && env && context) come_to_front(env, context); }
    if (!g_active) {
        if (*g_state != WAITING_STATE) { if (*g_button >= 0) g_lastButton = *g_button; g_handled = false; return; }
        if (g_handled) return;
        const int button = g_lastButton; g_lastButton = -1;
        LOG("game is waiting for a card (button %d)", button);
        if (button != 1) { g_handled = true; g_picking = button == 2; return; }            // button 2: the image picker handles it
        g_found = false; g_failed = false; g_frameNo = g_shownNo = 0; g_clickArmed = false; g_start = now_s();
        g_active = true;
        if (env && context && !have_permission(env, context)) { stop_scan(); g_pickerFinished(0); return; }
        if (!env || !context || !find_scanner(env, context) || !open_camera()) {
            LOG("camera scan not possible; returning to the menu");
            stop_scan(); g_pickerFinished(0); return;
        }
        g_run = true; g_thread = std::thread(decode_loop);
        LOG("scanning (click to cancel)");
        return;
    }
    if (*g_state != WAITING_STATE) { stop_scan(); return; }
    if (g_found) {
        std::vector<unsigned char> res;
        { std::lock_guard<std::mutex> l(g_lock); res = g_result; }
        stop_scan();
        g_scanFinished(res.data(), (int)res.size());              // same calls, same order as Mekorama.scan_image_file()
        g_pickerFinished(1);
        return;
    }
    const double t = now_s() - g_start;
    if (*g_mouse == 0 && t > 0.7) g_clickArmed = true;
    if (g_failed || t > TIMEOUT_S || (g_clickArmed && *g_mouse != 0)) {
        LOG("scan %s", g_failed ? "failed" : t > TIMEOUT_S ? "timed out" : "cancelled");
        stop_scan(); g_pickerFinished(0);                          // the game's own "picker cancelled" path
    }
}
bool qcam_preview(const unsigned char** gray, int* w, int* h, bool* fresh) {
    if (!g_active) return false;
    std::lock_guard<std::mutex> l(g_lock);
    if (g_frameNo == 0) return false;
    *fresh = g_frameNo != g_shownNo;
    if (*fresh) { g_shown = g_frame; g_shownNo = g_frameNo; }
    *gray = g_shown.data(); *w = g_w; *h = g_h;
    return true;
}
