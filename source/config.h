/* config.h -- FF Dimensions Switch wrapper configuration
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#ifndef __CONFIG_H__
#define __CONFIG_H__

// newlib heap cap (MB). The engine's malloc imports resolve to newlib, so this
// must cover all engine allocations (resources, textures, decoded audio). FF
// Dimensions is a 2D sprite RPG, so this is comfortable.
#define MEMORY_MB 512

// Final Fantasy Dimensions (Android, com.square_enix.android_googleplay.ffl_gp)
// ships the whole Micro3D engine inside libjniproxy.so. The game data is the
// custom "FFDL" pack main.obb, which the engine reads itself (via the loadAsset
// JNI callback / fopen), so the wrapper never has to parse it.
#define SO_NAME "libjniproxy.so"
#define OBB_NAME "main.obb"
#define CONFIG_NAME "config.txt"
#define LOG_NAME "debug.log"

#define DEBUG_LOG 0

extern int screen_width;
extern int screen_height;

// MainActivity's language order (from loadFile's table; language.dat defaults
// to 1 = English):
//   0 ja  1 en  2 fr  3 de  4 it  5 es  6 zh_CN  7 zh_TW  8 ko
#define LANG_EN 1
#define LANG_COUNT 9

typedef struct {
  int screen_width;
  int screen_height;
  int language;
  int cursor_speed; // virtual pointer speed (docked / no-touch play)
} Config;

extern Config config;

int read_config(const char *file);
int write_config(const char *file);

#endif
