package com.remoteflash.remoteflash_flutter

import android.media.MediaCodecList
import android.view.Surface
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.view.TextureRegistry
import io.flutter.plugin.common.MethodChannel

// JNI shim entry point - everything except surface passing travels through
// dart:ffi directly; a Surface jobject cannot cross that boundary.
object NativeBridge {
    init {
        System.loadLibrary("remoteflash_jni")
    }

    external fun setSurface(handle: Long, surface: Surface?)
}

class MainActivity : FlutterActivity() {
    private var textureEntry: TextureRegistry.SurfaceTextureEntry? = null
    private var surface: Surface? = null

    override fun configureFlutterEngine(engine: FlutterEngine) {
        super.configureFlutterEngine(engine)
        MethodChannel(engine.dartExecutor.binaryMessenger, "remoteflash/bridge").setMethodCallHandler { call, result ->
            when (call.method) {
                // Creates the external texture the decoder renders into and
                // wires its Surface to the native session. Argument: session
                // handle. Returns the Flutter texture id.
                "createTexture" -> {
                    val handle = (call.arguments as? Number)?.toLong() ?: 0L
                    if (handle == 0L) {
                        result.error("bad_handle", "session handle required", null)
                        return@setMethodCallHandler
                    }
                    releaseTexture()
                    val entry = engine.renderer.createSurfaceTexture()
                    val surf = Surface(entry.surfaceTexture())
                    textureEntry = entry
                    surface = surf
                    NativeBridge.setSurface(handle, surf)
                    result.success(entry.id())
                }
                "releaseTexture" -> {
                    val handle = (call.arguments as? Number)?.toLong() ?: 0L
                    if (handle != 0L)
                        NativeBridge.setSurface(handle, null)
                    releaseTexture()
                    result.success(null)
                }
                "filesDir" -> result.success(filesDir.absolutePath)
                // kCodecCap bitmask: bit0 h264, bit1 hevc. Hardware decoders
                // win; software is advertised only when no hardware exists.
                "queryCodecCaps" -> {
                    var any = 0
                    var hw = 0
                    for (info in MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos) {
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
                    result.success(if (hw != 0) hw else any)
                }
                else -> result.notImplemented()
            }
        }
    }

    private fun releaseTexture() {
        surface?.release()
        surface = null
        textureEntry?.release()
        textureEntry = null
    }

    override fun onDestroy() {
        releaseTexture()
        super.onDestroy()
    }
}
