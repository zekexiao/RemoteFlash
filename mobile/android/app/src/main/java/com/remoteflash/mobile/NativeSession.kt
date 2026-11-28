package com.remoteflash.mobile

import android.view.Surface

// JNI bindings for the native remoteflash session. Handles are opaque native
// pointers; one session per connection.
object NativeSession {
    init {
        System.loadLibrary("remoteflash_jni")
    }

    external fun create(): Long
    external fun destroy(handle: Long)
    external fun start(
        handle: Long,
        host: String,
        port: Int,
        password: String,
        relay: String,
        id: String,
        forceRelay: Boolean,
    ): Boolean
    external fun stop(handle: Long)
    external fun setSurface(handle: Long, surface: Surface?)

    external fun mouseMove(handle: Long, x: Float, y: Float)
    external fun mouseButton(handle: Long, button: Int, down: Boolean, x: Float, y: Float)
    external fun wheel(handle: Long, deltaY: Int)
    external fun key(handle: Long, scan: Int, down: Boolean)

    external fun postText(handle: Long, text: String)
    external fun setSessionConfig(handle: Long, bitrateMbps: Int, fps: Int)
    external fun postClipboard(handle: Long, text: String)
    external fun fetchClipboard(handle: Long): String?

    // See remoteflash_jni.cpp for the layout; 16 longs per snapshot.
    external fun fillStats(handle: Long, out: LongArray): Boolean
}
