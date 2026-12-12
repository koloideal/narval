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
    // Proportions measured popixel-wise off the vector reference illustration
    // (Pictures/Screenshots/2026-12-12_18-03-11.png): the shell aspect is
    // 2.37, and critically the screen and controls sit in the UPPER third of
    // the body — their centers are at 34% of body height, not vertically
    // centered. The lower half belongs to the wordmark. All x fractions are
    // of body width, all y fractions of body height.
    val bodyAspect = 2.37f
    val bodyW: Float
    val bodyH: Float
    val bodyLeft: Float
    val bodyTop: Float

    init {
        val widthFit = size.width * 0.84f
        val heightFit = size.height * 2.37f * 0.92f
        bodyW = minOf(widthFit, heightFit)
        bodyH = bodyW / bodyAspect
        bodyLeft = (size.width - bodyW) / 2f
        bodyTop = (size.height - bodyH) / 2f
    }
    val bodyRight = bodyLeft + bodyW
    val bodyBottom = bodyTop + bodyH
    val cx = (bodyLeft + bodyRight) / 2f
    val cy = (bodyTop + bodyBottom) / 2f

    fun bx(fx: Float) = bodyLeft + bodyW * fx
    fun by(fy: Float) = bodyTop + bodyH * fy

    // LCD module: black frame, thin light bezel ring, amber glass. The glass
    // in the reference is 1.82:1, but the active matrix inside stays a strict
    // 2:1 128x64, centered with a small margin.
    val frameLeft = bx(0.239f)
    val frameTop = by(0.069f)
    val frameW = bodyW * 0.389f
    val frameH = bodyH * 0.541f
    val frameRadius = bodyH * 0.045f
    val glassInset = bodyH * 0.041f
    val glassLeft = frameLeft + glassInset
    val glassTop = frameTop + glassInset
    val glassW = frameW - glassInset * 2f
    val glassH = frameH - glassInset * 2f
    val lcdW = glassW * 0.94f
    val lcdH = lcdW / 2f
    val lcdLeft = glassLeft + (glassW - lcdW) / 2f
    val lcdTop = glassTop + (glassH - lcdH) / 2f

    // Directional disc: same horizontal line as the screen center, upper third.
    val padR = bodyH * 0.238f
    val padCx = bx(0.759f)
    val padCy = by(0.338f)
    val okR = padR * 0.33f

    // Back: small satellite disc, noticeably further lower-right of the disc
    // than a ring neighbor — it sits almost at the body edge.
    val backR = bodyH * 0.071f
    val backCx = bx(0.907f)
    val backCy = by(0.502f)

    val ledCx = bx(0.660f)
    val ledCy = by(0.576f)

    // Wordmark: centered horizontally, low in the body.
    val logoCx = bx(0.50f)
    val logoCy = by(0.827f)
    val logoH = bodyH * 0.113f

    // Bottom-right slot outline (speaker/mic stylization of the reference).
    val slotCx = bx(0.79f)
    val slotCy = by(0.945f)
    val slotW = bodyW * 0.115f
    val slotH = bodyH * 0.022f
}

private fun DrawScope.deviceBodyPath(l: DeviceLayout): Path {
    // Silhouette vertices traced off the reference: flat top, a pointed left
    // wing vertex at 55% height, a flared right shoulder that runs nearly
    // vertical down the right edge, and a long flat bottom. Corner rounding
    // comes from the round stroke join when the outline is drawn.
    fun vx(fx: Float, fy: Float) = l.bx(fx) to l.by(fy)
    val pts = listOf(
        vx(0.200f, 0.005f),  // top edge left end
        vx(0.845f, 0.005f),  // top edge right end
        vx(0.930f, 0.180f),  // right shoulder flare
        vx(0.990f, 0.420f),  // shoulder settles into the vertical right edge
        vx(0.995f, 0.800f),  // right edge bottom
        vx(0.940f, 0.995f),  // bottom-right chamfer
        vx(0.130f, 0.995f),  // bottom edge
        vx(0.010f, 0.590f),  // lower-left taper into the wing vertex
        vx(0.000f, 0.545f),  // left wing vertex — widest point of the shell
        vx(0.080f, 0.260f),  // upper-left wing
    )
    return Path().apply {
        moveTo(pts[0].first, pts[0].second)
        for (i in 1 until pts.size) lineTo(pts[i].first, pts[i].second)
        close()
    }
}

