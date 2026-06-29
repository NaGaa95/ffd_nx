/* jni_fake.c -- fake JNI environment for the Micro3D engine (libjniproxy.so)
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 *
 * FF Dimensions' engine caches the JNIEnv + MainActivity class and drives
 * everything that used to be Java through static/instance method callbacks:
 * data loading (loadAsset reads the OBB, loadRawResource* reads res/raw),
 * font/texture rasterisation (drawFont/loadTexture), input (getKeyEvent),
 * timing (getCurrentFrame), save files and a pile of store/cloud stubs. We
 * provide a functional JNIEnv so all of those resolve to native C here.
 */

#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <switch.h>

#include "config.h"
#include "util.h"
#include "jni_fake.h"
#include "obb.h"
#include "gfx.h"

#define JNI_OK 0
#define JNI_VERSION_1_6 0x00010006

// getPackFileName()/getOBBFileName() must match Android exactly
// (<package>.<versionCode>.main.obb); loadAsset hardcodes "main.obb", so the
// engine uses these strings for something else (the pack key path).
#define FFD_PACKAGE "com.square_enix.android_googleplay.ffl_gp"
#define FFD_VERCODE "116"

typedef uint64_t juint;

// ---------------------------------------------------------------------------
// fake object model
// ---------------------------------------------------------------------------

enum {
  TAG_OBJECT = 0x4f424a31, // 'OBJ1'  heap object (freeable)
  TAG_STRING = 0x53545231, // 'STR1'
  TAG_OBJARR = 0x4f415231, // 'OAR1'
  TAG_PRIARR = 0x50415231, // 'PAR1'
  TAG_ID     = 0x4d494431, // 'MID1'  pooled, never freed
  TAG_CLASS  = 0x434c5331, // 'CLS1'  singleton, never freed
};

typedef struct { uint32_t tag; char label[64]; } FakeObject;
typedef struct { uint32_t tag; char *utf; } FakeString;
typedef struct { uint32_t tag; int len; void **items; } FakeObjArray;
typedef struct { uint32_t tag; int len; int elem_size; void *data; } FakePriArray;
typedef struct { uint32_t tag; char name[64]; char sig[96]; } FakeID;

volatile int jni_quit_requested = 0;

// ---------------------------------------------------------------------------
// local reference registry: the engine brackets its asset loads with
// DeleteLocalRef / Push+PopLocalFrame, which we honour so refs don't accumulate
// ---------------------------------------------------------------------------

#define MAX_LOCALS 16384
#define MAX_FRAMES 64
static void *locals[MAX_LOCALS];
static int locals_top = 0;
static int frames[MAX_FRAMES];
static int frame_top = 0;
static Mutex locals_lock;

static void *reg_local(void *ref) {
  if (ref) {
    mutexLock(&locals_lock);
    if (locals_top < MAX_LOCALS)
      locals[locals_top++] = ref;
    else
      debugPrintf("JNI: local ref table full, leaking %p\n", ref);
    mutexUnlock(&locals_lock);
  }
  return ref;
}

static void free_ref(void *ref) {
  if (!ref)
    return;
  switch (*(uint32_t *)ref) {
    case TAG_STRING: { FakeString *s = ref; free(s->utf); free(s); break; }
    case TAG_PRIARR: { FakePriArray *a = ref; free(a->data); free(a); break; }
    case TAG_OBJARR: { FakeObjArray *a = ref; free(a->items); free(a); break; }
    case TAG_OBJECT: free(ref); break;
    default: break; // TAG_ID / TAG_CLASS are never freed
  }
}

static void delete_local(void *ref) {
  if (!ref)
    return;
  mutexLock(&locals_lock);
  for (int i = locals_top - 1; i >= 0; i--) {
    if (locals[i] == ref) {
      locals[i] = locals[--locals_top];
      free_ref(ref);
      break;
    }
  }
  mutexUnlock(&locals_lock);
}

// ---------------------------------------------------------------------------
// fake object constructors
// ---------------------------------------------------------------------------

void *jni_make_string(const char *utf) {
  FakeString *s = calloc(1, sizeof(*s));
  s->tag = TAG_STRING;
  s->utf = strdup(utf ? utf : "");
  return reg_local(s);
}

