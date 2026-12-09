package dev.narval.ui

import android.app.Activity
import android.content.pm.ActivityInfo
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import dev.narval.library.FapEntry
import dev.narval.runtime.NarvalRuntime
import kotlinx.coroutines.delay
import kotlin.math.cos
import kotlin.math.sin

// Palette measured against the physical unit: the shell is warm off-white,
// the control cluster is saturated flipper orange, and the lcd glows amber
// with near-black pixels — not a neutral white.
private val ShellTop = Color(0xFFF7F4EE)
private val ShellBottom = Color(0xFFDBD6CC)
private val ShellEdge = Color(0xFFC9C3B7)
private val BezelBlack = Color(0xFF17130F)
private val LcdAmber = Color(0xFFFFB521)
private val LcdAmberDim = Color(0xFFF99500)
private val LcdPixel = Color(0xFF3A2200)
private val PadOrange = Color(0xFFFF8C1A)
private val PadOrangeDark = Color(0xFFE06E00)
private val PadOrangeLight = Color(0xFFFFA94D)
private val EmbossDark = Color(0xFFC55E00)
private val ArrowDebossed = Color(0xFF9E4A00)
private val EmbossLight = Color(0xFFFFC98C)

private class DeviceLayout(val size: Size) {
    // Proportions measured off the reference front-face photo
    // (wiki.elvis.science Flipper_detail_front.png): the lcd module sits left
    // and takes over two fifths of the width, the directional disc is the big
    // circle right of it, the back disc is small and lower-right.
    val bodyAspect = 2.5f
    val bodyW: Float
    val bodyH: Float
    val bodyLeft: Float
    val bodyTop: Float

    init {
        // Slightly-bigger-than-real sizing: a physical flipper is 100 mm wide,
        // closer to two thirds of a phone screen than to its full width. The
        // shell used to fill the whole canvas and read as a toy panel; now it
        // sits on the dark backdrop like the device on a table.
        val widthFit = size.width * 0.74f
        val heightFit = size.height * 2.5f * 0.86f
        bodyW = minOf(widthFit, heightFit)
        bodyH = bodyW / bodyAspect
        bodyLeft = (size.width - bodyW) / 2f
        bodyTop = (size.height - bodyH) / 2f
    }
    val bodyRight = bodyLeft + bodyW
    val bodyBottom = bodyTop + bodyH
    val cx = (bodyLeft + bodyRight) / 2f
    val cy = (bodyTop + bodyBottom) / 2f

    // LCD module: black frame with the amber glass inside, left half.
    val bezelW = bodyW * 0.42f
    val bezelH = bodyH * 0.70f
    val bezelLeft = bodyLeft + bodyW * 0.075f
    val bezelTop = cy - bezelH * 0.52f
    val lcdW = bezelW * 0.90f
    val lcdH = lcdW / 2f
    val lcdLeft = bezelLeft + (bezelW - lcdW) / 2f
    val lcdTop = bezelTop + (bezelH - lcdH) / 2f

    // Directional disc: the dominant orange circle right of the module.
    val padR = bodyH * 0.38f
    val padCx = bodyLeft + bodyW * 0.70f
    val padCy = cy - bodyH * 0.03f
    val okR = padR * 0.38f

    // Back: small satellite disc, lower-right of the directional one.
    val backR = padR * 0.34f
    val backCx = padCx + padR * 1.35f
    val backCy = padCy + padR * 0.9f

    val ledCx = bezelLeft + bezelW + bodyW * 0.025f
    val ledCy = bezelTop + bezelH * 0.82f
}