private fun DrawScope.deviceSeamPath(l: DeviceLayout): Path {
    // The inner panel seam of the reference: parallels the top edge and both
    // wings inset, then abandons the silhouette and sweeps into a horizontal
    // run underneath the screen and controls — the boundary of the upper
    // face plate. It never follows the lower body taper.
    fun vx(fx: Float, fy: Float) = l.bx(fx) to l.by(fy)
    val pts = listOf(
        vx(0.232f, 0.056f),  // top edge left end
        vx(0.815f, 0.056f),  // top edge right end
        vx(0.885f, 0.200f),  // right shoulder parallel
        vx(0.940f, 0.430f),  // right edge parallel
        vx(0.945f, 0.570f),  // down alongside the back button
        vx(0.920f, 0.680f),  // sweep under the back button
        vx(0.840f, 0.710f),  // settle into the horizontal run
        vx(0.150f, 0.700f),  // horizontal run under the screen
        vx(0.100f, 0.620f),  // sweep up-left toward the wing vertex
        vx(0.095f, 0.560f),  // seam wing vertex
        vx(0.155f, 0.270f),  // upper-left wing parallel
    )
    return Path().apply {
        moveTo(pts[0].first, pts[0].second)
        for (i in 1 until pts.size) lineTo(pts[i].first, pts[i].second)
        close()
    }
}

private fun trianglePath(centerX: Float, centerY: Float, size: Float, angleDeg: Float): Path {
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
    return path
}

