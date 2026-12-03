/* imports.c -- .so import resolution for libjniproxy.so (FF Dimensions)
 *
 * Copyright (C) 2021 fgsfds, Andy Nguyen
 *
 * This software may be modified and distributed under the terms
 * of the MIT license.  See the LICENSE file for details.
 *
 * The Micro3D engine self-contains its C++ runtime (no _Znwm/__cxa_throw/
 * __cxa_guard imports), so libjniproxy.so resolves against a single module.
 * The dynamic imports are: a libc subset (shimmed where bionic/newlib differ),
 * GLES1 fixed-function (mesa libGLESv1_CM) plus a few FBO entry points
 * (libGLESv2), OpenSL ES (our opensles.c shim) and libm. Note the engine reads
 * the OBB itself, so there is NO AAsset / NDK asset import here.
 */

#define _GNU_SOURCE // vasprintf and friends

#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <wchar.h>
#include <errno.h>
#include <sys/time.h>
#include <GLES/gl.h>
#include <EGL/egl.h>
#include <switch.h>

#include "config.h"
#include "so_util.h"
#include "util.h"
#include "libc_shim.h"
#include "opensles.h"

// FBO entry points live only in libGLESv2, which can't be linked next to
// libGLESv1_CM (duplicate common GL symbols), so resolve them at runtime via
// eglGetProcAddress. The engine only binds/checks the default framebuffer.
typedef void (*PFN_BindFramebuffer)(GLenum, GLuint);
typedef GLenum (*PFN_CheckFramebufferStatus)(GLenum);
typedef void (*PFN_DeleteFbo)(GLsizei, const GLuint *);

#ifdef __SWITCH2__
// desktop GL has no ETC1 format, but ETC1 data is valid ETC2 RGB8
static void glCompressedTexImage2D_etc2(GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                        GLsizei height, GLint border, GLsizei size, const void *data) {
  if (internalformat == 0x8D64) // GL_ETC1_RGB8_OES
    internalformat = 0x9274;    // GL_COMPRESSED_RGB8_ETC2
  glCompressedTexImage2D(target, level, internalformat, width, height, border, size, data);
}
#endif

static void *resolve_gl(const char *core, const char *oes) {
  void *p = (void *)eglGetProcAddress(core);
  if (!p && oes)
    p = (void *)eglGetProcAddress(oes);
  return p;
}

static void glBindFramebuffer_wrap(GLenum target, GLuint fb) {
  static PFN_BindFramebuffer f = NULL;
  if (!f) f = (PFN_BindFramebuffer)resolve_gl("glBindFramebuffer", "glBindFramebufferOES");
  if (f) f(target, fb);
}
static GLenum glCheckFramebufferStatus_wrap(GLenum target) {
  static PFN_CheckFramebufferStatus f = NULL;
  if (!f) f = (PFN_CheckFramebufferStatus)resolve_gl("glCheckFramebufferStatus", "glCheckFramebufferStatusOES");
  return f ? f(target) : 0x8CD5 /*GL_FRAMEBUFFER_COMPLETE*/;
}
static void glDeleteFramebuffers_wrap(GLsizei n, const GLuint *fbs) {
  static PFN_DeleteFbo f = NULL;
  if (!f) f = (PFN_DeleteFbo)resolve_gl("glDeleteFramebuffers", "glDeleteFramebuffersOES");
  if (f) f(n, fbs);
}
static void glDeleteRenderbuffers_wrap(GLsizei n, const GLuint *rbs) {
  static PFN_DeleteFbo f = NULL;
  if (!f) f = (PFN_DeleteFbo)resolve_gl("glDeleteRenderbuffers", "glDeleteRenderbuffersOES");
  if (f) f(n, rbs);
}

extern uintptr_t __cxa_atexit;
extern uintptr_t __stack_chk_fail;
// __errno() is declared by <errno.h> (newlib: int *__errno(void))

// ---------------------------------------------------------------------------
// pthread wrappers: bionic statically zero-inits its opaque mutex/cond types,
// so we lazily back them with newlib objects stashed in the caller's slot
// ---------------------------------------------------------------------------

int pthread_mutex_init_fake(pthread_mutex_t **uid, const int *mutexattr) {
  pthread_mutex_t *m = calloc(1, sizeof(pthread_mutex_t));
  if (!m) return -1;
  const int recursive = (mutexattr && *mutexattr == 1);
  int ret;
  if (recursive) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    ret = pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
  } else {
    ret = pthread_mutex_init(m, NULL);
  }
  if (ret != 0) { free(m); return -1; }
  *uid = m;
  return 0;
}