private fun DrawScope.deviceBodyPath(l: DeviceLayout): Path {
    // The real shell silhouette: a long wedge with angular chamfers at both
    // ends, the right end tapering deeper than the left.
    val leftIn = l.bodyW * 0.030f
    val rightIn = l.bodyW * 0.012f
    val topCut = l.bodyH * 0.30f
    val bottomCut = l.bodyH * 0.34f
    return Path().apply {
        moveTo(l.bodyLeft + leftIn, l.bodyTop + topCut)
        lineTo(l.bodyLeft + leftIn * 2.2f, l.bodyTop)
        lineTo(l.bodyRight - rightIn * 2.5f, l.bodyTop)
        lineTo(l.bodyRight - rightIn, l.bodyTop + topCut * 0.8f)
        lineTo(l.bodyRight - rightIn * 0.6f, l.bodyTop + l.bodyH * 0.62f)
        lineTo(l.bodyRight - rightIn * 1.8f, l.bodyBottom)
        lineTo(l.bodyLeft + leftIn * 2.4f, l.bodyBottom)
        lineTo(l.bodyLeft + leftIn * 0.8f, l.bodyBottom - bottomCut * 0.7f)
        lineTo(l.bodyLeft, l.bodyTop + topCut * 1.1f)
        close()
    }
}

private fun DrawScope.arrowTriangle(centerX: Float, centerY: Float, size: Float, angleDeg: Float, color: Color) {
    val rad = Math.toRadians(angleDeg.toDouble())
    val path = Path()
    val pts = listOf(
        0f to -size,
        -size * 0.7f to size * 0.55f,
        size * 0.7f to size * 0.55f,
    )
    val rotated = pts.map { (x, y) ->
        val rx = (x * cos(rad) - y * sin(rad)).toFloat()
        val ry = (x * sin(rad) + y * cos(rad)).toFloat()
        centerX + rx to centerY + ry
    }
    path.moveTo(rotated[0].first, rotated[0].second)
    path.lineTo(rotated[1].first, rotated[1].second)
    path.lineTo(rotated[2].first, rotated[2].second)
    path.close()
    drawPath(path, color)
}

private enum class PadZone { None, Up, Down, Left, Right, Ok, Back }

