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
        codecCaps: Int,
    ): Boolean
    external fun stop(handle: Long)

    // kCodecCap* bitmask: bit0 h264, bit1 hevc. Hardware-accelerated decoders
    // win; when the device has none at all, software codecs are still better
    // than nothing, so they are advertised instead.
    fun queryCodecCaps(): Int {
        var any = 0
        var hw = 0
        for (info in android.media.MediaCodecList(android.media.MediaCodecList.REGULAR_CODECS).codecInfos) {
            if (info.isEncoder) continue
            for (type in info.supportedTypes) {
                val bit = when (type.lowercase()) {
                    "video/avc" -> 1
                    "video/hevc" -> 2
                    else -> 0
                }
                if (bit != 0) {
                    any = any or bit
                    if (info.isHardwareAccelerated) hw = hw or bit
                }
            }
        }
        return if (hw != 0) hw else any
    }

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
