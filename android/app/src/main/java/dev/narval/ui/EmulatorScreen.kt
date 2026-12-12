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
import androidx.compose.ui.graphics.drawscope.clipPath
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
    val bodyAspect = 2.501f  // authoritative: 100.3 x 40.1 mm per the tech spec
    val bodyW: Float
    val bodyH: Float
    val bodyLeft: Float
    val bodyTop: Float

    init {
        val widthFit = size.width * 0.84f
        val heightFit = size.height * 2.501f * 0.92f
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

    // LCD module per the official dimension render: black frame wall is thin
    // but present, amber glass inside measures 40.6 x 20.5 mm — nearly 2:1,
    // so the active matrix fills it almost completely.
    val frameLeft = bx(0.239f)
    val frameTop = by(0.109f)
    val frameW = bodyW * 0.382f
    val frameH = bodyH * 0.572f
    val frameRadius = bodyH * 0.045f
    val glassInsetX = bodyW * 0.010f
    val glassInsetY = bodyH * 0.020f
    val glassLeft = frameLeft + glassInsetX
    val glassTop = frameTop + glassInsetY
    val glassW = frameW - glassInsetX * 2f
    val glassH = frameH - glassInsetY * 2f
    val lcdW = glassW * 0.874f
    val lcdH = lcdW / 2f
    val lcdLeft = glassLeft + (glassW - lcdW) / 2f
    val lcdTop = glassTop + (glassH - lcdH) / 2f

    // Directional disc: 21.1 mm across — over half the body height — level
    // with the glass center at 39.6% height.
    val padR = bodyH * 0.263f
    val padCx = bx(0.759f)
    val padCy = by(0.395f)
    val okR = padR * 0.34f

    // Back: 6.7 mm across, a third of the disc, its center a third of the
    // disc radius below the disc center — lower-right, not level.
    val backR = bodyH * 0.084f
    val backCx = bx(0.903f)
    val backCy = by(0.586f)

    // Status led: tiny dot below the glass bottom-right corner.
    val ledCx = bx(0.651f)
    val ledCy = by(0.655f)

    // Wordmark: low, slightly right of center.
    val logoCx = bx(0.548f)
    val logoCy = by(0.90f)
    val logoH = bodyH * 0.09f

    // The bottom face strip: a thin sliver at the very bottom of the shell.
    val stripSeamY = by(0.955f)
    val slotCx = bx(0.763f)
    val slotCy = by(0.975f)
    val slotW = bodyW * 0.119f
    val slotH = bodyH * 0.028f
    val sdIconCx = bx(0.679f)
    val lanyardCx = bx(0.955f)
    val lanyardCy = by(0.970f)
}

private fun roundedPolygon(pts: List<Pair<Float, Float>>, radii: List<Float>): Path {
    // Every corner rounded by pulling back along both edges and bridging with
    // a quadratic through the true vertex — the product shell has no sharp
    // corners anywhere, only tighter and wider radii.
    val n = pts.size
    val path = Path()
    fun dist(a: Pair<Float, Float>, b: Pair<Float, Float>): Float {
        val dx = a.first - b.first
        val dy = a.second - b.second
        return kotlin.math.sqrt(dx * dx + dy * dy)
    }
    data class Cut(val entry: Pair<Float, Float>, val exit: Pair<Float, Float>)
    val cuts = (0 until n).map { i ->
        val prev = pts[(i + n - 1) % n]
        val cur = pts[i]
        val next = pts[(i + 1) % n]
        val r = radii[i]
        val dPrev = dist(cur, prev)
        val dNext = dist(cur, next)
        val rp = minOf(r, dPrev * 0.49f)
        val rn = minOf(r, dNext * 0.49f)
        val entry = cur.first + (prev.first - cur.first) / dPrev * rp to
            cur.second + (prev.second - cur.second) / dPrev * rp
        val exit = cur.first + (next.first - cur.first) / dNext * rn to
            cur.second + (next.second - cur.second) / dNext * rn
        Cut(entry, exit)
    }
    path.moveTo(cuts[0].entry.first, cuts[0].entry.second)
    for (i in 0 until n) {
        val cur = pts[i]
        val cut = cuts[i]
        path.quadraticTo(cur.first, cur.second, cut.exit.first, cut.exit.second)
        val nextCut = cuts[(i + 1) % n]
        path.lineTo(nextCut.entry.first, nextCut.entry.second)
    }
    path.close()
    return path
}