@Composable
fun EmulatorScreen(
    runtime: NarvalRuntime,
    entry: FapEntry? = null,
    settings: dev.narval.settings.SettingsStore? = null,
    onExit: () -> Unit,
) {
    var pixels by remember { mutableStateOf<IntArray?>(null) }
    var pressedKey by remember { mutableStateOf<NarvalRuntime.InputKey?>(null) }
    // Held-back timestamps are ordinary state, not compose state: the render
    // loop reads them every frame and they never drive recomposition.
    // Hard exit chord: holding left+back together past the threshold abandons
    // the runtime from any state, mirroring firmware-style force exit rather
    // than asking the app nicely. Single-key holds are ordinary input.
    val chordHold = remember {
        object {
            var leftSinceNanos = 0L
            var backSinceNanos = 0L
            var fired = false
        }
    }

    val backlightOn = settings?.lcdBacklight ?: true
    val effectContext = LocalContext.current.applicationContext
    val effectPlayer = remember(settings) {
        settings?.let {
            dev.narval.runtime.EffectPlayer(
                effectContext,
                vibrationEnabled = { it.vibrationEnabled },
                soundEnabled = { it.soundEnabled },
            )
        }
    }
    val irBlaster = remember { dev.narval.runtime.IrBlaster(effectContext) }
    val nfcReader = remember { dev.narval.runtime.NfcReader { runtime } }

    // compose may hand a themed ContextWrapper rather than the activity
    // itself; unwrap the chain or the reader-mode enable silently no-ops
    // and the system nfc handler keeps consuming tags with its sound.
    val nfcLocalContext = LocalContext.current
    val nfcActivity = remember(nfcLocalContext) {
        var ctx: android.content.Context? = nfcLocalContext
        while(ctx is android.content.ContextWrapper && ctx !is android.app.Activity) {
            ctx = ctx.baseContext
        }
        ctx as? android.app.Activity
    }
    DisposableEffect(runtime, settings?.nfcEnabled) {
        if(settings?.nfcEnabled != false) {
            nfcActivity?.let { nfcReader.enable(it) }
        }
        onDispose { nfcActivity?.let { nfcReader.disable(it) } }
    }

    LaunchedEffect(runtime) {
        while (true) {
            pixels = runtime.framebuffer()
            runtime.pollEffect()?.let { effectPlayer?.play(it) }
            if(settings?.infraredEnabled != false) {
                runtime.pollIr()?.let { irBlaster?.transmit(it) }
            }
            // The chord clocks from the later of the two presses: both keys
            // must be down together past the threshold.
            if (!chordHold.fired && chordHold.leftSinceNanos != 0L && chordHold.backSinceNanos != 0L &&
                System.nanoTime() - maxOf(chordHold.leftSinceNanos, chordHold.backSinceNanos) > 700_000_000L
            ) {
                chordHold.fired = true
                onExit()
                break
            }
            if (runtime.isFinished()) {
                // The guest application exited (back navigation or its own
                // lifecycle) — the firmware would land back in the loader
                // menu, so the shell returns to the library.
                onExit()
                break
            }
            delay(33)
        }
    }

    val activity = LocalContext.current as? Activity
    DisposableEffect(Unit) {
        val previous = activity?.requestedOrientation
        activity?.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        val window = activity?.window
        val insets = window?.let { WindowInsetsControllerCompat(it, it.decorView) }
        insets?.systemBarsBehavior =
            WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        insets?.hide(WindowInsetsCompat.Type.systemBars())
        onDispose {
            insets?.show(WindowInsetsCompat.Type.systemBars())
            if (previous != null) activity?.requestedOrientation = previous
        }
    }

    BackHandler(onBack = onExit)

    fun zoneAt(l: DeviceLayout, x: Float, y: Float): PadZone {
        fun dist(ax: Float, ay: Float, bx: Float, by: Float): Float {
            val dx = ax - bx
            val dy = ay - by
            return kotlin.math.sqrt(dx * dx + dy * dy)
        }
        if (dist(x, y, l.backCx, l.backCy) <= l.backR * 1.25f) return PadZone.Back
        if (dist(x, y, l.padCx, l.padCy) <= l.okR) return PadZone.Ok
        if (dist(x, y, l.padCx, l.padCy) <= l.padR) {
            val dx = x - l.padCx
            val dy = y - l.padCy
            return if (kotlin.math.abs(dx) > kotlin.math.abs(dy)) {
                if (dx > 0) PadZone.Right else PadZone.Left
            } else {
                if (dy > 0) PadZone.Down else PadZone.Up
            }
        }
        return PadZone.None
    }

    fun keyOf(zone: PadZone): NarvalRuntime.InputKey? = when (zone) {
        PadZone.Up -> NarvalRuntime.InputKey.Up
        PadZone.Down -> NarvalRuntime.InputKey.Down
        PadZone.Left -> NarvalRuntime.InputKey.Left
        PadZone.Right -> NarvalRuntime.InputKey.Right
        PadZone.Ok -> NarvalRuntime.InputKey.Ok
        PadZone.Back -> NarvalRuntime.InputKey.Back
        PadZone.None -> null
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0xFF111110)),
    ) {
        var layout by remember { mutableStateOf<DeviceLayout?>(null) }
        // Multi-touch: every finger owns the pad zone it grabbed, so chords
        // like right+ok behave exactly like physical simultaneous presses.
        val heldByPointer = remember { mutableMapOf<androidx.compose.ui.input.pointer.PointerId, NarvalRuntime.InputKey>() }
        Canvas(
            modifier = Modifier
                .fillMaxSize()
                .pointerInput(runtime) {
                    awaitPointerEventScope {
                        while (true) {
                            val event = awaitPointerEvent()
                            val l = layout ?: continue
                            for (change in event.changes) {
                                if (change.pressed && !change.previousPressed) {
                                    val key = keyOf(zoneAt(l, change.position.x, change.position.y))
                                    if (key != null) {
                                        heldByPointer[change.id] = key
                                        pressedKey = key
                                        when (key) {
                                            NarvalRuntime.InputKey.Left ->
                                                chordHold.leftSinceNanos = System.nanoTime()
                                            NarvalRuntime.InputKey.Back ->
                                                chordHold.backSinceNanos = System.nanoTime()
                                            else -> {}
                                        }
                                        runtime.injectInput(key, NarvalRuntime.InputType.Press)
                                    }
                                } else if (!change.pressed && change.previousPressed) {
                                    heldByPointer.remove(change.id)?.let { key ->
                                        when (key) {
                                            NarvalRuntime.InputKey.Left -> chordHold.leftSinceNanos = 0L
                                            NarvalRuntime.InputKey.Back -> chordHold.backSinceNanos = 0L
                                            else -> {}
                                        }
                                        runtime.injectInput(key, NarvalRuntime.InputType.Release)
                                        if (pressedKey == key) pressedKey = null
                                    }
                                }
                                if (change.pressed != change.previousPressed) change.consume()
                            }
                        }
                    }
                },
        ) {
            val l = DeviceLayout(size)
            layout = l
            drawDevice(l, pixels, pressedKey, backlight = backlightOn)
        }
    }
}

