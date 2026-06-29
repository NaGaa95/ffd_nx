/* obb.c -- main.obb ranged reader for FF Dimensions
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <switch.h>

#include "obb.h"
#include "util.h"

static FILE *g_file = NULL;
static size_t g_size = 0;
static Mutex g_lock; // the engine streams assets from worker threads

int obb_open(const char *path) {
  mutexInit(&g_lock);

  g_file = fopen(path, "rb");
  if (!g_file) {
    debugPrintf("obb: cannot open %s\n", path);
    return -1;
  }
  setvbuf(g_file, NULL, _IOFBF, 256 * 1024);

  fseek(g_file, 0, SEEK_END);
  long sz = ftell(g_file);
  fseek(g_file, 0, SEEK_SET);
  if (sz <= 0) {
    fclose(g_file);
    g_file = NULL;
    return -1;
  }
  g_size = (size_t)sz;
  return 0;
}

void obb_close(void) {
  if (g_file)
    fclose(g_file);
  g_file = NULL;
  g_size = 0;
}

void *obb_read_range(size_t offset, size_t len, size_t *out_read) {
  if (out_read)
    *out_read = 0;
  if (!g_file || offset > g_size)
    return NULL;
  if (offset + len > g_size)
    len = g_size - offset;

  uint8_t *buf = malloc(len ? len : 1);
  if (!buf)
    return NULL;

  mutexLock(&g_lock);
  size_t got = 0;
  if (fseek(g_file, (long)offset, SEEK_SET) == 0)
    got = fread(buf, 1, len, g_file);
  mutexUnlock(&g_lock);

  if (out_read)
    *out_read = got;
  return buf;
}