// adopt an existing buffer as a primitive array (no copy)
static void *make_pri_array_adopt(void *data, int len, int elem_size) {
  FakePriArray *a = calloc(1, sizeof(*a));
  a->tag = TAG_PRIARR;
  a->len = len;
  a->elem_size = elem_size;
  a->data = data;
  return reg_local(a);
}

static void *byte_array_copy(const void *src, int len) {
  char *buf = malloc(len ? len : 1);
  if (!buf)
    return NULL;
  if (src && len)
    memcpy(buf, src, len);
  return make_pri_array_adopt(buf, len, 1);
}

static void *byte_array_from_string(const char *s) {
  return byte_array_copy(s, (int)strlen(s));
}

static const char *obj_str(void *jstr) {
  FakeString *s = jstr;
  if (s && s->tag == TAG_STRING)
    return s->utf;
  return "";
}

// ---------------------------------------------------------------------------
// software keyboard (createEditText / getEditText)
// ---------------------------------------------------------------------------

static char g_edit_text[256] = "";

static int show_switch_keyboard(const char *initial) {
  SwkbdConfig swkbd;
  char out[sizeof(g_edit_text)];
  const char *start = initial ? initial : "";

  snprintf(out, sizeof(out), "%s", start);

  Result rc = swkbdCreate(&swkbd, 0);
  if (R_FAILED(rc)) {
    debugPrintf("swkbdCreate failed: 0x%x\n", rc);
    return 0;
  }

  swkbdConfigMakePresetDefault(&swkbd);
  swkbdConfigSetInitialText(&swkbd, out);
  swkbdConfigSetStringLenMax(&swkbd, (u32)sizeof(g_edit_text) - 1);

  rc = swkbdShow(&swkbd, out, sizeof(out));
  swkbdClose(&swkbd);

  if (R_SUCCEEDED(rc)) {
    snprintf(g_edit_text, sizeof(g_edit_text), "%s", out);
    return 1;
  }
  return 0;
}

// singletons (never freed)
static FakeObject *g_class = NULL;  // MainActivity class
static FakeObject *g_thiz = NULL;   // MainActivity instance

void *jni_make_thiz(void) {
  if (!g_thiz) {
    g_thiz = calloc(1, sizeof(*g_thiz));
    g_thiz->tag = TAG_CLASS;
    strcpy(g_thiz->label, "MainActivity");
  }
  return g_thiz;
}

static void *get_class(void) {
  if (!g_class) {
    g_class = calloc(1, sizeof(*g_class));
    g_class->tag = TAG_CLASS;
    strcpy(g_class->label, "MainActivityClass");
  }
  return g_class;
}

// ---------------------------------------------------------------------------
// method/field ID pool
// ---------------------------------------------------------------------------

#define MAX_IDS 256
static FakeID id_pool[MAX_IDS];
static int id_count = 0;

static FakeID *get_id(const char *name, const char *sig) {
  for (int i = 0; i < id_count; i++)
    if (!strcmp(id_pool[i].name, name) && !strcmp(id_pool[i].sig, sig))
      return &id_pool[i];
  if (id_count >= MAX_IDS) {
    debugPrintf("JNI: id pool exhausted (%s)\n", name);
    return &id_pool[0];
  }
  FakeID *id = &id_pool[id_count++];
  id->tag = TAG_ID;
  strncpy(id->name, name, sizeof(id->name) - 1);
  strncpy(id->sig, sig, sizeof(id->sig) - 1);
  return id;
}

// getKeyEvent() returns an OR-accumulator cleared on read. On Android only the
// BACK button feeds it (bit 0x2); main.c maps a Switch button to that.
static volatile int g_key_mask = 0;

void jni_set_keys(int mask) {
  g_key_mask = mask;
}

// getCurrentFrame() is a real millisecond clock; the engine uses deltas of it
// for animation timing.
static uint64_t now_ms(void) {
  return armTicksToNs(armGetSystemTick()) / 1000000ull;
}

// ---------------------------------------------------------------------------
// data loading helpers
// ---------------------------------------------------------------------------

static void *read_whole_file(const char *path, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return NULL;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz < 0) { fclose(f); return NULL; }
  void *buf = malloc(sz ? (size_t)sz : 1);
  if (!buf) { fclose(f); return NULL; }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  if (out_size)
    *out_size = got;
  return buf;
}

