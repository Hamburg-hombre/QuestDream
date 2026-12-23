// 32-bit OpenXR feasibility test: can this process reach Quest's OpenXR runtime?
#include <jni.h>
#include <android/log.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define XR_USE_PLATFORM_ANDROID
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

static std::string g_out;

static void say(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    __android_log_print(ANDROID_LOG_INFO, "XRTEST", "%s", buf);
    g_out += buf;
    g_out += "\n";
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_example_xrtest_MainActivity_runTest(JNIEnv* env, jobject /*thiz*/, jobject activity) {
    g_out.clear();
#if defined(__aarch64__)
    say("Process ABI: arm64-v8a (64-bit), pointer size %d", (int)sizeof(void*));
#elif defined(__arm__)
    say("Process ABI: armeabi-v7a (32-bit), pointer size %d", (int)sizeof(void*));
#else
    say("Process ABI: other, pointer size %d", (int)sizeof(void*));
#endif

    JavaVM* vm = nullptr;
    env->GetJavaVM(&vm);
    jobject act = env->NewGlobalRef(activity);

    // 1. Android loader init (finds the OpenXR runtime on this device)
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    XrResult r = xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                                       (PFN_xrVoidFunction*)&initLoader);
    say("1. get xrInitializeLoaderKHR: result %d", (int)r);
    if (XR_SUCCEEDED(r) && initLoader) {
        XrLoaderInitInfoAndroidKHR li = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        li.applicationVM = vm;
        li.applicationContext = act;
        r = initLoader((const XrLoaderInitInfoBaseHeaderKHR*)&li);
        say("2. xrInitializeLoaderKHR: result %d", (int)r);
    } else {
        say("RESULT: FAIL at step 1 (loader init function missing)");
        return env->NewStringUTF(g_out.c_str());
    }

    // 3. Ask the runtime which extensions it offers
    uint32_t n = 0;
    r = xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr);
    say("3. extension count: %u (result %d)", n, (int)r);
    bool hasGles = false, hasAndroid = false;
    if (XR_SUCCEEDED(r) && n > 0) {
        std::vector<XrExtensionProperties> ex(n, {XR_TYPE_EXTENSION_PROPERTIES});
        r = xrEnumerateInstanceExtensionProperties(nullptr, n, &n, ex.data());
        for (auto& e : ex) {
            if (!strcmp(e.extensionName, "XR_KHR_opengl_es_enable")) hasGles = true;
            if (!strcmp(e.extensionName, "XR_KHR_android_create_instance")) hasAndroid = true;
        }
        say("   has XR_KHR_opengl_es_enable: %d, has XR_KHR_android_create_instance: %d",
            (int)hasGles, (int)hasAndroid);
    } else {
        say("RESULT: FAIL at step 3 (no runtime reachable from this process)");
        return env->NewStringUTF(g_out.c_str());
    }

    // 4. Create an instance
    XrInstanceCreateInfoAndroidKHR ai = {XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    ai.applicationVM = vm;
    ai.applicationActivity = act;
    std::vector<const char*> exts;
    if (hasAndroid) exts.push_back("XR_KHR_android_create_instance");
    if (hasGles) exts.push_back("XR_KHR_opengl_es_enable");

    XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = hasAndroid ? (const void*)&ai : nullptr;
    strncpy(ci.applicationInfo.applicationName, "xrtest", XR_MAX_APPLICATION_NAME_SIZE - 1);
    strncpy(ci.applicationInfo.engineName, "xrtest", XR_MAX_ENGINE_NAME_SIZE - 1);
    ci.applicationInfo.applicationVersion = 1;
    ci.applicationInfo.engineVersion = 1;
    ci.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
    ci.enabledExtensionCount = (uint32_t)exts.size();
    ci.enabledExtensionNames = exts.data();

    XrInstance inst = XR_NULL_HANDLE;
    r = xrCreateInstance(&ci, &inst);
    say("4. xrCreateInstance: result %d", (int)r);
    if (XR_FAILED(r)) {
        say("RESULT: FAIL at step 4 (instance creation)");
        return env->NewStringUTF(g_out.c_str());
    }

    XrInstanceProperties ip = {XR_TYPE_INSTANCE_PROPERTIES};
    if (XR_SUCCEEDED(xrGetInstanceProperties(inst, &ip))) {
        say("   runtime: %s (v%u.%u.%u)", ip.runtimeName,
            (unsigned)XR_VERSION_MAJOR(ip.runtimeVersion),
            (unsigned)XR_VERSION_MINOR(ip.runtimeVersion),
            (unsigned)XR_VERSION_PATCH(ip.runtimeVersion));
    }

    // 5. Find the headset
    XrSystemGetInfo si = {XR_TYPE_SYSTEM_GET_INFO};
    si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XrSystemId sys = XR_NULL_SYSTEM_ID;
    r = xrGetSystem(inst, &si, &sys);
    say("5. xrGetSystem: result %d", (int)r);
    if (XR_SUCCEEDED(r)) {
        XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES};
        if (XR_SUCCEEDED(xrGetSystemProperties(inst, sys, &sp))) {
            say("   system: %s, tracking orientation=%d position=%d", sp.systemName,
                (int)sp.trackingProperties.orientationTracking,
                (int)sp.trackingProperties.positionTracking);
        }
        say("RESULT: PASS (this ABI can use Quest OpenXR)");
    } else {
        say("RESULT: PARTIAL (instance works, no headset system found)");
    }
    xrDestroyInstance(inst);
    return env->NewStringUTF(g_out.c_str());
}
