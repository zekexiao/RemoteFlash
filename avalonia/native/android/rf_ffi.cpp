#include <jni.h>

#include <android/native_window_jni.h>

#include "session_holder.h"

void SessionHolder::setAndroidSurface(void* jniEnv, void* surface) {
    ANativeWindow* win =
        surface ? ANativeWindow_fromSurface(static_cast<JNIEnv*>(jniEnv), static_cast<jobject>(surface)) : nullptr;
    setWindow(win);            // takes over the reference; null clears
    client.requestKeyFrame();  // surface change always means decoder reinit
}

FfiSessionOwner makeFfiSession() {
    return std::make_shared<SessionHolder>();
}