// res/raw resources the engine pulls by index (GetRawResourceID order), read
// from the game folder; extract res/raw/ from the apk next to main.obb
static const char *raw_resource_name(int index) {
  switch (index) {
    case 0: return "res/raw/moogle.png";
    case 1: return "res/raw/r_chocobo.png";
    case 2: return "res/raw/person.anmb2";
    default: return NULL;
  }
}

static void *load_raw_resource_buffer(int index) {
  const char *path = raw_resource_name(index);
  if (!path)
    return NULL;
  size_t size = 0;
  void *buf = read_whole_file(path, &size);
  if (!buf)
    return NULL;
  return make_pri_array_adopt(buf, (int)size, 1);
}

// the engine's own data directory (where saves land); the CWD is the game
// folder the NRO was launched from.
static const char *data_dir(void) {
  static char dir[256];
  if (!dir[0]) {
    if (!getcwd(dir, sizeof(dir)) || !dir[0])
      strcpy(dir, ".");
    size_t n = strlen(dir);
    if (n > 1 && dir[n - 1] == '/')
      dir[n - 1] = 0;
  }
  return dir;
}

// build a path inside the data dir for a save-file name
static void data_path(char *out, size_t out_size, const char *name) {
  // the engine passes bare filenames; ignore any leading slash
  while (*name == '/')
    name++;
  snprintf(out, out_size, "%s/%s", data_dir(), name);
}

static int create_save_file(const char *name, int size) {
  char path[512];
  data_path(path, sizeof(path), name);
  FILE *f = fopen(path, "rb");
  if (f) { fclose(f); return 1; } // keep existing saves intact
  f = fopen(path, "wb");
  if (!f) { debugPrintf("createSaveFile: cannot create %s\n", path); return 0; }
  static const char zeros[4096] = { 0 };
  for (int rem = size; rem > 0; ) {
    int n = rem > (int)sizeof(zeros) ? (int)sizeof(zeros) : rem;
    fwrite(zeros, 1, n, f);
    rem -= n;
  }
  fclose(f);
  return 1;
}

static int save_save_file(const char *name, FakePriArray *data) {
  if (!data || data->tag != TAG_PRIARR)
    return 0;
  char path[512];
  data_path(path, sizeof(path), name);
  FILE *f = fopen(path, "wb");
  if (!f) { debugPrintf("saveSaveFile: cannot write %s\n", path); return 0; }
  if (data->len > 0)
    fwrite(data->data, 1, (size_t)data->len, f);
  fclose(f);
  return 1;
}

static void *read_save_file(const char *name) {
  char path[512];
  data_path(path, sizeof(path), name);
  size_t size = 0;
  void *buf = read_whole_file(path, &size);
  if (!buf)
    return NULL;
  return make_pri_array_adopt(buf, (int)size, 1);
}

static int file_exists(const char *name) {
  char path[512];
  data_path(path, sizeof(path), name);
  FILE *f = fopen(path, "rb");
  if (f) { fclose(f); return 1; }
  return 0;
}

// ---------------------------------------------------------------------------
// MainActivity method dispatch (by name; static and instance share handlers)
// ---------------------------------------------------------------------------

