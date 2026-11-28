package com.remoteflash.mobile

import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import kotlin.math.abs

// Full-screen remote session: the SurfaceView's surface is handed to the
// native decoder (MediaCodec renders into it zero-copy), and a transparent
// overlay turns touch into mouse input:
//   one-finger move  -> absolute mouse positioning
//   quick tap        -> left click
//   long press       -> right click
//   two-finger drag  -> wheel
// Wire button numbering follows the host injector: 0 left, 1 right, 2 middle.
@Composable
fun SessionScreen(controller: SessionController) {
    val stats by controller.stats.collectAsState()
    val connected by controller.connected.collectAsState()

    Box(Modifier.fillMaxSize()) {
        AndroidView(
            factory = { ctx ->
                SurfaceView(ctx).apply {
                    holder.addCallback(object : SurfaceHolder.Callback {
                        override fun surfaceCreated(h: SurfaceHolder) {
                            controller.setSurface(h.surface)
                        }
                        override fun surfaceChanged(h: SurfaceHolder, format: Int, width: Int, height: Int) {
                            controller.setSurface(h.surface)
                        }
                        override fun surfaceDestroyed(h: SurfaceHolder) {
                            controller.setSurface(null)
                        }
                    })
                }
            },
            modifier = Modifier.fillMaxSize(),
        )

        Box(
            Modifier
                .fillMaxSize()
                .pointerInput(controller) {
                    awaitEachGesture {
                        val down = awaitFirstDown()
                        val width = size.width.coerceAtLeast(1)
                        val height = size.height.coerceAtLeast(1)
                        fun norm(x: Float, y: Float) = (x / width) to (y / height)

                        var moved = false
                        var scrolling = false
                        var longPressFired = false
                        var scrollAccum = 0f
                        val downTime = System.currentTimeMillis()
                        var (nx, ny) = norm(down.position.x, down.position.y)
                        controller.mouseMove(nx, ny)

                        while (true) {
                            val event = awaitPointerEvent()
                            val pressed = event.changes.filter { it.pressed }
                            if (pressed.isEmpty()) {
                                // All fingers up: a short, stationary tap is a click.
                                val elapsed = System.currentTimeMillis() - downTime
                                if (!moved && !scrolling && !longPressFired && elapsed < 400) {
                                    controller.mouseButton(0, true, nx, ny)
                                    controller.mouseButton(0, false, nx, ny)
                                }
                                break
                            }
                            if (pressed.size >= 2)
                                scrolling = true

                            val primary = event.changes.first()
                            val (px, py) = norm(primary.position.x, primary.position.y)
                            val dist = abs(primary.position.x - down.position.x) +
                                abs(primary.position.y - down.position.y)
                            if (dist > 12f)
                                moved = true

                            if (!longPressFired && !moved && !scrolling &&
                                System.currentTimeMillis() - downTime >= 550
                            ) {
                                longPressFired = true
                                controller.mouseButton(1, true, nx, ny)
                                controller.mouseButton(1, false, nx, ny)
                            } else if (scrolling) {
                                scrollAccum += primary.position.y - primary.previousPosition.y
                                if (abs(scrollAccum) >= 40f) {
                                    controller.wheel(if (scrollAccum < 0) -120 else 120)
                                    scrollAccum = 0f
                                }
                            } else {
                                nx = px
                                ny = py
                                controller.mouseMove(nx, ny)
                            }
                            event.changes.forEach { it.consume() }
                        }
                    }
                },
        )

        Text(
            text = if (connected)
                "${stats.decodedFps} fps | ${stats.width}x${stats.height} | rtt %.1f ms | dec %.1f ms".format(stats.rttMs, stats.decodeMs)
            else
                "连接中…",
            color = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.8f),
            style = MaterialTheme.typography.labelSmall,
            modifier = Modifier
                .align(Alignment.TopStart)
                .padding(8.dp),
        )
    }
}