int pthread_mutex_lock_fake(pthread_mutex_t **uid) {
  int ret = 0;
  if (!*uid) ret = pthread_mutex_init_fake(uid, NULL);
  else if ((uintptr_t)*uid == 0x4000) { int attr = 1; ret = pthread_mutex_init_fake(uid, &attr); }
  if (ret < 0) return ret;
  return pthread_mutex_lock(*uid);
}

int pthread_mutex_unlock_fake(pthread_mutex_t **uid) {
  int ret = 0;
  if (!*uid) ret = pthread_mutex_init_fake(uid, NULL);
  else if ((uintptr_t)*uid == 0x4000) { int attr = 1; ret = pthread_mutex_init_fake(uid, &attr); }
  if (ret < 0) return ret;
  return pthread_mutex_unlock(*uid);
}

int pthread_cond_init_fake(pthread_cond_t **cnd, const int *condattr) {
  (void)condattr;
  pthread_cond_t *c = calloc(1, sizeof(pthread_cond_t));
  if (!c) return -1;
  *c = (pthread_cond_t)PTHREAD_COND_INITIALIZER;
  if (pthread_cond_init(c, NULL) < 0) { free(c); return -1; }
  *cnd = c;
  return 0;
}

int pthread_cond_broadcast_fake(pthread_cond_t **cnd) {
  if (!*cnd && pthread_cond_init_fake(cnd, NULL) < 0) return -1;
  return pthread_cond_broadcast(*cnd);
}

int pthread_cond_wait_fake(pthread_cond_t **cnd, pthread_mutex_t **mtx) {
  if (!*cnd && pthread_cond_init_fake(cnd, NULL) < 0) return -1;
  if (!*mtx && pthread_mutex_init_fake(mtx, NULL) < 0) return -1;
  return pthread_cond_wait(*cnd, *mtx);
}

int pthread_once_fake(volatile int *once_control, void (*init_routine)(void)) {
  if (!once_control || !init_routine) return -1;
  if (__sync_lock_test_and_set(once_control, 1) == 0)
    (*init_routine)();
  return 0;
}

// engine threads must also get tpidr_el0 pointed at a stack-guard block before
// they run any guarded engine code (the engine reads its canary from
// tpidr_el0 + 0x28; see tls_setup_guard)
typedef struct { void *(*entry)(void *); void *arg; } ThreadStart;

static void *thread_trampoline(void *p) {
  ThreadStart ts = *(ThreadStart *)p;
  free(p);
  tls_setup_guard();
  return ts.entry(ts.arg);
}

int pthread_create_fake(pthread_t *thread, const void *unused, void *entry, void *arg) {
  (void)unused;
  ThreadStart *ts = malloc(sizeof(*ts));
  if (!ts)
    return -1;
  ts->entry = (void *(*)(void *))entry;
  ts->arg = arg;
  return pthread_create(thread, NULL, thread_trampoline, ts);
}

// ---------------------------------------------------------------------------
// small misc shims
// ---------------------------------------------------------------------------

static int getpid_fake(void) { return 1; }
static int sched_yield_fake(void) { svcSleepThread(0); return 0; }

// The engine drives its whole mode machine off clock_gettime deltas, but
// devkitPro newlib's clock_gettime returns -1 (failure) on Switch, leaving the
// timespec full of garbage -- so the game freezes on a blank boot frame.
// Back it with the always-available monotonic system tick and write tv_sec /
// tv_nsec as two explicit int64s (the bionic arm64 timespec layout), so it can
// never disagree with newlib's struct definition.
int clock_gettime_fake(int clk, void *tp) {
  (void)clk;
  uint64_t ns = armTicksToNs(armGetSystemTick());
  int64_t *t = (int64_t *)tp;
  if (t) {
    t[0] = (int64_t)(ns / 1000000000ull); // tv_sec
    t[1] = (int64_t)(ns % 1000000000ull); // tv_nsec
  }
  return 0;
}

static void sincos_fake(double x, double *s, double *c) {
  *s = sin(x);
  *c = cos(x);
}

// import table -------------------------------------------------------------