static juint call_int(const char *name, va_list va) {
  // configuration / view
  if (!strcmp(name, "getLanguage"))  return (juint)config.language;
  if (!strcmp(name, "getKeyEvent")) {
    int m = g_key_mask;
    g_key_mask = 0; // cleared on read, like the Java field
    return (juint)m;
  }
  // the pack's XOR decode key (= sum("8162547865") & 0xFF); GetFileCode() is an
  // alias. Returning 0 leaves the pack undecoded -> garbage file count -> OOM.
  if (!strcmp(name, "getResourceMask") || !strcmp(name, "GetFileCode")) return 20;
  if (!strcmp(name, "getFontHeight")) {
    double size = va_arg(va, double); // jfloat promoted to double in varargs
    return (juint)gfx_font_height((int)(size > 0 ? size : 16));
  }
  if (!strcmp(name, "GetRawResourceID")) {
    int idx = va_arg(va, int);
    return (juint)((idx >= 0 && idx <= 2) ? idx : -1);
  }

  // save files
  if (!strcmp(name, "createSaveFile")) {
    const char *n = obj_str(va_arg(va, void *));
    int sz = va_arg(va, int);
    return (juint)create_save_file(n, sz);
  }
  if (!strcmp(name, "saveSaveFile")) {
    const char *n = obj_str(va_arg(va, void *));
    FakePriArray *d = va_arg(va, void *);
    return (juint)save_save_file(n, d);
  }
  if (!strcmp(name, "existFile") || !strcmp(name, "existDirectory")) {
    const char *n = obj_str(va_arg(va, void *));
    return (juint)file_exists(n);
  }
  if (!strcmp(name, "makeDirectory") || !strcmp(name, "makeFile"))
    return 1;

  // sound state (audio runs natively through OpenSL ES)
  if (!strcmp(name, "getSoundState")) { (void)va_arg(va, int); return 0; }

  // keyboard
  if (!strcmp(name, "isEditTextExec"))
    return 0; // the swkbd is modal, so it is never "in progress" on poll

  // download / file-check: the whole archive is present locally, so report a
  // finished, successful, no-op resource state
  if (!strcmp(name, "IsResourceDLSuccess")) return 1;
  if (!strcmp(name, "IsResourceDLError"))   return 0;
  if (!strcmp(name, "IsResourceDLExec"))    return 0;
  if (!strcmp(name, "IsResourceDLNowDownload")) return 0;
  if (!strcmp(name, "IsFileCheckExec"))     return 0;
  if (!strcmp(name, "GetFileCheckCount") || !strcmp(name, "GetFileCheckMax") ||
      !strcmp(name, "GetResourceDLCount") ||
      !strcmp(name, "GetResourceLDCountMax"))
    return 0;

  // cloud / store / network: all disabled
  if (!strcmp(name, "isCloudActive") || !strcmp(name, "isConnecting") ||
      !strcmp(name, "isConnectSuccess") || !strcmp(name, "isConnectError") ||
      !strcmp(name, "isStoreConnecting") || !strcmp(name, "isStoreConnectError") ||
      !strcmp(name, "isStoreErrorMessageEnable") || !strcmp(name, "isContentEnable") ||
      !strcmp(name, "isContentHave") || !strcmp(name, "IsBuySuccessContentID") ||
      !strcmp(name, "getContentMoney") || !strcmp(name, "getSqexPoint"))
    return 0;

  (void)va;
  return 0;
}

static juint call_long(const char *name, va_list va) {
  if (!strcmp(name, "getCurrentFrame")) {
    // both the no-arg and the (long prev) overload just want a ms timestamp;
    // pacing happens via vsync, so we don't replicate the yield-spin
    return (juint)now_ms();
  }
  if (!strcmp(name, "getFreeMemory") || !strcmp(name, "getMaxMemory") ||
      !strcmp(name, "getTotalMemory"))
    return (juint)((juint)MEMORY_MB * 1024 * 1024);
  (void)va;
  return 0;
}