private fun DrawScope.drawFlipperMark(x: Float, y: Float, h: Float) {
    // Seven slanted glyphs spelling FLIPPER in the geometric style of the
    // shell print; kept abstract enough to be decoration, not a logo asset.
    val w = h * 0.52f
    val gap = h * 0.16f
    val slant = h * 0.18f
    val stroke = h * 0.16f
    val orange = Color(0xFFE8710A)
    fun bar(x0: Float, y0: Float, x1: Float, y1: Float) {
        drawLine(orange, Offset(x0, y0), Offset(x1, y1), strokeWidth = stroke)
    }
    var cx = x
    // F
    bar(cx, y + h, cx + slant, y); bar(cx + slant, y, cx + slant + w, y); bar(cx + slant * 0.5f, y + h * 0.5f, cx + slant * 0.5f + w * 0.8f, y + h * 0.5f)
    cx += w + gap
    // L
    bar(cx, y + h, cx + slant, y); bar(cx, y + h, cx + w, y + h)
    cx += w + gap
    // I
    bar(cx, y + h, cx + slant, y)
    cx += w * 0.5f + gap
    // P
    bar(cx, y + h, cx + slant, y); bar(cx + slant, y, cx + slant + w, y); bar(cx + slant + w, y, cx + slant * 0.5f + w, y + h * 0.5f); bar(cx + slant * 0.5f + w, y + h * 0.5f, cx + slant * 0.5f, y + h * 0.5f)
    cx += w + gap
    // P
    bar(cx, y + h, cx + slant, y); bar(cx + slant, y, cx + slant + w, y); bar(cx + slant + w, y, cx + slant * 0.5f + w, y + h * 0.5f); bar(cx + slant * 0.5f + w, y + h * 0.5f, cx + slant * 0.5f, y + h * 0.5f)
    cx += w + gap
    // E
    bar(cx, y + h, cx + slant, y); bar(cx + slant, y, cx + slant + w, y); bar(cx + slant * 0.5f, y + h * 0.5f, cx + slant * 0.5f + w * 0.7f, y + h * 0.5f); bar(cx, y + h, cx + w, y + h)
    cx += w + gap
    // R
    bar(cx, y + h, cx + slant, y); bar(cx + slant, y, cx + slant + w, y); bar(cx + slant + w, y, cx + slant * 0.5f + w, y + h * 0.5f); bar(cx + slant * 0.5f + w, y + h * 0.5f, cx + slant * 0.5f, y + h * 0.5f); bar(cx + slant * 0.4f, y + h * 0.55f, cx + w, y + h)
}

