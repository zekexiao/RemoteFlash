// Minimal JNI shim for the Flutter embedding. Only surface passing lives
// here: a Surface jobject cannot cross the ffi boundary, so Dart asks the
// platform side (MainActivity) to hand the Surface over through this one
// function. Everything else travels through rf_ffi.cpp.
//
// The underscore in the remoteflash_flutter package escapes to _1 in the
// JNI symbol name.

#include <jni.h>

#include <android/native_window.h>
#include <android/native_window_jni.h>

#include "session_holder.h"

#include <memory>

std::shared_ptr<SessionHolder> acquireSession(void* handle);
extern "C" {
void* rf_create();
void rf_destroy(void*);

JNIEXPORT jlong JNICALL Java_com_remoteflash_remoteflash_1flutter_NativeBridge_createSession(JNIEnv*, jobject) {
    return reinterpret_cast<jlong>(rf_create());
}

JNIEXPORT void JNICALL Java_com_remoteflash_remoteflash_1flutter_NativeBridge_destroySession(JNIEnv*, jobject,
                                                                                             jlong handle) {
    rf_destroy(reinterpret_cast<void*>(handle));
}

JNIEXPORT void JNICALL Java_com_remoteflash_remoteflash_1flutter_NativeBridge_setSurface(JNIEnv* env, jclass, jlong h,
                                                                                         jobject surface) {
    auto s = acquireSession(reinterpret_cast<void*>(h));
    if (!s)
        return;
    ANativeWindow* win = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    s->setWindow(win);              // takes over the reference; null clears
    s->client.requestKeyFrame();    // surface change always means decoder reinit
}

}  // extern "C"