static void *call_object(const char *name, va_list va) {
  // OBB access: the engine reads ranges out of main.obb itself
  if (!strcmp(name, "loadAsset")) {
    int offset = va_arg(va, int);
    int length = va_arg(va, int);
    if (offset < 0 || length < 0)
      return NULL;
    size_t got = 0;
    void *buf = obb_read_range((size_t)offset, (size_t)length, &got);
    if (!buf)
      return NULL;
    return make_pri_array_adopt(buf, (int)got, 1);
  }

  // res/raw
  if (!strcmp(name, "loadRawResourceBuffer"))
    return load_raw_resource_buffer(va_arg(va, int));
  if (!strcmp(name, "loadRawResourceTexture")) {
    int idx = va_arg(va, int);
    const char *path = raw_resource_name(idx);
    if (!path)
      return NULL;
    size_t size = 0;
    void *png = read_whole_file(path, &size);
    if (!png)
      return NULL;
    int count = 0;
    int *pix = gfx_load_texture(png, (int)size, &count);
    free(png);
    return pix ? make_pri_array_adopt(pix, count, 4) : NULL;
  }

  // PNG decode -> { w, h, ARGB... }
  if (!strcmp(name, "loadTexture")) {
    FakePriArray *in = va_arg(va, void *);
    if (!in || in->tag != TAG_PRIARR)
      return NULL;
    int count = 0;
    int *pix = gfx_load_texture(in->data, in->len, &count);
    return pix ? make_pri_array_adopt(pix, count, 4) : NULL;
  }

  // text raster -> { measuredWidth, dim, dim*dim ARGB... } in a square cell
  if (!strcmp(name, "drawFont")) {
    const char *text = obj_str(va_arg(va, void *));
    (void)va_arg(va, int);            // param1: unused by MainActivity.drawFont
    double size = va_arg(va, double); // jfloat is promoted to double in varargs
    int xoff = va_arg(va, int);       // param3: x draw offset within the cell
    int isize = (int)(size > 0 ? size : 16);
    int dim = gfx_font_height(isize);
    if (dim <= 0) dim = isize;

    int cnt = 0;
    int *cell = gfx_draw_font(text, isize, dim, dim, xoff, &cnt); // {width, dim*dim ARGB}
    if (!cell)
      return NULL;
    const int npix = dim * dim;
    int *out = malloc(((size_t)npix + 2) * sizeof(int));
    if (!out) { free(cell); return NULL; }
    out[0] = cell[0];   // measured text width
    out[1] = dim;       // cell height (square side)
    memcpy(out + 2, cell + 1, (size_t)npix * sizeof(int));
    free(cell);
    return make_pri_array_adopt(out, npix + 2, 4);
  }

  // paths: everything lives in the game folder (the CWD)
  if (!strcmp(name, "getDataPath") || !strcmp(name, "getStoragePath") ||
      !strcmp(name, "getCacheDirPath") || !strcmp(name, "getSDDataPath") ||
      !strcmp(name, "getOBBDataPath"))
    return jni_make_string(data_dir());
  if (!strcmp(name, "getDataPathBytes") || !strcmp(name, "getStoragePathBytes") ||
      !strcmp(name, "getCacheDirPathBytes"))
    return byte_array_from_string(data_dir());
  if (!strcmp(name, "getPackFileName"))
    return byte_array_from_string(FFD_PACKAGE "." FFD_VERCODE ".main.obb");
  if (!strcmp(name, "getOBBFileName")) {
    const char *base = obj_str(va_arg(va, void *));
    char buf[256];
    snprintf(buf, sizeof(buf), "%s.%s.%s.obb", FFD_PACKAGE, FFD_VERCODE, base);
    return jni_make_string(buf);
  }

  // identity / version
  if (!strcmp(name, "GetVersionCode"))  return byte_array_from_string("1.1.6");
  if (!strcmp(name, "GetBinaryCode"))   return byte_array_from_string("commongp");
  if (!strcmp(name, "CreateUUID"))      return byte_array_from_string("00000000-0000-0000-0000-000000000000");
  if (!strcmp(name, "getConnectResultBuffer")) return byte_array_copy(NULL, 0);

  // save reads
  if (!strcmp(name, "readSaveFile") || !strcmp(name, "readStorageFile"))
    return read_save_file(obj_str(va_arg(va, void *)));

  // keyboard result
  if (!strcmp(name, "getEditText"))
    return jni_make_string(g_edit_text);
  if (!strcmp(name, "getErrorMessage"))
    return jni_make_string("");

  (void)va;
  return NULL;
}

static void call_void(const char *name, va_list va) {
  if (!strcmp(name, "setLanguage")) {
    int lang = va_arg(va, int);
    if (lang >= 0 && lang < LANG_COUNT)
      config.language = lang;
    return;
  }
  if (!strcmp(name, "Trace") || !strcmp(name, "trace"))
    return;

  // audio is mixed/output natively through OpenSL ES; the Java sound hooks were
  // no-ops on Android too
  if (!strcmp(name, "playSound") || !strcmp(name, "stopSound") ||
      !strcmp(name, "pauseSound") || !strcmp(name, "setSoundVolume"))
    return;

  // keyboard
  if (!strcmp(name, "createEditText")) {
    const char *initial = obj_str(va_arg(va, void *));
    show_switch_keyboard(initial);
    return;
  }
  if (!strcmp(name, "deleteEditText") || !strcmp(name, "closeEditText"))
    return;

  // cloud level table sync (offline: ignore the payload)
  if (!strcmp(name, "setupLevelTbl") || !strcmp(name, "SetEncryption"))
    return;

  // lifecycle
  if (!strcmp(name, "appEnd") || !strcmp(name, "finish")) {
    jni_quit_requested = 1;
    return;
  }

  // back button assignment / store / cloud / web: all no-ops
  if (!strcmp(name, "assignBackButton") || !strcmp(name, "startCloud") ||
      !strcmp(name, "startDownload") || !strcmp(name, "InitResourceDL") ||
      !strcmp(name, "DownloadResource") || !strcmp(name, "reStartDownloadResource") ||
      !strcmp(name, "webTo") || !strcmp(name, "webToContentPage") ||
      !strcmp(name, "http2data") || !strcmp(name, "http2data_c") ||
      !strcmp(name, "initContentList") || !strcmp(name, "saveOption") ||
      !strcmp(name, "openStore") || !strcmp(name, "sendBroadcast"))
    return;

  (void)va;
}