private fun DrawScope.arrowTriangle(centerX: Float, centerY: Float, size: Float, angleDeg: Float, color: Color) {
    drawPath(trianglePath(centerX, centerY, size, angleDeg), color)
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
        // Hit zones run slightly generous versus the drawn parts: the disc is
        // proportionally smaller after the geometry correction, and thumbs
        // are not cursors.
        if (dist(x, y, l.backCx, l.backCy) <= l.backR * 1.6f) return PadZone.Back
        if (dist(x, y, l.padCx, l.padCy) <= l.okR * 1.15f) return PadZone.Ok
        if (dist(x, y, l.padCx, l.padCy) <= l.padR * 1.18f) {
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

    // Inner panel seam: thin dark line-work enclosing the upper face plate.
    drawPath(
        path = deviceSeamPath(l),
        color = Color(0xFF3A3630),
        style = Stroke(width = l.bodyH * 0.008f),
    )

    // Wordmark low in the body, horizontally centered.
    drawFlipperMark(l.logoCx - l.logoH * 2.6f, l.logoCy - l.logoH * 0.5f, l.logoH)

    // Bottom-right slot outline.
    drawRoundRect(
        color = Color(0xFF3A3630),
        topLeft = Offset(l.slotCx - l.slotW / 2f, l.slotCy - l.slotH / 2f),
        size = Size(l.slotW, l.slotH),
        cornerRadius = CornerRadius(l.slotH / 2f),
        style = Stroke(width = l.bodyH * 0.006f),
    )

    // Screen module: black frame, thin light bezel ring, amber glass.
    drawRoundRect(
        color = BezelBlack,
        topLeft = Offset(l.frameLeft, l.frameTop),
        size = Size(l.frameW, l.frameH),
        cornerRadius = CornerRadius(l.frameRadius),
    )
    drawRoundRect(
        color = ShellTop,
        topLeft = Offset(l.frameLeft + l.glassInset * 0.55f, l.frameTop + l.glassInset * 0.55f),
        size = Size(l.frameW - l.glassInset * 1.1f, l.frameH - l.glassInset * 1.1f),
        cornerRadius = CornerRadius(l.frameRadius * 0.8f),
    )
    // Amber glowing panel: the backlight bleeds slightly toward the bottom,
    // exactly like the real st7567 behind the acrylic window.
    val lcdColors = if (backlight) {
        listOf(LcdAmber, LcdAmberDim)
    } else {
        // Unlit st7567: pale greenish-gray plastic, no glow.
        listOf(Color(0xFF9AA48E), Color(0xFF7E8A72))
    }
    // The whole glass glows amber; the 2:1 active matrix sits centered inside.
    drawRoundRect(
        brush = Brush.verticalGradient(
            colors = lcdColors,
            startY = l.glassTop,
            endY = l.glassTop + l.glassH,
        ),
        topLeft = Offset(l.glassLeft, l.glassTop),
        size = Size(l.glassW, l.glassH),
        cornerRadius = CornerRadius(l.frameRadius * 0.5f),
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

    // Tiny led window left-below the disc: a small ring in the reference.
    drawCircle(
        color = Color(0xFF3A3630),
        radius = l.bodyH * 0.018f,
        center = Offset(l.ledCx, l.ledCy),
        style = Stroke(width = l.bodyH * 0.006f),
    )

    // Directional disc in the reference's line-art style: orange face with a
    // black rim, a thin detached outer ring around it, OUTLINE triangles for
    // the directions and an outline ring for ok. Pressed keys fill solid —
    // the interactive feedback the static illustration cannot show.
    val ink = Color(0xFF1A1712)
    val padPressed = pressedKey in listOf(
        NarvalRuntime.InputKey.Up, NarvalRuntime.InputKey.Down,
        NarvalRuntime.InputKey.Left, NarvalRuntime.InputKey.Right,
    )
    // Detached thin outer ring first, then rim shadow, then the face.
    drawCircle(
        color = ink,
        radius = l.padR * 1.17f,
        center = Offset(l.padCx, l.padCy),
        style = Stroke(width = l.bodyH * 0.007f),
    )
    drawCircle(
        color = ink,
        radius = l.padR * 1.02f,
        center = Offset(l.padCx, l.padCy),
    )
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (padPressed) listOf(PadOrangeDark, PadOrange) else listOf(PadOrangeLight, PadOrange),
            center = Offset(l.padCx - l.padR * 0.3f, l.padCy - l.padR * 0.3f),
            radius = l.padR * 1.5f,
        ),
        radius = l.padR * 0.94f,
        center = Offset(l.padCx, l.padCy),
    )

    // Outline direction triangles; the held one fills in solid.
    val arrowR = l.padR * 0.60f
    val arrowSize = l.padR * 0.17f
    val directions = listOf(
        Triple(0f, -arrowR, 0f),
        Triple(0f, arrowR, 180f),
        Triple(-arrowR, 0f, -90f),
        Triple(arrowR, 0f, 90f),
    )
    val keyFor = listOf(
        NarvalRuntime.InputKey.Up, NarvalRuntime.InputKey.Down,
        NarvalRuntime.InputKey.Left, NarvalRuntime.InputKey.Right,
    )
    for ((index, triple) in directions.withIndex()) {
        val (dx, dy, angle) = triple
        val held = pressedKey == keyFor[index]
        val tri = trianglePath(l.padCx + dx, l.padCy + dy, arrowSize, angle)
        if (held) {
            drawPath(tri, ink)
        } else {
            drawPath(tri, ink, style = Stroke(width = l.bodyH * 0.010f))
        }
    }

    // Center ok: black ring with orange interior, fills while held.
    val okPressed = pressedKey == NarvalRuntime.InputKey.Ok
    drawCircle(
        color = if (okPressed) ink else PadOrange,
        radius = l.okR,
        center = Offset(l.padCx, l.padCy),
    )
    drawCircle(
        color = ink,
        radius = l.okR,
        center = Offset(l.padCx, l.padCy),
        style = Stroke(width = l.okR * 0.28f),
    )

    // Back button: same line-art treatment — thin detached outer ring, black
    // rim, orange face, hooked return glyph.
    val backPressed = pressedKey == NarvalRuntime.InputKey.Back
    drawCircle(
        color = ink,
        radius = l.backR * 1.22f,
        center = Offset(l.backCx, l.backCy),
        style = Stroke(width = l.bodyH * 0.006f),
    )
    drawCircle(
        color = ink,
        radius = l.backR * 1.02f,
        center = Offset(l.backCx, l.backCy),
    )
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (backPressed) listOf(PadOrangeDark, PadOrangeDark) else listOf(PadOrangeLight, PadOrange),
            center = Offset(l.backCx - l.backR * 0.3f, l.backCy - l.backR * 0.3f),
            radius = l.backR * 1.7f,
        ),
        radius = l.backR * 0.92f,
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
    drawPath(glyph, color = ink, style = Stroke(width = gs * 0.22f))
    arrowTriangle(l.backCx - gs * 0.55f, l.backCy, gs * 0.34f, -90f, ink)
}
