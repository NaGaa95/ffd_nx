/* main.c -- FF Dimensions Switch wrapper entry point
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "saltynx.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <EGL/egl.h>
#include <switch.h>
#include <SDL2/SDL.h>
#include <GLES/gl.h>

#include "config.h"
#include "util.h"
#include "error.h"
#include "so_util.h"
#include "imports.h"
#include "jni_fake.h"
#include "obb.h"
#include "gfx.h"
#include "opensles.h"
#include "nx2_platform.h"

static void *heap_so_base = NULL;
static size_t heap_so_limit = 0;

so_module game_mod;

void ffd_resolve_imports(so_module *mod);

// provide a replacement heap init so the newlib heap is separate from the .so
void __libnx_initheap(void) {
  void *addr;
  size_t size = 0, fake_heap_size = 0;
  size_t mem_available = 0, mem_used = 0;

  if (envHasHeapOverride()) {
    addr = envGetHeapOverrideAddr();
    size = envGetHeapOverrideSize();
  } else {
    svcGetInfo(&mem_available, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&mem_used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    if (mem_available > mem_used + 0x200000)
      size = (mem_available - mem_used - 0x200000) & ~0x1FFFFF;
    if (size == 0)
      size = 0x2000000 * 16;
    Result rc = svcSetHeapSize(&addr, size);
    if (R_FAILED(rc))
      diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
  }

  // the engine loads its whole ~200 MB pack into RAM via newlib malloc, so give
  // newlib the bulk and reserve a fixed slice for the .so image
  size_t so_reserve = 384 * 1024 * 1024;
  if (so_reserve > size / 2)
    so_reserve = size / 2;

  extern char *fake_heap_start;
  extern char *fake_heap_end;
  fake_heap_size  = size - so_reserve;
  fake_heap_start = (char *)addr;
  fake_heap_end   = (char *)addr + fake_heap_size;

  heap_so_base = (char *)addr + fake_heap_size;
  heap_so_base = (void *)ALIGN_MEM((uintptr_t)heap_so_base, 0x1000);
  heap_so_limit = (char *)addr + size - (char *)heap_so_base;
}

static void check_syscalls(void) {
#ifdef __SWITCH2__
  if (!nx2CanMapCode())
    fatal_error("Code mapping is unavailable.\nStart kaiHEN's Homebrew Menu by holding R while launching a game.");
#else
  if (!envIsSyscallHinted(0x77))
    fatal_error("svcMapProcessCodeMemory is unavailable.");
  if (!envIsSyscallHinted(0x78))
    fatal_error("svcUnmapProcessCodeMemory is unavailable.");
  if (!envIsSyscallHinted(0x73))
    fatal_error("svcSetProcessMemoryPermission is unavailable.");
  if (envGetOwnProcessHandle() == INVALID_HANDLE)
    fatal_error("Own process handle is unavailable.");
#endif
}

static void check_data(void) {
  struct stat st;
  const char *files[] = { SO_NAME, OBB_NAME };
  for (unsigned i = 0; i < sizeof(files) / sizeof(*files); i++)
    if (stat(files[i], &st) < 0)
      fatal_error("Could not find\n%s.\nCheck your data files.", files[i]);
}

static void set_screen_size(int w, int h) {
#ifdef __SWITCH2__
  if (w <= 0 || h <= 0 || w > NX2_MAX_WIDTH || h > NX2_MAX_HEIGHT) {
    nx2ModeSize(&screen_width, &screen_height);
#else
  if (w <= 0 || h <= 0 || w > 1920 || h > 1080) {
    if (appletGetOperationMode() == AppletOperationMode_Console) {
      screen_width = 1920;
      screen_height = 1080;
    } else {
      screen_width = 1280;
      screen_height = 720;
    }
#endif
  } else {
    screen_width = w;
    screen_height = h;
  }
}

// ---------------------------------------------------------------------------
// EGL / GLES1 context on the default NWindow
// ---------------------------------------------------------------------------

#ifdef __SWITCH2__
// the Switch 2's Mesa has no OpenGL ES 1: the fixed-function renderer runs on a GL compatibility context
#define GLES1_EGL_API EGL_OPENGL_API
#define GLES1_EGL_BIT EGL_OPENGL_BIT
#else
#define GLES1_EGL_API EGL_OPENGL_ES_API
#define GLES1_EGL_BIT EGL_OPENGL_ES_BIT
#endif

static EGLDisplay s_display = EGL_NO_DISPLAY;
static EGLContext s_context = EGL_NO_CONTEXT;
static EGLSurface s_surface = EGL_NO_SURFACE;

static int egl_init(void) {
  s_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!s_display) { debugPrintf("egl: no display\n"); return 0; }
  eglInitialize(s_display, NULL, NULL);
  if (!eglBindAPI(GLES1_EGL_API)) { debugPrintf("egl: bindAPI failed\n"); return 0; }

  // FF Dimensions' chooser asks for RGBA8 + depth16; RGBA8/D24 is a superset.
  const EGLint cfg_attr[] = {
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
    EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8,
    EGL_RENDERABLE_TYPE, GLES1_EGL_BIT,
    EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
    EGL_NONE
  };
  EGLConfig config;
  EGLint num = 0;
  if (!eglChooseConfig(s_display, cfg_attr, &config, 1, &num) || num < 1) {
    debugPrintf("egl: no config\n");
    return 0;
  }

  NWindow *win = nwindowGetDefault();
  nwindowSetDimensions(win, screen_width, screen_height);
  s_surface = eglCreateWindowSurface(s_display, config, win, NULL);
  if (!s_surface) { debugPrintf("egl: no surface\n"); return 0; }

  const EGLint ctx_attr[] = {
    EGL_CONTEXT_CLIENT_VERSION, 1,
#ifdef __SWITCH2__
    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT,
#endif
    EGL_NONE
  };
  s_context = eglCreateContext(s_display, config, EGL_NO_CONTEXT, ctx_attr);
  if (!s_context) { debugPrintf("egl: no context\n"); return 0; }

  eglMakeCurrent(s_display, s_surface, s_surface, s_context);
  eglSwapInterval(s_display, 2); // 60Hz panel / 2 = the engine's 30fps target
  return 1;
}

static void egl_deinit(void) {
  if (s_display == EGL_NO_DISPLAY)
    return;
  eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  if (s_context) eglDestroyContext(s_display, s_context);
  if (s_surface) eglDestroySurface(s_display, s_surface);
  eglTerminate(s_display);
  s_display = EGL_NO_DISPLAY;
}

// ---------------------------------------------------------------------------
// engine entry points (the MainActivity native methods, JNI-mangled)
// ---------------------------------------------------------------------------

#define JNI_SYM(m) "Java_com_square_1enix_android_1googleplay_ffl_1gp_MainActivity_" m

static int  (*e_init)(void *env, void *thiz);
static void (*e_render)(void *env, void *thiz);
static void (*e_resume)(void *env, void *thiz);
static void (*e_pause)(void *env, void *thiz);
static void (*e_quit)(void *env, void *thiz);
static void (*e_glrelease)(void *env, void *thiz);
static void (*e_resetTouch)(void *env, void *thiz);
static void (*e_sizeChange)(void *env, void *thiz, int w, int h);
static void (*e_touch)(void *env, void *thiz, int type, int index, float x, float y);

static void resolve_entry_points(void) {
  e_init       = (void *)so_find_addr_rx(&game_mod, JNI_SYM("init"));
  e_render     = (void *)so_find_addr_rx(&game_mod, JNI_SYM("render"));
  e_resume     = (void *)so_find_addr_rx(&game_mod, JNI_SYM("resume"));
  e_pause      = (void *)so_find_addr_rx(&game_mod, JNI_SYM("pause"));
  e_quit       = (void *)so_try_find_addr_rx(&game_mod, JNI_SYM("quit"));
  e_glrelease  = (void *)so_try_find_addr_rx(&game_mod, JNI_SYM("glrelease"));
  e_resetTouch = (void *)so_try_find_addr_rx(&game_mod, JNI_SYM("resetTouch"));
  e_sizeChange = (void *)so_find_addr_rx(&game_mod, JNI_SYM("sizeChange"));
  e_touch      = (void *)so_find_addr_rx(&game_mod, JNI_SYM("touch"));
}

static void *thiz;

// touch types (MainActivity.<clinit>): NONE=-1, DOWN=0, MOVE=1, UP=2
#define T_DOWN 0
#define T_MOVE 1
#define T_UP   2

// input: physical buttons emit synthetic touches on the game's on-screen
// "Fix"-mode controls (set Menu -> Config -> Controls -> Fix in game).

static PadState pad;

static float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

// a touch point; the stable id only separates BEGAN from MOVED across frames --
// the engine takes a dense slot index (0/1) and tracks just two pointers
typedef struct { int id; float x, y; } TPoint;

static TPoint old_pts[2];
static int old_pn = 0;

static float cur_x, cur_y;
static int cur_active = 0; // right-stick pointer shown/usable

#define ADD_PT(cond, id_, px, py) do { \
    if ((cond) && np < 8) { pts[np].id = (id_); \
      pts[np].x = clampf(px, 0, screen_width); \
      pts[np].y = clampf(py, 0, screen_height); np++; } } while (0)

static void update_input(void) {
  padUpdate(&pad);
  const u64 d = padGetButtons(&pad);

  // B / - feed the engine's getKeyEvent BACK bit (0x2)
  jni_set_keys((d & (HidNpadButton_B | HidNpadButton_Minus)) ? 0x2 : 0);

  HidAnalogStickState ls = padGetStickPos(&pad, 0);
  HidAnalogStickState rs = padGetStickPos(&pad, 1);
  const int DZ = (int)(0.4f * 32767.0f);
  int left  = (d & HidNpadButton_Left)  || ls.x < -DZ;
  int right = (d & HidNpadButton_Right) || ls.x >  DZ;
  int up    = (d & HidNpadButton_Up)    || ls.y >  DZ;
  int dn    = (d & HidNpadButton_Down)  || ls.y < -DZ;

  // right stick drives a latched cursor for menu pointing
  const float dead = 0.18f * 32767.0f;
  if (rs.x * rs.x + rs.y * rs.y > dead * dead) {
    if (!cur_active) { cur_active = 1; cur_x = screen_width * 0.5f; cur_y = screen_height * 0.5f; }
    const float speed = (config.cursor_speed > 0 ? config.cursor_speed : 32) * (screen_height / 720.0f);
    cur_x = clampf(cur_x + (rs.x / 32767.0f) * speed, 0, screen_width);
    cur_y = clampf(cur_y - (rs.y / 32767.0f) * speed, 0, screen_height);
  }

  // build the current touch points: real fingers first, then mapped controls
  TPoint pts[8];
  int np = 0;
  HidTouchScreenState st = {0};
  int nt = hidGetTouchScreenStates(&st, 1) ? st.count : 0;
  if (nt > 0 || left || right || up || dn)
    cur_active = 0; // a real touch or field movement drops cursor mode
  for (int i = 0; i < nt; i++)
    ADD_PT(1, 1 + i, st.touches[i].x * (screen_width / 1280.0f),
                     st.touches[i].y * (screen_height / 720.0f));

  ADD_PT(left,  5, 0.08125f * screen_width, 0.71507f * screen_height);
  ADD_PT(right, 6, 0.29688f * screen_width, 0.71507f * screen_height);
  ADD_PT(up,    7, 0.18229f * screen_width, 0.51654f * screen_height);
  ADD_PT(dn,    8, 0.18229f * screen_width, 0.90074f * screen_height);
  ADD_PT(d & (HidNpadButton_X | HidNpadButton_Plus), 9,
         0.88125f * screen_width, 0.06802f * screen_height); // Triangle / menu
  int a = (d & HidNpadButton_A) != 0;
  if (cur_active) ADD_PT(a, 4, cur_x, cur_y);                          // A taps cursor
  else ADD_PT(a, 10, 0.00104f * screen_width, 0.00184f * screen_height); // A = Cross

  // hand the engine its two pointer slots, deciding BEGAN/MOVED/ENDED by id
  int cur_n = np > 2 ? 2 : np;
  int oid[2] = { old_pn > 0 ? old_pts[0].id : 0, old_pn > 1 ? old_pts[1].id : 0 };
  int slot = 0;
  for (int n = 0; n < cur_n; n++) {
    int action = T_DOWN;
    for (int m = 0; m < old_pn; m++)
      if (pts[n].id == oid[m]) { action = T_MOVE; oid[m] = 0; break; }
    e_touch(fake_env, thiz, action, slot++, pts[n].x, pts[n].y);
  }
  for (int m = 0; m < old_pn && slot < 2; m++)
    if (oid[m] != 0)
      e_touch(fake_env, thiz, T_UP, slot++, old_pts[m].x, old_pts[m].y);

  for (int n = 0; n < cur_n; n++) old_pts[n] = pts[n];
  old_pn = cur_n;
}

// draw the virtual pointer as a small crosshair using scissored clears, so we
// need no extra GL state setup on top of whatever the engine left bound
static void draw_cursor(void) {
  if (!cur_active)
    return;
  const int cx = (int)cur_x;
  const int cy_gl = screen_height - (int)cur_y; // GL origin is bottom-left
  glEnable(GL_SCISSOR_TEST);
  // black outline then white center
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glScissor(cx - 7, cy_gl - 1, 14, 3); glClear(GL_COLOR_BUFFER_BIT);
  glScissor(cx - 1, cy_gl - 7, 3, 14); glClear(GL_COLOR_BUFFER_BIT);
  glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
  glScissor(cx - 6, cy_gl, 12, 1);     glClear(GL_COLOR_BUFFER_BIT);
  glScissor(cx, cy_gl - 6, 1, 12);     glClear(GL_COLOR_BUFFER_BIT);
  glDisable(GL_SCISSOR_TEST);
}

int main(void) {
  saltynx_start();
  atexit(saltynx_stop);
  cpu_boost(1);

  if (read_config(CONFIG_NAME) != 0)
    write_config(CONFIG_NAME);

  check_syscalls();
  check_data();
  set_screen_size(config.screen_width, config.screen_height);

  plInitialize(PlServiceType_User);
  gfx_init();

  // SDL is used as a library (audio only); tell it main is already running
  SDL_SetMainReady();
  if (SDL_Init(SDL_INIT_AUDIO) < 0)
    debugPrintf("SDL_Init(audio) failed: %s\n", SDL_GetError());

  if (!egl_init())
    fatal_error("Failed to create an OpenGL ES context.");

  if (so_load(&game_mod, SO_NAME, heap_so_base, heap_so_limit) < 0)
    fatal_error("Could not load\n%s.", SO_NAME);

  ffd_resolve_imports(&game_mod);

  // resolve the entry points while the symbol table is still accessible --
  // so_finalize maps the code RX and locks load_base out
  resolve_entry_points();
  if (!e_init || !e_render || !e_resume || !e_sizeChange || !e_touch)
    fatal_error("Could not resolve FF Dimensions engine entry points.");

  so_finalize(&game_mod);
  so_flush_caches(&game_mod);

  // the engine reads its stack-protector canary from tpidr_el0 + 0x28
  tls_setup_guard();

  so_execute_init_array(&game_mod);
  so_free_temp(&game_mod);

  jni_init();
  thiz = jni_make_thiz();

  if (obb_open(OBB_NAME) < 0)
    fatal_error("Could not open\n%s.\nCheck your data files.", OBB_NAME);

  // startup order from MainActivity: sizeChange -> init (called each frame until
  // it returns 0) -> resume
  e_sizeChange(fake_env, thiz, screen_width, screen_height);
  for (int i = 0; i < 600; i++) {
    if (e_init(fake_env, thiz) == 0)
      break;
    eglSwapBuffers(s_display, s_surface);
  }
  e_resume(fake_env, thiz);
  if (e_resetTouch) e_resetTouch(fake_env, thiz);

  padConfigureInput(8, HidNpadStyleSet_NpadStandard);
  padInitializeAny(&pad);
  hidInitializeTouchScreen();

  int boot_frames = 0;
  while (appletMainLoop() && !jni_quit_requested) {
    update_input();
    e_render(fake_env, thiz);
    draw_cursor();
    eglSwapBuffers(s_display, s_surface);

    if (boot_frames < 10 && ++boot_frames == 10)
      cpu_boost(0);
  }

  if (e_pause) e_pause(fake_env, thiz);
  if (e_quit)  e_quit(fake_env, thiz);

  opensles_shutdown();
  egl_deinit();
  obb_close();
  plExit();

  extern void NX_NORETURN __libnx_exit(int rc);
  __libnx_exit(0);
  return 0;
}