// ---------------------------------------------------------------------------
// JNIEnv function implementations
// ---------------------------------------------------------------------------

static juint j_GetVersion(void *env) { (void)env; return JNI_VERSION_1_6; }
static void *j_FindClass(void *env, const char *name) { (void)env; (void)name; return get_class(); }
static void *j_GetObjectClass(void *env, void *obj) { (void)env; (void)obj; return get_class(); }
static void *j_GetMethodID(void *env, void *cls, const char *name, const char *sig) {
  (void)env; (void)cls; return get_id(name, sig);
}

static void *j_NewGlobalRef(void *env, void *obj) {
  (void)env;
  mutexLock(&locals_lock);
  for (int i = locals_top - 1; i >= 0; i--)
    if (locals[i] == obj) { locals[i] = locals[--locals_top]; break; }
  mutexUnlock(&locals_lock);
  return obj;
}
static void j_DeleteGlobalRef(void *env, void *obj) { (void)env; free_ref(obj); }
static void j_DeleteLocalRef(void *env, void *obj) { (void)env; delete_local(obj); }
static void *j_NewLocalRef(void *env, void *obj) { (void)env; return obj; }
static juint j_IsSameObject(void *env, void *a, void *b) { (void)env; return a == b; }
static juint j_EnsureLocalCapacity(void *env, int cap) { (void)env; (void)cap; return 0; }

static juint j_PushLocalFrame(void *env, int cap) {
  (void)env; (void)cap;
  mutexLock(&locals_lock);
  if (frame_top < MAX_FRAMES)
    frames[frame_top++] = locals_top;
  mutexUnlock(&locals_lock);
  return 0;
}
static void *j_PopLocalFrame(void *env, void *result) {
  (void)env;
  mutexLock(&locals_lock);
  const int mark = frame_top > 0 ? frames[--frame_top] : 0;
  for (int i = mark; i < locals_top; i++)
    if (locals[i] != result)
      free_ref(locals[i]);
  locals_top = mark;
  if (result && locals_top < MAX_LOCALS)
    locals[locals_top++] = result;
  mutexUnlock(&locals_lock);
  return result;
}

// --- Call<type>Method (instance + static share name dispatch) ---------------

#define CALL_VARIADIC(fn, ret_t, dispatch) \
  static ret_t fn(void *env, void *recv, FakeID *id, ...) { \
    (void)env; (void)recv; va_list va; va_start(va, id); \
    ret_t r = dispatch(id->name, va); va_end(va); return r; } \
  static ret_t fn##V(void *env, void *recv, FakeID *id, va_list va) { \
    (void)env; (void)recv; return dispatch(id->name, va); }

CALL_VARIADIC(j_CallObjectMethod, void *, call_object)
CALL_VARIADIC(j_CallIntMethod, juint, call_int)
CALL_VARIADIC(j_CallBooleanMethod, juint, call_int)
CALL_VARIADIC(j_CallLongMethod, juint, call_long)

static void j_CallVoidMethod(void *env, void *recv, FakeID *id, ...) {
  (void)env; (void)recv; va_list va; va_start(va, id); call_void(id->name, va); va_end(va);
}
static void j_CallVoidMethodV(void *env, void *recv, FakeID *id, va_list va) {
  (void)env; (void)recv; call_void(id->name, va);
}

// static variants reuse the same dispatchers
#define j_CallStaticObjectMethod   j_CallObjectMethod
#define j_CallStaticObjectMethodV  j_CallObjectMethodV
#define j_CallStaticIntMethod      j_CallIntMethod
#define j_CallStaticIntMethodV     j_CallIntMethodV
#define j_CallStaticBooleanMethod  j_CallBooleanMethod
#define j_CallStaticBooleanMethodV j_CallBooleanMethodV
#define j_CallStaticLongMethod     j_CallLongMethod
#define j_CallStaticLongMethodV    j_CallLongMethodV
#define j_CallStaticVoidMethod     j_CallVoidMethod
#define j_CallStaticVoidMethodV    j_CallVoidMethodV

