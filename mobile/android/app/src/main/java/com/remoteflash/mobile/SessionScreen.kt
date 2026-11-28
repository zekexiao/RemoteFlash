package com.remoteflash.mobile

import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import kotlin.math.abs
import kotlin.math.roundToInt

// Full-screen remote session. The SurfaceView's surface is handed to the
// native decoder (MediaCodec renders into it zero-copy); a transparent overlay
// turns touch into mouse input in one of two modes:
//
//   触控 (touch): the finger is a stylus - absolute positioning, tap = click,
//     long press = right click, two-finger drag = wheel.
//   鼠标 (mouse): the screen is a touchpad - drags move a virtual cursor
//     relatively, tap = click at the cursor, long-press-drag = left drag,
//     two-finger tap = right click, two-finger drag = wheel. On-screen buttons
//     cover middle/right clicks and wheel steps.
//
// The keyboard toggle focuses an invisible text field: committed IME text is
// typed as unicode keystrokes (layout-independent), structural keys go as scan
// codes. Wire button numbering follows the host injector: 0 left, 1 right,
// 2 middle.

// Windows scan codes for the structural keys a soft keyboard cannot express
// as text.
private const val SCAN_ESC = 0x01
private const val SCAN_BACKSPACE = 0x0E
private const val SCAN_TAB = 0x0F
private const val SCAN_ENTER = 0x1C

enum class InputMode { Touch, Mouse }

data class QualityPreset(val label: String, val bitrateMbps: Int, val fps: Int)

val qualityPresets = listOf(
    QualityPreset("省流", 2, 30),
    QualityPreset("均衡", 8, 60),
    QualityPreset("原画", 0, 0),
)