private fun DrawScope.deviceBodyPath(l: DeviceLayout): Path {
    // Silhouette per the official dimension render's measured profile: the
    // top edge is flat across 15-89% of the width, the right end flares out
    // and then runs nearly VERTICAL for the lower half, the left end tapers
    // to a rounded point at 57% height — the body's only sharp-ish feature.
    fun vx(fx: Float, fy: Float) = l.bx(fx) to l.by(fy)
    val pts = listOf(
        vx(0.150f, 0.008f),  // top edge left end
        vx(0.885f, 0.008f),  // top edge right end
        vx(0.950f, 0.150f),  // right shoulder flare
        vx(0.995f, 0.420f),  // shoulder settles into the vertical right edge
        vx(1.000f, 0.880f),  // right edge plateau end
        vx(0.940f, 0.985f),  // bottom-right corner
        vx(0.105f, 0.985f),  // bottom edge left end
        vx(0.000f, 0.570f),  // left vertex — widest point of the shell
    )
    val radii = listOf(
        l.bodyH * 0.09f,   // top-left shoulder
        l.bodyH * 0.09f,   // top-right shoulder
        l.bodyH * 0.13f,   // right shoulder flare
        l.bodyH * 0.10f,   // into the right edge
        l.bodyH * 0.08f,   // right edge lower
        l.bodyH * 0.09f,   // bottom-right corner
        l.bodyH * 0.09f,   // bottom-left corner
        l.bodyH * 0.07f,   // left vertex — tightest radius on the shell
    )
    return roundedPolygon(pts, radii)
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

// The brand wordmark is a bold italic PIXEL font: five-by-eight cell grid,
// stems two cells thick, rows shear-shifted for the slant, squares visible
// at the edges. Bitmaps read bottom-up slant exactly like the shell print.
private val WordmarkGlyphs = mapOf(
    'F' to listOf(
        "11111",
        "11...",
        "11...",
        "1111.",
        "11...",
        "11...",
        "11...",
        "11...",
    ),
    'L' to listOf(
        "11...",
        "11...",
        "11...",
        "11...",
        "11...",
        "11...",
        "11...",
        "11111",
    ),
    'I' to listOf(
        "11111",
        ".111.",
        ".111.",
        ".111.",
        ".111.",
        ".111.",
        ".111.",
        "11111",
    ),
    'P' to listOf(
        "1111.",
        "11.11",
        "11.11",
        "1111.",
        "11...",
        "11...",
        "11...",
        "11...",
    ),
    'E' to listOf(
        "11111",
        "11...",
        "11...",
        "1111.",
        "11...",
        "11...",
        "11...",
        "11111",
    ),
    'R' to listOf(
        "1111.",
        "11.11",
        "11.11",
        "1111.",
        "11.1.",
        "11.11",
        "11.11",
        "11.11",
    ),
)

private fun DrawScope.drawFlipperMark(centerX: Float, centerY: Float, h: Float) {
    // Pixel size derives from glyph height (8 cells); the italic shear leans
    // each row right as it goes up, matching the shell print's slant.
    val cell = h / 8f
    val cellW = cell * 1.55f
    val shear = cellW * 0.45f
    val advance = cellW * 6.0f
    val word = "FLIPPER"
    val totalW = advance * word.length - cellW * 1.2f
    val orange = Color(0xFFE8710A)
    var x0 = centerX - totalW / 2f
    val y0 = centerY - h / 2f
    for (ch in word) {
        val rows = WordmarkGlyphs[ch] ?: continue
        for (row in rows.indices) {
            val line = rows[row]
            // rows[0] is the TOP of the glyph; shear grows toward the top.
            val lean = (rows.size - 1 - row) * shear
            for (col in line.indices) {
                if (line[col] == '1') {
                    drawRect(
                        color = orange,
                        topLeft = Offset(x0 + col * cellW + lean, y0 + row * cell),
                        size = Size(cellW * 0.96f, cell * 0.96f),
                    )
                }
            }
        }
        x0 += advance
    }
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

    // The bottom face strip: a shallow curved band separated by the shell
    // split seam, slightly shadowed — this is where the sd slot and the
    // lanyard hole live, on the bottom face, not the front.
    clipPath(bodyPath) {
        val strip = Path().apply {
            val leftX = l.bx(0.0f)
            val rightX = l.bx(1.0f)
            moveTo(leftX, l.stripSeamY)
            lineTo(rightX, l.stripSeamY)
            lineTo(rightX, l.bodyBottom + 4f)
            lineTo(leftX, l.bodyBottom + 4f)
            close()
        }
        drawPath(
            path = strip,
            brush = Brush.verticalGradient(
                colors = listOf(ShellBottom, Color(0xFFB9B3A6)),
                startY = l.stripSeamY,
                endY = l.bodyBottom,
            ),
        )
        drawLine(
            color = Color(0xFF8F897D),
            start = Offset(l.bx(0.0f), l.stripSeamY),
            end = Offset(l.bx(1.0f), l.stripSeamY),
            strokeWidth = l.bodyH * 0.008f,
        )
        // SD slot: recessed horizontal slit with a dark interior; the tiny
        // sd card pictogram sits to its left on the strip; the lanyard hole
        // is the small vertical slot near the right end.
        drawRoundRect(
            color = Color(0xFF4A443C),
            topLeft = Offset(l.slotCx - l.slotW / 2f, l.slotCy - l.slotH / 2f),
            size = Size(l.slotW, l.slotH),
            cornerRadius = CornerRadius(l.slotH / 2f),
        )
        drawRoundRect(
            color = Color(0xFF6E685E),
            topLeft = Offset(l.slotCx - l.slotW / 2f, l.slotCy - l.slotH / 2f - l.slotH * 0.18f),
            size = Size(l.slotW, l.slotH * 0.35f),
            cornerRadius = CornerRadius(l.slotH * 0.18f),
        )
        val sdS = l.bodyH * 0.030f
        val sdIcon = Path().apply {
            val x0 = l.sdIconCx - sdS / 2f
            val y0 = l.slotCy - sdS * 0.55f
            moveTo(x0, y0)
            lineTo(x0 + sdS * 0.72f, y0)
            lineTo(x0 + sdS, y0 + sdS * 0.28f)
            lineTo(x0 + sdS, y0 + sdS * 1.1f)
            lineTo(x0, y0 + sdS * 1.1f)
            close()
        }
        drawPath(sdIcon, color = Color(0xFF8F897D), style = Stroke(width = l.bodyH * 0.007f))
        drawRoundRect(
            color = Color(0xFF4A443C),
            topLeft = Offset(l.lanyardCx - l.slotH * 0.9f, l.lanyardCy - l.slotH * 0.5f),
            size = Size(l.slotH * 1.8f, l.slotH * 2.2f),
            cornerRadius = CornerRadius(l.slotH * 0.9f),
        )
    }

    // Wordmark low in the body, horizontally centered.
    drawFlipperMark(l.logoCx, l.logoCy, l.logoH)

    // Screen module: thin dark bezel edge, then the amber glass — the photos
    // show no thick black frame, the glass runs nearly to the module edge.
    drawRoundRect(
        color = BezelBlack,
        topLeft = Offset(l.frameLeft, l.frameTop),
        size = Size(l.frameW, l.frameH),
        cornerRadius = CornerRadius(l.frameRadius),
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

    // Directional disc per the product photos: a matte orange disc sitting
    // in a shallow circular recess of the shell, debossed hollow triangles
    // in darker orange, and the center ok a smooth convex dome — no black
    // anywhere. Held keys fill their triangle and darken the dome.
    val deboss = Color(0xFFD95F00)
    val recessShadow = Color(0x22000000)
    val recessLight = Color(0x44FFFFFF)
    val padPressed = pressedKey in listOf(
        NarvalRuntime.InputKey.Up, NarvalRuntime.InputKey.Down,
        NarvalRuntime.InputKey.Left, NarvalRuntime.InputKey.Right,
    )
    // Shallow shell recess: shadowed lower edge, lit upper edge.
    drawCircle(
        color = recessShadow,
        radius = l.padR * 1.06f,
        center = Offset(l.padCx, l.padCy + l.padR * 0.03f),
    )
    drawCircle(
        color = recessLight,
        radius = l.padR * 1.06f,
        center = Offset(l.padCx, l.padCy - l.padR * 0.02f),
    )
    // Matte disc: nearly flat, a whisper of top-left light.
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (padPressed) listOf(PadOrangeDark, PadOrangeDark) else listOf(PadOrangeLight, PadOrange),
            center = Offset(l.padCx - l.padR * 0.35f, l.padCy - l.padR * 0.35f),
            radius = l.padR * 1.6f,
        ),
        radius = l.padR,
        center = Offset(l.padCx, l.padCy),
    )

    // Debossed hollow direction triangles; the held one fills in solid.
    val arrowR = l.padR * 0.62f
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
            drawPath(tri, deboss)
        } else {
            drawPath(tri, deboss, style = Stroke(width = l.padR * 0.045f))
        }
    }

    // Center ok: convex dome, lit top-left, no outline; pressed flattens it.
    val okPressed = pressedKey == NarvalRuntime.InputKey.Ok
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (okPressed) {
                listOf(PadOrangeDark, PadOrangeDark)
            } else {
                listOf(Color(0xFFFFB066), PadOrange, PadOrangeDark)
            },
            center = Offset(l.padCx - l.okR * 0.4f, l.padCy - l.okR * 0.4f),
            radius = l.okR * 2.2f,
        ),
        radius = if (okPressed) l.okR * 0.96f else l.okR,
        center = Offset(l.padCx, l.padCy),
    )
    if (!okPressed) {
        drawCircle(
            color = Color(0x44FFFFFF),
            radius = l.okR * 0.45f,
            center = Offset(l.padCx - l.okR * 0.28f, l.padCy - l.okR * 0.30f),
        )
    }

    // Back button: same shallow recess and matte orange face. The glyph is
    // the firmware's curled return arrow — a hook sweeping counterclockwise
    // over the top with a triangular head pointing left at its end.
    val backPressed = pressedKey == NarvalRuntime.InputKey.Back
    drawCircle(
        color = recessShadow,
        radius = l.backR * 1.10f,
        center = Offset(l.backCx, l.backCy + l.backR * 0.03f),
    )
    drawCircle(
        color = recessLight,
        radius = l.backR * 1.10f,
        center = Offset(l.backCx, l.backCy - l.backR * 0.02f),
    )
    drawCircle(
        brush = Brush.radialGradient(
            colors = if (backPressed) listOf(PadOrangeDark, PadOrangeDark) else listOf(PadOrangeLight, PadOrange),
            center = Offset(l.backCx - l.backR * 0.3f, l.backCy - l.backR * 0.3f),
            radius = l.backR * 1.7f,
        ),
        radius = if (backPressed) l.backR * 0.95f else l.backR,
        center = Offset(l.backCx, l.backCy),
    )
    // Curled hook: a wide U sweeping from lower right up and over the top,
    // ending upper-left where the triangular head points back.
    val gs = l.backR * 0.52f
    val hook = Path().apply {
        moveTo(l.backCx + gs * 0.45f, l.backCy + gs * 0.35f)
        cubicTo(
            l.backCx + gs * 0.75f, l.backCy - gs * 0.45f,
            l.backCx + gs * 0.1f, l.backCy - gs * 0.95f,
            l.backCx - gs * 0.35f, l.backCy - gs * 0.55f,
        )
    }
    drawPath(hook, color = deboss, style = Stroke(width = gs * 0.24f))
    arrowTriangle(l.backCx - gs * 0.35f, l.backCy - gs * 0.5f, gs * 0.34f, -105f, deboss)
}