// --- strings ----------------------------------------------------------------

static void *j_NewStringUTF(void *env, const char *utf) { (void)env; return jni_make_string(utf); }
static const char *j_GetStringUTFChars(void *env, void *jstr, uint8_t *is_copy) {
  (void)env; if (is_copy) *is_copy = 0; return obj_str(jstr);
}
static void j_ReleaseStringUTFChars(void *env, void *jstr, const char *utf) { (void)env; (void)jstr; (void)utf; }
static juint j_GetStringUTFLength(void *env, void *jstr) { (void)env; return strlen(obj_str(jstr)); }
static juint j_GetStringLength(void *env, void *jstr) { (void)env; return strlen(obj_str(jstr)); }

// --- arrays -----------------------------------------------------------------

static juint j_GetArrayLength(void *env, void *arr) {
  (void)env;
  FakeObjArray *a = arr; // len is at the same offset in FakeObjArray/FakePriArray
  if (a && (a->tag == TAG_PRIARR || a->tag == TAG_OBJARR))
    return a->len;
  return 0;
}

static void *new_pri_array(int len, int elem_size) {
  void *data = calloc(len ? len : 1, elem_size);
  return make_pri_array_adopt(data, len, elem_size);
}
static void *j_NewByteArray(void *env, int len) { (void)env; return new_pri_array(len, 1); }
static void *j_NewIntArray(void *env, int len) { (void)env; return new_pri_array(len, 4); }
static void *j_NewFloatArray(void *env, int len) { (void)env; return new_pri_array(len, 4); }

static void *j_GetPriArrayElements(void *env, void *arr, uint8_t *is_copy) {
  (void)env; if (is_copy) *is_copy = 0;
  FakePriArray *a = arr;
  return (a && a->tag == TAG_PRIARR) ? a->data : NULL;
}
static void j_ReleasePriArrayElements(void *env, void *arr, void *elems, int mode) {
  (void)env; (void)arr; (void)elems; (void)mode;
}
static void j_GetPriArrayRegion(void *env, void *arr, int start, int len, void *buf) {
  (void)env;
  FakePriArray *a = arr;
  if (a && a->tag == TAG_PRIARR && start >= 0 && start + len <= a->len)
    memcpy(buf, (char *)a->data + (size_t)start * a->elem_size, (size_t)len * a->elem_size);
}
static void j_SetPriArrayRegion(void *env, void *arr, int start, int len, const void *buf) {
  (void)env;
  FakePriArray *a = arr;
  if (a && a->tag == TAG_PRIARR && start >= 0 && start + len <= a->len)
    memcpy((char *)a->data + (size_t)start * a->elem_size, buf, (size_t)len * a->elem_size);
}

// --- misc -------------------------------------------------------------------

static juint j_RegisterNatives(void *env, void *cls, void *methods, int n) {
  (void)env; (void)cls; (void)methods; (void)n;
  return 0;
}
static juint j_GetJavaVM(void *env, void **vm) { (void)env; *vm = fake_vm; return JNI_OK; }
static juint j_ExceptionCheck(void *env) { (void)env; return 0; }
static void *j_ExceptionOccurred(void *env) { (void)env; return NULL; }
static void j_void1(void *env) { (void)env; }
static juint j_unimplemented(void) { return 0; }

// ---------------------------------------------------------------------------
// table assembly (indices per the JNI specification)
// ---------------------------------------------------------------------------

static void *env_table[233];
static void **env_table_ptr = env_table;
void *fake_env = &env_table_ptr;

static juint vm_DestroyJavaVM(void *vm) { (void)vm; return JNI_OK; }
static juint vm_AttachCurrentThread(void *vm, void **env, void *args) {
  (void)vm; (void)args; if (env) *env = fake_env; return JNI_OK;
}
static juint vm_DetachCurrentThread(void *vm) { (void)vm; return JNI_OK; }
static juint vm_GetEnv(void *vm, void **env, int version) {
  (void)vm; (void)version; if (env) *env = fake_env; return JNI_OK;
}
static void *vm_table[8];
static void **vm_table_ptr = vm_table;
void *fake_vm = &vm_table_ptr;