@OptIn(ExperimentalComposeUiApi::class)
@Composable
fun SessionScreen(controller: SessionController, onDisconnect: () -> Unit = {}) {
    val stats by controller.stats.collectAsState()
    val connected by controller.connected.collectAsState()

    var mode by remember { mutableStateOf(InputMode.Touch) }
    var keyboardOn by remember { mutableStateOf(false) }
    var qualityMenu by remember { mutableStateOf(false) }
    var quality by remember { mutableStateOf(qualityPresets[1]) }

    // Virtual cursor for mouse mode, normalized over the video area. Seeded at
    // the center and steered by relative drags; the host-reported cursor
    // position would be authority, but local tracking is what makes the cursor
    // feel instantaneous - small divergence is invisible in practice.
    var cursorX by remember { mutableStateOf(0.5f) }
    var cursorY by remember { mutableStateOf(0.5f) }

    val keyboardController = LocalSoftwareKeyboardController.current
    val focusRequester = remember { FocusRequester() }
    var typedSoFar by remember { mutableStateOf("") }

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

        // ----- input overlay -----
        Box(
            Modifier
                .fillMaxSize()
                .pointerInput(controller, mode) {
                    awaitEachGesture {
                        val down = awaitFirstDown()
                        val width = size.width.coerceAtLeast(1)
                        val height = size.height.coerceAtLeast(1)
                        fun norm(x: Float, y: Float) = (x / width) to (y / height)

                        var moved = false
                        var scrolling = false
                        var longPressFired = false
                        var dragging = false
                        var scrollAccum = 0f
                        val downTime = System.currentTimeMillis()
                        var (nx, ny) = norm(down.position.x, down.position.y)
                        if (mode == InputMode.Touch)
                            controller.mouseMove(nx, ny)
                        var lastX = down.position.x
                        var lastY = down.position.y
                        var twoFingerTapped = false

                        while (true) {
                            val event = awaitPointerEvent()
                            val pressed = event.changes.filter { it.pressed }
                            if (pressed.isEmpty()) {
                                val elapsed = System.currentTimeMillis() - downTime
                                if (!moved && !scrolling && !longPressFired && !twoFingerTapped && elapsed < 400) {
                                    if (mode == InputMode.Touch) {
                                        controller.mouseButton(0, true, nx, ny)
                                        controller.mouseButton(0, false, nx, ny)
                                    } else {
                                        controller.mouseButton(0, true, cursorX, cursorY)
                                        controller.mouseButton(0, false, cursorX, cursorY)
                                    }
                                }
                                if (dragging) {
                                    controller.mouseButton(0, false, cursorX, cursorY)
                                }
                                break
                            }
                            if (pressed.size >= 2) {
                                if (!scrolling && !moved &&
                                    System.currentTimeMillis() - downTime < 300 &&
                                    mode == InputMode.Mouse
                                ) {
                                    // two fingers coming down together on a quiet
                                    // touchpad: right click at the cursor
                                    twoFingerTapped = true
                                    controller.mouseButton(1, true, cursorX, cursorY)
                                    controller.mouseButton(1, false, cursorX, cursorY)
                                }
                                scrolling = true
                            }

                            val primary = event.changes.first()
                            val dx = primary.position.x - lastX
                            val dy = primary.position.y - lastY
                            lastX = primary.position.x
                            lastY = primary.position.y
                            val dist = abs(primary.position.x - down.position.x) +
                                abs(primary.position.y - down.position.y)
                            if (dist > 12f)
                                moved = true

                            val elapsedNow = System.currentTimeMillis() - downTime
                            if (!longPressFired && !moved && !scrolling && elapsedNow >= 550) {
                                longPressFired = true
                                if (mode == InputMode.Touch) {
                                    controller.mouseButton(1, true, nx, ny)
                                    controller.mouseButton(1, false, nx, ny)
                                }
                            }
                            if (mode == InputMode.Mouse && !dragging && longPressFired && moved) {
                                // long press then move: left button held for the drag
                                dragging = true
                                controller.mouseButton(0, true, cursorX, cursorY)
                            }

                            if (scrolling) {
                                scrollAccum += primary.position.y - primary.previousPosition.y
                                if (abs(scrollAccum) >= 40f) {
                                    controller.wheel(if (scrollAccum < 0) -120 else 120)
                                    scrollAccum = 0f
                                }
                            } else if (mode == InputMode.Touch) {
                                val (px, py) = norm(primary.position.x, primary.position.y)
                                nx = px
                                ny = py
                                controller.mouseMove(nx, ny)
                            } else if (dx != 0f || dy != 0f) {
                                // touchpad: relative movement with mild acceleration
                                val sensitivity = 1.6f
                                cursorX = (cursorX + dx / width * sensitivity).coerceIn(0f, 1f)
                                cursorY = (cursorY + dy / height * sensitivity).coerceIn(0f, 1f)
                                controller.mouseMove(cursorX, cursorY)
                            }
                            event.changes.forEach { it.consume() }
                        }
                    }
                },
        )

        // ----- virtual cursor (mouse mode) -----
        if (mode == InputMode.Mouse) {
            BoxWithCursor(cursorX, cursorY)
        }

        // ----- hidden text field feeding the keyboard -----
        if (keyboardOn) {
            BasicTextField(
                value = TextFieldValue(typedSoFar),
                onValueChange = { v ->
                    val newText = v.text
                    run {
                        // Sync on every change, composition included: the host
                        // mirrors the same type/backspace sequence, so transient
                        // composition text converges to exactly what the IME
                        // finally commits. Skipping composition updates instead
                        // poisons the diff baseline and nothing is ever sent.
                        var common = 0
                        while (common < typedSoFar.length && common < newText.length &&
                            typedSoFar[common] == newText[common]
                        ) common++
                        val deleted = typedSoFar.length - common
                        repeat(deleted) {
                            controller.key(SCAN_BACKSPACE, true)
                            controller.key(SCAN_BACKSPACE, false)
                        }
                        val added = newText.substring(common)
                        var textRun = StringBuilder()
                        fun flush() {
                            if (textRun.isNotEmpty()) {
                                controller.postText(textRun.toString())
                                textRun = StringBuilder()
                            }
                        }
                        for (ch in added) {
                            when (ch) {
                                '\n' -> {
                                    flush()
                                    controller.key(SCAN_ENTER, true)
                                    controller.key(SCAN_ENTER, false)
                                }
                                '\t' -> {
                                    flush()
                                    controller.key(SCAN_TAB, true)
                                    controller.key(SCAN_TAB, false)
                                }
                                else -> textRun.append(ch)
                            }
                        }
                        flush()
                    }
                    typedSoFar = newText
                },
                textStyle = TextStyle(color = Color.Transparent),
                modifier = Modifier
                    .size(1.dp)
                    .alpha(0.01f)
                    .align(Alignment.Center)
                    .focusRequester(focusRequester),
            )
            androidx.compose.runtime.LaunchedEffect(Unit) {
                // Focus first, then the keyboard: show() before the focus has
                // actually settled is dropped by the IME framework.
                focusRequester.requestFocus()
                kotlinx.coroutines.delay(150)
                keyboardController?.show()
            }
        }

        // ----- stats line -----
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

        // ----- control bar -----
        Row(
            horizontalArrangement = Arrangement.spacedBy(4.dp),
            modifier = Modifier
                .align(Alignment.TopEnd)
                .padding(6.dp)
                .background(Color.Black.copy(alpha = 0.45f), RoundedCornerShape(8.dp))
                .padding(horizontal = 4.dp, vertical = 2.dp),
        ) {
            BarButton(if (keyboardOn) "收起键盘" else "键盘") {
                keyboardOn = !keyboardOn
                if (!keyboardOn) {
                    keyboardController?.hide()
                    typedSoFar = ""
                }
            }
            BarButton(if (mode == InputMode.Touch) "触控" else "鼠标") {
                mode = if (mode == InputMode.Touch) InputMode.Mouse else InputMode.Touch
            }
            Box {
                BarButton(quality.label) { qualityMenu = true }
                DropdownMenu(expanded = qualityMenu, onDismissRequest = { qualityMenu = false }) {
                    qualityPresets.forEach { p ->
                        DropdownMenuItem(text = {
                            Text("${p.label}  " + if (p.bitrateMbps > 0) "${p.bitrateMbps}M/${p.fps}fps" else "不限")
                        }, onClick = {
                            quality = p
                            qualityMenu = false
                            controller.setQuality(p.bitrateMbps, p.fps)
                        })
                    }
                }
            }
            BarButton("断开") { onDisconnect() }
        }

        // ----- mouse-mode button strip -----
        if (mode == InputMode.Mouse) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .padding(bottom = 18.dp)
                    .background(Color.Black.copy(alpha = 0.45f), RoundedCornerShape(8.dp))
                    .padding(horizontal = 10.dp, vertical = 6.dp),
            ) {
                StripButton("左键") {
                    controller.mouseButton(0, true, cursorX, cursorY)
                    controller.mouseButton(0, false, cursorX, cursorY)
                }
                StripButton("中键") {
                    controller.mouseButton(2, true, cursorX, cursorY)
                    controller.mouseButton(2, false, cursorX, cursorY)
                }
                StripButton("右键") {
                    controller.mouseButton(1, true, cursorX, cursorY)
                    controller.mouseButton(1, false, cursorX, cursorY)
                }
                StripButton("滚轮▲") { controller.wheel(120) }
                StripButton("滚轮▼") { controller.wheel(-120) }
            }
        }
    }
}

