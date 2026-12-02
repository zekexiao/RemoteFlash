package com.remoteflash.remoteflash_flutter

import android.media.MediaCodecList
import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import android.view.Surface
import android.view.WindowManager
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.view.TextureRegistry
import io.flutter.plugin.common.MethodChannel
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.spec.GCMParameterSpec

// JNI shim entry point - everything except surface passing travels through
// dart:ffi directly; a Surface jobject cannot cross that boundary.
object NativeBridge {
    init {
        System.loadLibrary("remoteflash_jni")
    }

    external fun createSession(): Long
    external fun destroySession(handle: Long)
    external fun setSurface(handle: Long, surface: Surface?)
}

class MainActivity : FlutterActivity() {
    private var textureEntry: TextureRegistry.SurfaceTextureEntry? = null
    private var surface: Surface? = null
    private var sessionHandle = 0L
    private var networkCallback: ConnectivityManager.NetworkCallback? = null

    override fun configureFlutterEngine(engine: FlutterEngine) {
        super.configureFlutterEngine(engine)
        val channel = MethodChannel(engine.dartExecutor.binaryMessenger, "remoteflash/bridge")
        startNetworkMonitor(channel)
        channel.setMethodCallHandler { call, result ->
            when (call.method) {
                "createSession" -> {
                    if (sessionHandle != 0L || isDestroyed || isFinishing) {
                        result.error("unavailable", "activity cannot open a session", null)
                    } else {
                        sessionHandle = NativeBridge.createSession()
                        result.success(sessionHandle)
                    }
                }
                // Creates the external texture the decoder renders into and
                // wires its Surface to the native session. Argument: session
                // handle. Returns the Flutter texture id.
                "createTexture" -> {
                    val handle = (call.arguments as? Number)?.toLong() ?: 0L
                    if (handle == 0L || handle != sessionHandle) {
                        result.error("bad_handle", "session handle required", null)
                        return@setMethodCallHandler
                    }
                    releaseTexture()
                    val entry = engine.renderer.createSurfaceTexture()
                    val surf = Surface(entry.surfaceTexture())
                    textureEntry = entry
                    surface = surf
                    window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                    NativeBridge.setSurface(handle, surf)
                    result.success(entry.id())
                }
                "closeSession" -> {
                    if ((call.arguments as? Number)?.toLong() == sessionHandle) {
                        closeSession { result.success(null) }
                    } else {
                        result.success(null)
                    }
                }
                "filesDir" -> result.success(filesDir.absolutePath)
                // Keystore-backed AES-256-GCM for secrets at rest (recents
                // passwords). Output is base64 of 12-byte IV || ciphertext.
                "encrypt" -> {
                    try {
                        val plain = (call.arguments as? String)?.toByteArray(Charsets.UTF_8)
                            ?: throw IllegalArgumentException("string argument required")
                        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                        cipher.init(Cipher.ENCRYPT_MODE, keystoreKey())
                        val out = cipher.iv + cipher.doFinal(plain)
                        result.success(Base64.encodeToString(out, Base64.NO_WRAP))
                    } catch (e: Exception) {
                        result.error("crypto", e.message, null)
                    }
                }
                "decrypt" -> {
                    try {
                        val blob = Base64.decode(call.arguments as? String
                            ?: throw IllegalArgumentException("string argument required"), Base64.NO_WRAP)
                        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                        cipher.init(Cipher.DECRYPT_MODE, keystoreKey(), GCMParameterSpec(128, blob, 0, 12))
                        result.success(String(cipher.doFinal(blob, 12, blob.size - 12), Charsets.UTF_8))
                    } catch (e: Exception) {
                        result.error("crypto", e.message, null)
                    }
                }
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

    // Wi-Fi/cellular/VPN changes: the session re-probes its UDP relay, direct
    // and TCP paths and moves to the best survivor instead of waiting out the
    // heartbeat timeout.
    private fun startNetworkMonitor(channel: MethodChannel) {
        if (networkCallback != null) return
        val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) = notifyNetworkChanged(channel)
            override fun onLost(network: Network) = notifyNetworkChanged(channel)
            override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) {}
        }
        try {
            cm.registerDefaultNetworkCallback(callback)
        } catch (_: Exception) {
            return
        }
        networkCallback = callback
    }

    private fun notifyNetworkChanged(channel: MethodChannel) {
        runOnUiThread { channel.invokeMethod("networkChanged", null) }
    }

    private fun stopNetworkMonitor() {
        val callback = networkCallback ?: return
        networkCallback = null
        (getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager)
            ?.unregisterNetworkCallback(callback)
    }

    private fun keystoreKey(): javax.crypto.SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (store.getEntry("remoteflash_recents", null) as? KeyStore.SecretKeyEntry)?.let { return it.secretKey }
        val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
        gen.init(
            KeyGenParameterSpec.Builder(
                "remoteflash_recents",
                KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
            )
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build()
        )
        return gen.generateKey()
    }

    private fun releaseTexture() {
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        surface?.release()
        surface = null
        textureEntry?.release()
        textureEntry = null
    }

    private fun closeSession(done: (() -> Unit)? = null) {
        val handle = sessionHandle
        sessionHandle = 0L
        if (handle == 0L) {
            done?.invoke()
            return
        }
        NativeBridge.setSurface(handle, null)
        releaseTexture()
        Thread {
            NativeBridge.destroySession(handle)
            if (done != null) runOnUiThread { done() }
        }.start()
    }

    override fun onDestroy() {
        stopNetworkMonitor()
        closeSession()
        super.onDestroy()
    }
}