void jni_init(void) {
  mutexInit(&locals_lock);

  for (int i = 0; i < 233; i++)
    env_table[i] = (void *)j_unimplemented;

  env_table[4]   = (void *)j_GetVersion;
  env_table[6]   = (void *)j_FindClass;
  env_table[15]  = (void *)j_ExceptionOccurred;
  env_table[16]  = (void *)j_void1; // ExceptionDescribe
  env_table[17]  = (void *)j_void1; // ExceptionClear
  env_table[19]  = (void *)j_PushLocalFrame;
  env_table[20]  = (void *)j_PopLocalFrame;
  env_table[21]  = (void *)j_NewGlobalRef;
  env_table[22]  = (void *)j_DeleteGlobalRef;
  env_table[23]  = (void *)j_DeleteLocalRef;
  env_table[24]  = (void *)j_IsSameObject;
  env_table[25]  = (void *)j_NewLocalRef;
  env_table[26]  = (void *)j_EnsureLocalCapacity;
  env_table[31]  = (void *)j_GetObjectClass;
  env_table[33]  = (void *)j_GetMethodID;
  env_table[34]  = (void *)j_CallObjectMethod;
  env_table[35]  = (void *)j_CallObjectMethodV;
  env_table[37]  = (void *)j_CallBooleanMethod;
  env_table[38]  = (void *)j_CallBooleanMethodV;
  env_table[49]  = (void *)j_CallIntMethod;
  env_table[50]  = (void *)j_CallIntMethodV;
  env_table[53]  = (void *)j_CallLongMethod;
  env_table[54]  = (void *)j_CallLongMethodV;
  env_table[61]  = (void *)j_CallVoidMethod;
  env_table[62]  = (void *)j_CallVoidMethodV;
  env_table[113] = (void *)j_GetMethodID;            // GetStaticMethodID
  env_table[114] = (void *)j_CallStaticObjectMethod;
  env_table[115] = (void *)j_CallStaticObjectMethodV;
  env_table[117] = (void *)j_CallStaticBooleanMethod;
  env_table[118] = (void *)j_CallStaticBooleanMethodV;
  env_table[129] = (void *)j_CallStaticIntMethod;
  env_table[130] = (void *)j_CallStaticIntMethodV;
  env_table[132] = (void *)j_CallStaticLongMethod;
  env_table[133] = (void *)j_CallStaticLongMethodV;
  env_table[141] = (void *)j_CallStaticVoidMethod;
  env_table[142] = (void *)j_CallStaticVoidMethodV;
  env_table[144] = (void *)j_GetMethodID;            // GetStaticFieldID
  env_table[164] = (void *)j_GetStringLength;
  env_table[167] = (void *)j_NewStringUTF;
  env_table[168] = (void *)j_GetStringUTFLength;
  env_table[169] = (void *)j_GetStringUTFChars;
  env_table[170] = (void *)j_ReleaseStringUTFChars;
  env_table[171] = (void *)j_GetArrayLength;
  env_table[176] = (void *)j_NewByteArray;
  env_table[179] = (void *)j_NewIntArray;
  env_table[181] = (void *)j_NewFloatArray;
  for (int i = 183; i <= 190; i++) env_table[i] = (void *)j_GetPriArrayElements;
  for (int i = 191; i <= 198; i++) env_table[i] = (void *)j_ReleasePriArrayElements;
  for (int i = 199; i <= 206; i++) env_table[i] = (void *)j_GetPriArrayRegion;
  for (int i = 207; i <= 214; i++) env_table[i] = (void *)j_SetPriArrayRegion;
  env_table[215] = (void *)j_RegisterNatives;
  env_table[219] = (void *)j_GetJavaVM;
  env_table[222] = (void *)j_GetPriArrayElements;     // GetPrimitiveArrayCritical
  env_table[223] = (void *)j_ReleasePriArrayElements; // ReleasePrimitiveArrayCritical
  env_table[226] = (void *)j_NewGlobalRef;            // NewWeakGlobalRef
  env_table[227] = (void *)j_DeleteGlobalRef;         // DeleteWeakGlobalRef
  env_table[228] = (void *)j_ExceptionCheck;

  vm_table[3] = (void *)vm_DestroyJavaVM;
  vm_table[4] = (void *)vm_AttachCurrentThread;
  vm_table[5] = (void *)vm_DetachCurrentThread;
  vm_table[6] = (void *)vm_GetEnv;
  vm_table[7] = (void *)vm_AttachCurrentThread;
}