private fun DrawScope.drawDevice(
    l: DeviceLayout,
    pixels: IntArray?,
    pressedKey: NarvalRuntime.InputKey?,
    backlight: Boolean = true,
) {
    // Soft shadow beneath the shell, then the sculpted body with a vertical
    // plastic gradient and a thin darker seam along the bottom edge.
    drawRoundRect(
        color = Color(0x55000000),
        topLeft = Offset(l.bodyLeft + l.bodyW * 0.02f, l.bodyBottom - l.bodyH * 0.06f),
        size = Size(l.bodyW * 0.96f, l.bodyH * 0.1f),
        cornerRadius = CornerRadius(l.bodyH * 0.05f),
    )
    val bodyPath = deviceBodyPath(l)
    drawPath(
        path = bodyPath,
        brush = Brush.verticalGradient(
            colors = listOf(ShellTop, ShellBottom),
            startY = l.bodyTop,
            endY = l.bodyBottom,
        ),
    )
    drawPath(path = bodyPath, color = ShellEdge, style = Stroke(width = l.bodyH * 0.012f))

    // Wordmark below the screen: blocky slanted letterforms echoing the
    // device branding, drawn from primitives rather than embedded artwork.
    val logoY = l.bezelTop + l.bezelH + l.bodyH * 0.09f
    val logoH = l.bodyH * 0.09f
    val logoX = l.bezelLeft + l.bezelW * 0.5f - logoH * 2.6f
    drawFlipperMark(logoX, logoY, logoH)

    // Recessed black bezel around the lcd glass.
    drawRoundRect(
        color = BezelBlack,
        topLeft = Offset(l.bezelLeft, l.bezelTop),
        size = Size(l.bezelW, l.bezelH),
        cornerRadius = CornerRadius(l.bezelH * 0.09f),
    )
    // Amber glowing panel: the backlight bleeds slightly toward the bottom,
    // exactly like the real st7567 behind the acrylic window.
    val lcdColors = if (backlight) {
        listOf(LcdAmber, LcdAmberDim)
    } else {
        // Unlit st7567: pale greenish-gray plastic, no glow.
        listOf(Color(0xFF9AA48E), Color(0xFF7E8A72))
    }
    drawRoundRect(
        brush = Brush.verticalGradient(
            colors = lcdColors,
            startY = l.lcdTop,
            endY = l.lcdTop + l.lcdH,
        ),
        topLeft = Offset(l.lcdLeft, l.lcdTop),
        size = Size(l.lcdW, l.lcdH),
        cornerRadius = CornerRadius(2f),
    )
    if (pixels != null) {
        val cw = l.lcdW / 128f
        val ch = l.lcdH / 64f
        for (y in 0 until 64) {
            for (x in 0 until 128) {
                if (pixels[y * 128 + x] != 0) {
                    drawRect(
                        color = LcdPixel,
                        topLeft = Offset(l.lcdLeft + x * cw, l.lcdTop + y * ch),
                        size = Size(cw + 0.4f, ch + 0.4f),
                    )
                }
            }
        }
    }

    // Tiny rgb led window between screen and controls.
    drawCircle(
        color = Color(0xFF2E2A26),
        radius = l.bodyH * 0.028f,
        center = Offset(l.ledCx, l.ledCy),
    )

    // Directional rocker: single orange disc, with the rim shading of the
    // physical rubberized part. Pressing tilts the shading toward the edge
    // that is held, like the real rocker pivoting on its center.
    val padPressed = pressedKey in listOf(
        NarvalRuntime.InputKey.Up, NarvalRuntime.InputKey.Down,
        NarvalRuntime.InputKey.Left, NarvalRuntime.InputKey.Right,
    )
    drawCircle(
        color = EmbossDark,
        radius = l.padR * 1.04f,
        center = Offset(l.padCx, l.padCy + l.padR * 0.05f),
    )
    val tiltX = when (pressedKey) {
        NarvalRuntime.InputKey.Left -> -l.padR * 0.10f
        NarvalRuntime.InputKey.Right -> l.padR * 0.10f
        else -> 0f
    }
    val tiltY = when (pressedKey) {
        NarvalRuntime.InputKey.Up -> -l.padR * 0.10f
        NarvalRuntime.InputKey.Down -> l.padR * 0.10f
        else -> 0f
    }
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (padPressed) listOf(PadOrangeDark, PadOrange) else listOf(PadOrangeLight, PadOrange),
            center = Offset(l.padCx - l.padR * 0.3f + tiltX, l.padCy - l.padR * 0.3f + tiltY),
            radius = l.padR * 1.5f,
        ),
        radius = l.padR,
        center = Offset(l.padCx, l.padCy),
    )

    // Embossed direction triangles with light-shadow relief.
    val arrowR = l.padR * 0.62f
    val arrowSize = l.padR * 0.13f
    val directions = listOf(
        Triple(0f, -arrowR, 0f),
        Triple(0f, arrowR, 180f),
        Triple(-arrowR, 0f, -90f),
        Triple(arrowR, 0f, 90f),
    )
    for ((dx, dy, angle) in directions) {
        arrowTriangle(l.padCx + dx, l.padCy + dy + arrowSize * 0.16f, arrowSize, angle, EmbossLight.copy(alpha = 0.55f))
        arrowTriangle(l.padCx + dx, l.padCy + dy, arrowSize, angle, ArrowDebossed)
    }

    // Center ok cap.
    val okPressed = pressedKey == NarvalRuntime.InputKey.Ok
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (okPressed) listOf(PadOrangeDark, PadOrangeDark) else listOf(PadOrangeLight, PadOrangeDark),
            center = Offset(l.padCx - l.okR * 0.3f, l.padCy - l.okR * 0.3f),
            radius = l.okR * 1.6f,
        ),
        radius = if (okPressed) l.okR * 0.94f else l.okR,
        center = Offset(l.padCx, l.padCy),
    )
    drawCircle(
        color = EmbossDark.copy(alpha = 0.5f),
        radius = if (okPressed) l.okR * 0.94f else l.okR,
        center = Offset(l.padCx, l.padCy),
        style = Stroke(width = l.okR * 0.07f),
    )

    // Back button: smaller orange disc with the return arrow glyph.
    val backPressed = pressedKey == NarvalRuntime.InputKey.Back
    drawCircle(
        color = EmbossDark,
        radius = l.backR * 1.05f,
        center = Offset(l.backCx, l.backCy + l.backR * 0.05f),
    )
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (backPressed) listOf(PadOrangeDark, PadOrangeDark) else listOf(PadOrangeLight, PadOrange),
            center = Offset(l.backCx - l.backR * 0.3f, l.backCy - l.backR * 0.3f),
            radius = l.backR * 1.7f,
        ),
        radius = if (backPressed) l.backR * 0.93f else l.backR,
        center = Offset(l.backCx, l.backCy),
    )
    // Return-arrow glyph: hooked arrow pointing back, drawn as a small path.
    val gs = l.backR * 0.45f
    val glyph = Path().apply {
        moveTo(l.backCx + gs * 0.5f, l.backCy - gs * 0.55f)
        lineTo(l.backCx - gs * 0.15f, l.backCy - gs * 0.55f)
        lineTo(l.backCx - gs * 0.55f, l.backCy)
        lineTo(l.backCx - gs * 0.15f, l.backCy + gs * 0.55f)
        lineTo(l.backCx + gs * 0.5f, l.backCy + gs * 0.55f)
    }
    drawPath(glyph, color = ArrowDebossed, style = Stroke(width = gs * 0.22f))
    arrowTriangle(l.backCx - gs * 0.55f, l.backCy, gs * 0.34f, -90f, ArrowDebossed)
}
