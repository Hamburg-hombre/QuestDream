// Assembly trampolines for GVR functions that are NOT overridden: log (rate-limited) and tail-jump
// to the real libgvr.so with all argument registers and the stack untouched. 32-bit ARM only.
#if defined(__arm__)
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <android/log.h>
static const char* const g_names[] = {
    "gvr_buffer_spec_create",
    "gvr_buffer_spec_destroy",
    "gvr_buffer_spec_set_color_format",
    "gvr_buffer_spec_set_depth_stencil_format",
    "gvr_buffer_spec_set_samples",
    "gvr_buffer_spec_set_size",
    "gvr_buffer_viewport_create",
    "gvr_buffer_viewport_destroy",
    "gvr_buffer_viewport_list_create",
    "gvr_buffer_viewport_list_destroy",
    "gvr_controller_create_and_init",
    "gvr_controller_get_default_options",
    "gvr_controller_pause",
    "gvr_controller_resume",
    "gvr_controller_state_create",
    "gvr_controller_state_get_accel",
    "gvr_controller_state_get_gyro",
    "gvr_frame_bind_buffer",
    "gvr_frame_unbind",
    "gvr_get_time_point_now",
    "gvr_get_user_prefs",
    "gvr_pause_tracking",
    "gvr_refresh_viewer_profile",
    "gvr_resume_tracking",
    "gvr_swap_chain_acquire_frame",
    "gvr_swap_chain_destroy",
    "gvr_user_prefs_get_controller_handedness",
};
#define N_FUNCS ((int)(sizeof(g_names) / sizeof(g_names[0])))
static void* g_real[N_FUNCS];
static unsigned g_count[N_FUNCS];
static void* g_lib;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void qvr_missing(void) {}

__attribute__((visibility("hidden")))
void* qvr_resolve(int idx, const uint32_t* saved) {
    pthread_mutex_lock(&g_lock);
    if (!g_lib) g_lib = dlopen("libgvr.so", RTLD_NOW);
    if (!g_real[idx]) {
        g_real[idx] = g_lib ? dlsym(g_lib, g_names[idx]) : 0;
        if (!g_real[idx]) {
            __android_log_print(ANDROID_LOG_ERROR, "QVR", "MISSING real symbol %s", g_names[idx]);
            g_real[idx] = (void*)qvr_missing;
        }
    }
    unsigned c = ++g_count[idx];
    void* real = g_real[idx];
    pthread_mutex_unlock(&g_lock);
    if (c <= 3) {
        __android_log_print(ANDROID_LOG_INFO, "QVR", "fwd #%u %s(0x%x, 0x%x, 0x%x, 0x%x)", c, g_names[idx],
                            saved[0], saved[1], saved[2], saved[3]);
    }
    return real;
}
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_spec_create\n"
    ".type gvr_buffer_spec_create, %function\n"
    "gvr_buffer_spec_create:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #0\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_spec_create, .-gvr_buffer_spec_create\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_spec_destroy\n"
    ".type gvr_buffer_spec_destroy, %function\n"
    "gvr_buffer_spec_destroy:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #1\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_spec_destroy, .-gvr_buffer_spec_destroy\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_spec_set_color_format\n"
    ".type gvr_buffer_spec_set_color_format, %function\n"
    "gvr_buffer_spec_set_color_format:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #2\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_spec_set_color_format, .-gvr_buffer_spec_set_color_format\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_spec_set_depth_stencil_format\n"
    ".type gvr_buffer_spec_set_depth_stencil_format, %function\n"
    "gvr_buffer_spec_set_depth_stencil_format:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #3\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_spec_set_depth_stencil_format, .-gvr_buffer_spec_set_depth_stencil_format\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_spec_set_samples\n"
    ".type gvr_buffer_spec_set_samples, %function\n"
    "gvr_buffer_spec_set_samples:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #4\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_spec_set_samples, .-gvr_buffer_spec_set_samples\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_spec_set_size\n"
    ".type gvr_buffer_spec_set_size, %function\n"
    "gvr_buffer_spec_set_size:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #5\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_spec_set_size, .-gvr_buffer_spec_set_size\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_viewport_create\n"
    ".type gvr_buffer_viewport_create, %function\n"
    "gvr_buffer_viewport_create:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #6\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_viewport_create, .-gvr_buffer_viewport_create\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_viewport_destroy\n"
    ".type gvr_buffer_viewport_destroy, %function\n"
    "gvr_buffer_viewport_destroy:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #7\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_viewport_destroy, .-gvr_buffer_viewport_destroy\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_viewport_list_create\n"
    ".type gvr_buffer_viewport_list_create, %function\n"
    "gvr_buffer_viewport_list_create:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #8\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_viewport_list_create, .-gvr_buffer_viewport_list_create\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_buffer_viewport_list_destroy\n"
    ".type gvr_buffer_viewport_list_destroy, %function\n"
    "gvr_buffer_viewport_list_destroy:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #9\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_buffer_viewport_list_destroy, .-gvr_buffer_viewport_list_destroy\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_create_and_init\n"
    ".type gvr_controller_create_and_init, %function\n"
    "gvr_controller_create_and_init:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #10\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_create_and_init, .-gvr_controller_create_and_init\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_get_default_options\n"
    ".type gvr_controller_get_default_options, %function\n"
    "gvr_controller_get_default_options:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #11\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_get_default_options, .-gvr_controller_get_default_options\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_pause\n"
    ".type gvr_controller_pause, %function\n"
    "gvr_controller_pause:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #12\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_pause, .-gvr_controller_pause\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_resume\n"
    ".type gvr_controller_resume, %function\n"
    "gvr_controller_resume:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #13\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_resume, .-gvr_controller_resume\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_state_create\n"
    ".type gvr_controller_state_create, %function\n"
    "gvr_controller_state_create:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #14\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_state_create, .-gvr_controller_state_create\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_state_get_accel\n"
    ".type gvr_controller_state_get_accel, %function\n"
    "gvr_controller_state_get_accel:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #15\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_state_get_accel, .-gvr_controller_state_get_accel\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_controller_state_get_gyro\n"
    ".type gvr_controller_state_get_gyro, %function\n"
    "gvr_controller_state_get_gyro:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #16\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_controller_state_get_gyro, .-gvr_controller_state_get_gyro\n");

