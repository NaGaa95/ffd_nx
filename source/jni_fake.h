/* jni_fake.h -- fake JNI environment for the Micro3D engine (libjniproxy.so)
 *
 * The engine drives everything that used to be Java through static/instance
 * method callbacks (loadAsset/loadTexture/drawFont, language queries, save
 * files, store/cloud stubs); we provide a functional JNIEnv for those.
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#ifndef __JNI_FAKE_H__
#define __JNI_FAKE_H__

extern void *fake_vm;  // JavaVM *
extern void *fake_env; // JNIEnv *

// set when the engine asks the activity to finish (appEnd/finish)
extern volatile int jni_quit_requested;

void jni_init(void);

// the fake MainActivity instance handed to resume()/render()/etc.
void *jni_make_thiz(void);
void *jni_make_string(const char *utf);

// set the button bitmask returned by getKeyEvent()
void jni_set_keys(int mask);

#endif
