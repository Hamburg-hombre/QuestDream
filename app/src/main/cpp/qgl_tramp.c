// Pass-through trampolines for the GL functions the game imports that qgl.cpp does not override.
// 32-bit ARM only. Tail-jumps to the real libGLESv2.so with all registers/stack untouched.
#if defined(__arm__)
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
static const char* const g_names[] = {
    "glAttachShader",
    "glBindRenderbuffer",
    "glClearColor",
    "glCompileShader",
    "glCreateProgram",
    "glCreateShader",
    "glDeleteBuffers",
    "glDeleteFramebuffers",
    "glDeleteRenderbuffers",
    "glDeleteTextures",
    "glDisableVertexAttribArray",
    "glEnableVertexAttribArray",
    "glFramebufferRenderbuffer",
    "glGenBuffers",
    "glGenFramebuffers",
    "glGenRenderbuffers",
    "glGenTextures",
    "glGetError",
    "glGetProgramInfoLog",
    "glGetProgramiv",
    "glGetShaderInfoLog",
    "glGetShaderiv",
    "glGetUniformLocation",
    "glLinkProgram",
    "glReadPixels",
    "glRenderbufferStorage",
    "glUniform3fv",
    "glUniformMatrix4fv",
};
#define N_FUNCS ((int)(sizeof(g_names) / sizeof(g_names[0])))
static void* g_real[N_FUNCS];
static void* g_lib;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void qgl_missing(void) {}
__attribute__((visibility("hidden")))
void* qgl_resolve(int idx) {
    pthread_mutex_lock(&g_lock);
    if (!g_lib) g_lib = dlopen("libGLESv2.so", RTLD_NOW);
    if (!g_real[idx]) { g_real[idx] = g_lib ? dlsym(g_lib, g_names[idx]) : 0; if (!g_real[idx]) g_real[idx] = (void*)qgl_missing; }
    void* r = g_real[idx];
    pthread_mutex_unlock(&g_lock);
    return r;
}
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glAttachShader\n.type glAttachShader, %function\n"
    "glAttachShader:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #0\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glAttachShader, .-glAttachShader\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glBindRenderbuffer\n.type glBindRenderbuffer, %function\n"
    "glBindRenderbuffer:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #1\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glBindRenderbuffer, .-glBindRenderbuffer\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glClearColor\n.type glClearColor, %function\n"
    "glClearColor:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #2\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glClearColor, .-glClearColor\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glCompileShader\n.type glCompileShader, %function\n"
    "glCompileShader:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #3\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glCompileShader, .-glCompileShader\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glCreateProgram\n.type glCreateProgram, %function\n"
    "glCreateProgram:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #4\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glCreateProgram, .-glCreateProgram\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glCreateShader\n.type glCreateShader, %function\n"
    "glCreateShader:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #5\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glCreateShader, .-glCreateShader\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glDeleteBuffers\n.type glDeleteBuffers, %function\n"
    "glDeleteBuffers:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #6\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glDeleteBuffers, .-glDeleteBuffers\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glDeleteFramebuffers\n.type glDeleteFramebuffers, %function\n"
    "glDeleteFramebuffers:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #7\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glDeleteFramebuffers, .-glDeleteFramebuffers\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glDeleteRenderbuffers\n.type glDeleteRenderbuffers, %function\n"
    "glDeleteRenderbuffers:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #8\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glDeleteRenderbuffers, .-glDeleteRenderbuffers\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glDeleteTextures\n.type glDeleteTextures, %function\n"
    "glDeleteTextures:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #9\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glDeleteTextures, .-glDeleteTextures\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glDisableVertexAttribArray\n.type glDisableVertexAttribArray, %function\n"
    "glDisableVertexAttribArray:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #10\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glDisableVertexAttribArray, .-glDisableVertexAttribArray\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glEnableVertexAttribArray\n.type glEnableVertexAttribArray, %function\n"
    "glEnableVertexAttribArray:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #11\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glEnableVertexAttribArray, .-glEnableVertexAttribArray\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glFramebufferRenderbuffer\n.type glFramebufferRenderbuffer, %function\n"
    "glFramebufferRenderbuffer:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #12\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glFramebufferRenderbuffer, .-glFramebufferRenderbuffer\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGenBuffers\n.type glGenBuffers, %function\n"
    "glGenBuffers:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #13\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGenBuffers, .-glGenBuffers\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGenFramebuffers\n.type glGenFramebuffers, %function\n"
    "glGenFramebuffers:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #14\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGenFramebuffers, .-glGenFramebuffers\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGenRenderbuffers\n.type glGenRenderbuffers, %function\n"
    "glGenRenderbuffers:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #15\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGenRenderbuffers, .-glGenRenderbuffers\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGenTextures\n.type glGenTextures, %function\n"
    "glGenTextures:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #16\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGenTextures, .-glGenTextures\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGetError\n.type glGetError, %function\n"
    "glGetError:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #17\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGetError, .-glGetError\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGetProgramInfoLog\n.type glGetProgramInfoLog, %function\n"
    "glGetProgramInfoLog:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #18\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGetProgramInfoLog, .-glGetProgramInfoLog\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGetProgramiv\n.type glGetProgramiv, %function\n"
    "glGetProgramiv:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #19\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGetProgramiv, .-glGetProgramiv\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGetShaderInfoLog\n.type glGetShaderInfoLog, %function\n"
    "glGetShaderInfoLog:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #20\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGetShaderInfoLog, .-glGetShaderInfoLog\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGetShaderiv\n.type glGetShaderiv, %function\n"
    "glGetShaderiv:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #21\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGetShaderiv, .-glGetShaderiv\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glGetUniformLocation\n.type glGetUniformLocation, %function\n"
    "glGetUniformLocation:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #22\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glGetUniformLocation, .-glGetUniformLocation\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glLinkProgram\n.type glLinkProgram, %function\n"
    "glLinkProgram:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #23\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glLinkProgram, .-glLinkProgram\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glReadPixels\n.type glReadPixels, %function\n"
    "glReadPixels:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #24\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glReadPixels, .-glReadPixels\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glRenderbufferStorage\n.type glRenderbufferStorage, %function\n"
    "glRenderbufferStorage:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #25\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glRenderbufferStorage, .-glRenderbufferStorage\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glUniform3fv\n.type glUniform3fv, %function\n"
    "glUniform3fv:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #26\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glUniform3fv, .-glUniform3fv\n");
__asm__(
    ".arm\n.text\n.align 2\n"
    ".global glUniformMatrix4fv\n.type glUniformMatrix4fv, %function\n"
    "glUniformMatrix4fv:\n"
    "    push {r0, r1, r2, r3, r4, lr}\n"
    "    mov r0, #27\n"
    "    bl qgl_resolve\n"
    "    mov r12, r0\n"
    "    pop {r0, r1, r2, r3, r4, lr}\n"
    "    bx r12\n"
    ".size glUniformMatrix4fv, .-glUniformMatrix4fv\n");
#endif  // __arm__
