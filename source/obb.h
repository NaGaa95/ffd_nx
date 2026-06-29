/* obb.h -- main.obb ranged reader for FF Dimensions
 *
 * The engine reads its own "FFDL" pack format; the wrapper only hands it raw
 * byte ranges through the loadAsset(offset,length) JNI callback.
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#ifndef __OBB_H__
#define __OBB_H__

#include <stddef.h>

// open main.obb and keep the handle for on-demand ranged reads. returns 0 ok.
int obb_open(const char *path);
void obb_close(void);

// read `len` bytes starting at `offset` into a freshly malloc'd buffer (caller
// frees). reads past EOF are clamped. returns NULL on error.
void *obb_read_range(size_t offset, size_t len, size_t *out_read);

#endif
