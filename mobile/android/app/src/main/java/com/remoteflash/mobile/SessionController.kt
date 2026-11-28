package com.remoteflash.mobile

import android.view.Surface
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

// Owns one native session plus its stats polling. The UI observes the flows;
// everything else is native-side.
class SessionController(private val scope: CoroutineScope) {
    data class Stats(
        val decodedFps: Long = 0,
        val rttMs: Double = -1.0,
        val mbps: Double = 0.0,
        val width: Int = 0,
        val height: Int = 0,
        val decodeMs: Double = 0.0,
        val latencyMs: Double = 0.0,
        val cursorX: Float = 0.5f,
        val cursorY: Float = 0.5f,
        val cursorVisible: Boolean = false,
    )

    private val _stats = MutableStateFlow(Stats())
    val stats = _stats.asStateFlow()

    private val _connected = MutableStateFlow(false)
    val connected = _connected.asStateFlow()

    private var handle: Long = 0
    private var pollJob: Job? = null

    val active: Boolean get() = handle != 0L

    fun start(host: String, port: Int, password: String, relay: String, id: String, forceRelay: Boolean): Boolean {
        stop()
        val h = NativeSession.create()
        if (!NativeSession.start(h, host, port, password, relay, id, forceRelay, NativeSession.queryCodecCaps())) {
            NativeSession.destroy(h)
            return false
        }
        handle = h
        val buf = LongArray(16)
        pollJob = scope.launch(Dispatchers.Default) {
            while (true) {
                if (NativeSession.fillStats(h, buf)) {
                    val decoded = buf[0]
                    _stats.value = Stats(
                        decodedFps = decoded,
                        rttMs = if (buf[3] >= 0) buf[3] / 1000.0 else -1.0,
                        mbps = buf[2] * 8 / 1e6,
                        width = buf[4].toInt(),
                        height = buf[5].toInt(),
                        decodeMs = if (decoded > 0) buf[6] / 1000.0 / decoded else 0.0,
                        latencyMs = if (decoded > 0) buf[7] / 1000.0 / decoded else 0.0,
                        cursorX = buf[12] / 65535f,
                        cursorY = buf[13] / 65535f,
                        cursorVisible = buf[14] != 0L,
                    )
                    _connected.value = buf[3] >= 0
                }
                delay(1000)
            }
        }
        return true
    }

    fun setSurface(surface: Surface?) {
        if (handle != 0L) NativeSession.setSurface(handle, surface)
    }

    fun mouseMove(x: Float, y: Float) { if (handle != 0L) NativeSession.mouseMove(handle, x, y) }
    fun mouseButton(button: Int, down: Boolean, x: Float, y: Float) {
        if (handle != 0L) NativeSession.mouseButton(handle, button, down, x, y)
    }
    fun wheel(deltaY: Int) { if (handle != 0L) NativeSession.wheel(handle, deltaY) }
    fun key(scan: Int, down: Boolean) { if (handle != 0L) NativeSession.key(handle, scan, down) }
    fun postText(text: String) {
        android.util.Log.d("rf_ctl", "postText call len=" + text.length + " handle=" + handle)
        if (handle != 0L) NativeSession.postText(handle, text)
    }
    fun setQuality(bitrateMbps: Int, fps: Int) {
        if (handle != 0L) NativeSession.setSessionConfig(handle, bitrateMbps, fps)
    }
    fun postClipboard(text: String) { if (handle != 0L) NativeSession.postClipboard(handle, text) }

    fun stop() {
        pollJob?.cancel()
        pollJob = null
        if (handle != 0L) {
            NativeSession.stop(handle)
            NativeSession.destroy(handle)
            handle = 0
        }
        _stats.value = Stats()
        _connected.value = false
    }
}