__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_frame_unbind\n"
    ".type gvr_frame_unbind, %function\n"
    "gvr_frame_unbind:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #18\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_frame_unbind, .-gvr_frame_unbind\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_get_time_point_now\n"
    ".type gvr_get_time_point_now, %function\n"
    "gvr_get_time_point_now:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #19\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_get_time_point_now, .-gvr_get_time_point_now\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_get_user_prefs\n"
    ".type gvr_get_user_prefs, %function\n"
    "gvr_get_user_prefs:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #20\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_get_user_prefs, .-gvr_get_user_prefs\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_pause_tracking\n"
    ".type gvr_pause_tracking, %function\n"
    "gvr_pause_tracking:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #21\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_pause_tracking, .-gvr_pause_tracking\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_refresh_viewer_profile\n"
    ".type gvr_refresh_viewer_profile, %function\n"
    "gvr_refresh_viewer_profile:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #22\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_refresh_viewer_profile, .-gvr_refresh_viewer_profile\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_resume_tracking\n"
    ".type gvr_resume_tracking, %function\n"
    "gvr_resume_tracking:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #23\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_resume_tracking, .-gvr_resume_tracking\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_swap_chain_acquire_frame\n"
    ".type gvr_swap_chain_acquire_frame, %function\n"
    "gvr_swap_chain_acquire_frame:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #24\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_swap_chain_acquire_frame, .-gvr_swap_chain_acquire_frame\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_swap_chain_destroy\n"
    ".type gvr_swap_chain_destroy, %function\n"
    "gvr_swap_chain_destroy:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #25\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_swap_chain_destroy, .-gvr_swap_chain_destroy\n");
__asm__(
    ".arm\n"
    ".text\n"
    ".align 2\n"
    ".global gvr_user_prefs_get_controller_handedness\n"
    ".type gvr_user_prefs_get_controller_handedness, %function\n"
    "gvr_user_prefs_get_controller_handedness:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #26\n"
    "    mov r1, sp\n"
    "    bl qvr_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size gvr_user_prefs_get_controller_handedness, .-gvr_user_prefs_get_controller_handedness\n");
#endif  // __arm__