DynLibFunction dynlib_functions[] = {
  // C runtime / fortify / bionic misc
  { "__sF", (uintptr_t)&fake_sF },
  { "__cxa_atexit", (uintptr_t)&__cxa_atexit },
  { "__cxa_finalize", (uintptr_t)&ret0 },
  { "__errno", (uintptr_t)&__errno },
  { "__stack_chk_fail", (uintptr_t)&__stack_chk_fail },
  { "__memcpy_chk", (uintptr_t)&__memcpy_chk_fake },
  { "__memmove_chk", (uintptr_t)&__memmove_chk_fake },
  { "__strcat_chk", (uintptr_t)&__strcat_chk_fake },
  { "__strcpy_chk", (uintptr_t)&__strcpy_chk_fake },
  { "__strlen_chk", (uintptr_t)&__strlen_chk_fake },
  { "__vsnprintf_chk", (uintptr_t)&__vsnprintf_chk_fake },
  { "__vsprintf_chk", (uintptr_t)&__vsprintf_chk_fake },
  { "__system_property_get", (uintptr_t)&__system_property_get_fake },
  { "android_set_abort_message", (uintptr_t)&android_set_abort_message_fake },
  { "getauxval", (uintptr_t)&getauxval_fake },
  { "syscall", (uintptr_t)&syscall_fake },
  { "dl_iterate_phdr", (uintptr_t)&so_dl_iterate_phdr },
  { "openlog", (uintptr_t)&ret0 },
  { "closelog", (uintptr_t)&ret0 },
  { "syslog", (uintptr_t)&ret0 },
  { "abort", (uintptr_t)&abort },
  { "exit", (uintptr_t)&exit },

  // memory
  { "malloc", (uintptr_t)&malloc },
  { "calloc", (uintptr_t)&calloc },
  { "realloc", (uintptr_t)&realloc },
  { "free", (uintptr_t)&free },
  { "posix_memalign", (uintptr_t)&posix_memalign_fake },

  // mem/str
  { "memchr", (uintptr_t)&memchr },
  { "memcpy", (uintptr_t)&memcpy },
  { "memmove", (uintptr_t)&memmove },
  { "memset", (uintptr_t)&memset },
  { "strcat", (uintptr_t)&strcat },
  { "strchr", (uintptr_t)&strchr },
  { "strcmp", (uintptr_t)&strcmp },
  { "strcpy", (uintptr_t)&strcpy },
  { "strlen", (uintptr_t)&strlen },
  { "strncmp", (uintptr_t)&strncmp },
  { "strstr", (uintptr_t)&strstr },
  { "qsort", (uintptr_t)&qsort },
  { "rand", (uintptr_t)&rand },
  { "srand", (uintptr_t)&srand },

  // printf family (fortified vsnprintf/vsprintf cover the engine's formatting)
  { "vasprintf", (uintptr_t)&vasprintf },

  // math
  { "acosf", (uintptr_t)&acosf },
  { "atan2f", (uintptr_t)&atan2f },
  { "atanf", (uintptr_t)&atanf },
  { "cosf", (uintptr_t)&cosf },
  { "exp", (uintptr_t)&exp },
  { "expf", (uintptr_t)&expf },
  { "ldexp", (uintptr_t)&ldexp },
  { "ldexpf", (uintptr_t)&ldexpf },
  { "log", (uintptr_t)&log },
  { "logf", (uintptr_t)&logf },
  { "powf", (uintptr_t)&powf },
  { "sin", (uintptr_t)&sin },
  { "sinf", (uintptr_t)&sinf },
  { "sincos", (uintptr_t)&sincos_fake },
  { "sincosf", (uintptr_t)&sincosf_fake },
  { "tanf", (uintptr_t)&tanf },

  // time
  { "clock_gettime", (uintptr_t)&clock_gettime_fake },
  { "gmtime", (uintptr_t)&gmtime },
  { "time", (uintptr_t)&time },
  { "usleep", (uintptr_t)&usleep },

  // stdio (over the fake bionic __sF and buffered fopen)
  { "fopen", (uintptr_t)&fopen_fake },
  { "fclose", (uintptr_t)&fclose_fake },
  { "fread", (uintptr_t)&fread_fake },
  { "fwrite", (uintptr_t)&fwrite_fake },
  { "fseek", (uintptr_t)&fseek_fake },
  { "ftell", (uintptr_t)&ftell },
  { "fgetpos", (uintptr_t)&fgetpos },
  { "fflush", (uintptr_t)&fflush_fake },
  { "fprintf", (uintptr_t)&fprintf_fake },
  { "fputc", (uintptr_t)&fputc_fake },
  { "vfprintf", (uintptr_t)&vfprintf_fake },

  // pthread
  { "pthread_create", (uintptr_t)&pthread_create_fake },
  { "pthread_join", (uintptr_t)&pthread_join },
  { "pthread_key_create", (uintptr_t)&pthread_key_create },
  { "pthread_key_delete", (uintptr_t)&pthread_key_delete },
  { "pthread_getspecific", (uintptr_t)&pthread_getspecific },
  { "pthread_setspecific", (uintptr_t)&pthread_setspecific },
  { "pthread_once", (uintptr_t)&pthread_once_fake },
  { "pthread_mutex_lock", (uintptr_t)&pthread_mutex_lock_fake },
  { "pthread_mutex_unlock", (uintptr_t)&pthread_mutex_unlock_fake },
  { "pthread_cond_broadcast", (uintptr_t)&pthread_cond_broadcast_fake },
  { "pthread_cond_wait", (uintptr_t)&pthread_cond_wait_fake },
  { "pthread_rwlock_rdlock", (uintptr_t)&pthread_rwlock_rdlock_fake },
  { "pthread_rwlock_wrlock", (uintptr_t)&pthread_rwlock_wrlock_fake },
  { "pthread_rwlock_unlock", (uintptr_t)&pthread_rwlock_unlock_fake },

  // misc extras
  { "getpid", (uintptr_t)&getpid_fake },
  { "sched_yield", (uintptr_t)&sched_yield_fake },

  // GLES1 fixed-function pipeline (mesa libGLESv1_CM)
  { "glAlphaFunc", (uintptr_t)&glAlphaFunc },
  { "glBindTexture", (uintptr_t)&glBindTexture },
  { "glBlendFunc", (uintptr_t)&glBlendFunc },
  { "glColor4f", (uintptr_t)&glColor4f },
  { "glColorPointer", (uintptr_t)&glColorPointer },
#ifdef __SWITCH2__
  { "glCompressedTexImage2D", (uintptr_t)&glCompressedTexImage2D_etc2 },
#else
  { "glCompressedTexImage2D", (uintptr_t)&glCompressedTexImage2D },
#endif
  { "glDeleteTextures", (uintptr_t)&glDeleteTextures },
  { "glDepthFunc", (uintptr_t)&glDepthFunc },
  { "glDepthMask", (uintptr_t)&glDepthMask },
  { "glDisable", (uintptr_t)&glDisable },
  { "glDisableClientState", (uintptr_t)&glDisableClientState },
  { "glEnable", (uintptr_t)&glEnable },
  { "glEnableClientState", (uintptr_t)&glEnableClientState },
  { "glFinish", (uintptr_t)&glFinish },
  { "glFlush", (uintptr_t)&glFlush },
  { "glFogf", (uintptr_t)&glFogf },
  { "glFogfv", (uintptr_t)&glFogfv },
  { "glGenTextures", (uintptr_t)&glGenTextures },
  { "glGetError", (uintptr_t)&glGetError },
  { "glGetString", (uintptr_t)&glGetString },
  { "glIsTexture", (uintptr_t)&glIsTexture },
  { "glLineWidth", (uintptr_t)&glLineWidth },
  { "glLoadIdentity", (uintptr_t)&glLoadIdentity },
  { "glLoadMatrixf", (uintptr_t)&glLoadMatrixf },
  { "glMatrixMode", (uintptr_t)&glMatrixMode },
  { "glNormalPointer", (uintptr_t)&glNormalPointer },
  { "glPopMatrix", (uintptr_t)&glPopMatrix },
  { "glPushMatrix", (uintptr_t)&glPushMatrix },
  { "glScissor", (uintptr_t)&glScissor },
  { "glTexCoordPointer", (uintptr_t)&glTexCoordPointer },
  { "glTexEnvfv", (uintptr_t)&glTexEnvfv },
  { "glTexEnvi", (uintptr_t)&glTexEnvi },
  { "glTexParameteri", (uintptr_t)&glTexParameteri },
  { "glTranslatef", (uintptr_t)&glTranslatef },
  { "glVertexPointer", (uintptr_t)&glVertexPointer },
  { "glClear", (uintptr_t)&glClear },
  { "glClearColor", (uintptr_t)&glClearColor },
  { "glDrawArrays", (uintptr_t)&glDrawArrays },
  { "glDrawElements", (uintptr_t)&glDrawElements },
  { "glTexImage2D", (uintptr_t)&glTexImage2D },
  { "glViewport", (uintptr_t)&glViewport },

  // OES/GLES2 framebuffer objects, resolved at runtime via eglGetProcAddress
  { "glBindFramebuffer", (uintptr_t)&glBindFramebuffer_wrap },
  { "glCheckFramebufferStatus", (uintptr_t)&glCheckFramebufferStatus_wrap },
  { "glDeleteFramebuffers", (uintptr_t)&glDeleteFramebuffers_wrap },
  { "glDeleteRenderbuffers", (uintptr_t)&glDeleteRenderbuffers_wrap },

  // OpenSL ES (minimal SDL2-backed shim, see opensles.c)
  { "slCreateEngine", (uintptr_t)&slCreateEngine },
  #define SL_IID(n) { "SL_IID_" #n, (uintptr_t)&SL_IID_##n }
  SL_IID(ANDROIDSIMPLEBUFFERQUEUE), SL_IID(BUFFERQUEUE),
  SL_IID(ENGINE), SL_IID(PLAY), SL_IID(VOLUME),
  #undef SL_IID
};

size_t dynlib_numfunctions = sizeof(dynlib_functions) / sizeof(*dynlib_functions);

void ffd_resolve_imports(so_module *mod) {
  so_relocate(mod);
  so_resolve(mod, dynlib_functions, dynlib_numfunctions, 1);
}