@Composable
private fun BoxWithCursor(x: Float, y: Float) {
    Box(Modifier.fillMaxSize()) {
        androidx.compose.foundation.Canvas(modifier = Modifier.fillMaxSize()) {
            val px = x * size.width
            val py = y * size.height
            val r = 9.dp.toPx()
            // simple crosshair cursor, visible on both dark and light content
            drawCircle(Color.Black, radius = r + 2f, center = Offset(px, py))
            drawCircle(Color.White, radius = r, center = Offset(px, py))
            drawCircle(Color.Black, radius = 2.dp.toPx(), center = Offset(px, py))
        }
    }
}

@Composable
private fun BarButton(label: String, onClick: () -> Unit) {
    // TextButton rather than clickable-Text: plain clickable modifiers proved
    // unreliable over the full-screen gesture overlay on the emulator, while
    // the material button composables work everywhere in this app.
    androidx.compose.material3.TextButton(
        onClick = onClick,
        contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 8.dp, vertical = 2.dp)
    ) {
        Text(label, color = Color.White, style = MaterialTheme.typography.labelMedium)
    }
}

@Composable
private fun StripButton(label: String, onClick: () -> Unit) {
    androidx.compose.material3.TextButton(
        onClick = onClick,
        contentPadding = androidx.compose.foundation.layout.PaddingValues(horizontal = 8.dp, vertical = 2.dp)
    ) {
        Text(label, color = Color.White, style = MaterialTheme.typography.labelMedium)
    }
}
