package dev.narval.ui

import android.app.Activity
import android.content.pm.ActivityInfo
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.clickable
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.CanvasDrawScope
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import dev.narval.library.FapEntry
import dev.narval.runtime.NarvalRuntime
import kotlin.math.acos
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

// Palette sampled off the product photo (assets/flipper_geometry): matte
// off-white plastic whose facets differ only by lighting, red-leaning orange
// controls, and a flat orange backlit lcd with brown pixels.
private val ShellFace = Color(0xFFE6E7E3)
private val ShellFaceLow = Color(0xFFDFE0DC)
private val ShellBevelTop = Color(0xFFF3F3F0)
private val ShellFacetUpper = Color(0xFFEDEDEA)
private val ShellFacetLower = Color(0xFFCBCAC6)
private val ShellBand = Color(0xFFD8D8D4)
private val ShellBandLow = Color(0xFFC5C4C0)
private val ShellChamfer = Color(0xFFDBDBD7)
private val ShellSide = Color(0xFFCDCCC8)
private val ShellUnder = Color(0xFFB4B2AD)
private val ShellUnderLow = Color(0xFF9F9D98)
private val ShellRecess = Color(0xFFCFCFCB)
private val BezelRimDark = Color(0xFF9C9D99)
private val LcdTop = Color(0xFFFC8A2E)
private val LcdBottom = Color(0xFFFDA04C)
private val LcdPixel = Color(0xE6431C06)
private val PadFace = Color(0xFFDE6F24)
private val PadFaceTop = Color(0xFFE47A30)
private val PadFaceLow = Color(0xFFD2641C)
private val PadRim = Color(0xFFB9561A)
private val PadRaised = Color(0xFFE9853F)
private val PadPressed = Color(0xFFC25C1C)
private val WordmarkOrange = Color(0xFFEC6519)

private class DeviceLayout(val size: Size) {
    // All x fractions are of body width, all y of body height, origin at the
    // front-view bounding box of the 100.3 x 40.1 mm shell. Source of every
    // number: assets/flipper_geometry/GEOMETRY.md.
    val bodyAspect = 2.501f
    // The underside sliver (bottom face seen from slightly below, where the
    // sd slot and lanyard hole live) hangs below the front silhouette.
    val underDepthFrac = 0.075f
    val bodyW: Float
    val bodyH: Float
    val bodyLeft: Float
    val bodyTop: Float

    init {
        val widthFit = size.width * 0.86f
        val heightFit = size.height * 0.90f / (1f + underDepthFrac) * bodyAspect
        bodyW = minOf(widthFit, heightFit)
        bodyH = bodyW / bodyAspect
        bodyLeft = (size.width - bodyW) / 2f
        bodyTop = (size.height - bodyH * (1f + underDepthFrac)) / 2f
    }
    val bodyRight = bodyLeft + bodyW
    val bodyBottom = bodyTop + bodyH
    val underDepth = bodyH * underDepthFrac

    fun bx(fx: Float) = bodyLeft + bodyW * fx
    fun by(fy: Float) = bodyTop + bodyH * fy
    fun p(fx: Float, fy: Float) = Offset(bx(fx), by(fy))

    // Outer silhouette: flat top, long shallow chamfer into the left nose,
    // short chamfer at top-right into a vertical right side, flat bottom.
    val outer = listOf(
        p(0.150f, 0.012f), p(0.862f, 0.012f), p(0.997f, 0.400f),
        p(1.000f, 0.930f), p(0.962f, 0.995f), p(0.112f, 0.995f), p(0.000f, 0.575f),
    )
    val outerRadii = listOf(0.10f, 0.10f, 0.12f, 0.08f, 0.08f, 0.08f, 0.07f).map { it * bodyH }

    // Flat front plateau; everything between it and the outline is a facet.
    val plateau = listOf(
        p(0.238f, 0.068f), p(0.845f, 0.068f), p(0.957f, 0.405f),
        p(0.968f, 0.800f), p(0.163f, 0.800f), p(0.098f, 0.520f),
    )
    val plateauRadii = List(6) { bodyH * 0.03f }

    // LCD module: thin pale rim around the recessed glass.
    val frameLeft = bx(0.239f)
    val frameTop = by(0.109f)
    val frameW = bodyW * 0.382f
    val frameH = bodyH * 0.572f
    val frameRadius = bodyH * 0.05f
    val rim = bodyH * 0.014f
    val glassLeft = frameLeft + rim
    val glassTop = frameTop + rim
    val glassW = frameW - rim * 2f
    val glassH = frameH - rim * 2f
    val lcdW = glassW * 0.95f
    val lcdH = lcdW / 2f
    val lcdLeft = glassLeft + (glassW - lcdW) / 2f
    val lcdTop = glassTop + (glassH - lcdH) / 2f

    // Directional disc 21.1 mm across, level with the glass center.
    val padR = bodyH * 0.263f
    val padCx = bx(0.759f)
    val padCy = by(0.395f)
    val okR = padR * 0.34f

    // Back: a third of the disc, lower-right of it.
    val backR = bodyH * 0.084f
    val backCx = bx(0.903f)
    val backCy = by(0.586f)

    val ledCx = bx(0.651f)
    val ledCy = by(0.655f)

    // Wordmark on the lower band: spans 0.336..0.758 of the width.
    val logoCx = bx(0.547f)
    val logoCy = by(0.905f)
    val logoW = bodyW * 0.422f

    val underCy = bodyBottom + underDepth * 0.45f
    val slotCx = bx(0.763f)
    val slotW = bodyW * 0.119f
    val slotH = bodyH * 0.034f
    val sdIconCx = bx(0.690f)
    val lanyardCx = bx(0.948f)
}

private fun roundedPolygon(pts: List<Offset>, radii: List<Float>): Path {
    // Every corner rounded by pulling back along both edges and bridging with
    // a quadratic through the true vertex — the product shell has no sharp
    // corners anywhere, only tighter and wider radii.
    val n = pts.size
    val path = Path()
    data class Cut(val entry: Offset, val exit: Offset)
    val cuts = (0 until n).map { i ->
        val prev = pts[(i + n - 1) % n]
        val cur = pts[i]
        val next = pts[(i + 1) % n]
        val dPrev = (prev - cur).getDistance()
        val dNext = (next - cur).getDistance()
        val rp = minOf(radii[i], dPrev * 0.49f)
        val rn = minOf(radii[i], dNext * 0.49f)
        Cut(cur + (prev - cur) * (rp / dPrev), cur + (next - cur) * (rn / dNext))
    }
    path.moveTo(cuts[0].entry.x, cuts[0].entry.y)
    for (i in 0 until n) {
        val cur = pts[i]
        path.quadraticTo(cur.x, cur.y, cuts[i].exit.x, cuts[i].exit.y)
        val nextCut = cuts[(i + 1) % n]
        path.lineTo(nextCut.entry.x, nextCut.entry.y)
    }
    path.close()
    return path
}

private fun polygonOf(pts: List<Offset>): Path = Path().apply {
    moveTo(pts[0].x, pts[0].y)
    for (i in 1 until pts.size) lineTo(pts[i].x, pts[i].y)
    close()
}

// Convex hull of two circles: the single shallow recess the disc and the back
// button share on the real shell.
private fun twoCircleHull(c1: Offset, r1: Float, c2: Offset, r2: Float): Path {
    val d = (c2 - c1).getDistance()
    val theta = Math.toDegrees(atan2((c2.y - c1.y).toDouble(), (c2.x - c1.x).toDouble())).toFloat()
    val phi = Math.toDegrees(acos(((r1 - r2) / d).toDouble())).toFloat()
    return Path().apply {
        arcTo(Rect(c1, r1), theta + phi, 360f - 2f * phi, true)
        arcTo(Rect(c2, r2), theta - phi, 2f * phi, false)
        close()
    }
}

private fun trianglePath(centerX: Float, centerY: Float, size: Float, angleDeg: Float): Path {
    val rad = Math.toRadians(angleDeg.toDouble())
    val path = Path()
    val pts = listOf(
        0f to -size,
        -size * 0.8f to size * 0.55f,
        size * 0.8f to size * 0.55f,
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

private enum class PadZone { None, Up, Down, Left, Right, Ok, Back }

@Composable
fun EmulatorScreen(
    runtime: NarvalRuntime,
    entry: FapEntry? = null,
    settings: dev.narval.settings.SettingsStore? = null,
    onExit: (crashError: String?) -> Unit,
) {
    // Lcd pixels arrive as argb8888 in a direct byte buffer (native writes
    // straight into it — no per-frame array allocation) and are uploaded
    // into one of two bitmaps. Double buffering keeps the upload from
    // tearing the frame compose might be drawing at the same moment, and
    // makes the state swap itself the only publication step.
    var lcdFrame by remember { mutableStateOf<ImageBitmap?>(null) }
    val frameByteBuffer = remember { java.nio.ByteBuffer.allocateDirect(128 * 64 * 4) }
    val lcdBitmaps = remember {
        Array(2) { android.graphics.Bitmap.createBitmap(128, 64, android.graphics.Bitmap.Config.ARGB_8888) }
    }
    val lcdImageBitmaps = remember { lcdBitmaps.map { it.asImageBitmap() } }
    var pressedKey by remember { mutableStateOf<NarvalRuntime.InputKey?>(null) }
    var exitConfirmRequested by remember { mutableStateOf(false) }
    var ledRgb by remember { mutableStateOf(0) }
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
    val blePeripheral = remember { dev.narval.runtime.BlePeripheral { runtime } }
    // Forward frames to the real card in the field; cleared with the screen.
    LaunchedEffect(runtime) {
        runtime.registerNfcBridge(nfcReader)
    }
    // Same pairing for the ble serial profile: the host calls through the
    // registered object for advertising and indications while the screen lives.
    LaunchedEffect(runtime) {
        runtime.registerBleBridge(blePeripheral)
    }
    DisposableEffect(Unit) {
        onDispose {
            runtime.registerNfcBridge(null)
            runtime.registerBleBridge(null)
            effectPlayer?.close()
        }
    }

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

    // Ble peripheral lifecycle mirrors the nfc one, with the api 31+ runtime
    // permission pair on top: nothing else in the shell requests dangerous
    // permissions, so the enable is gated on grant state and the bridge
    // honestly stays inert when the user declines.
    var blePermissionsGranted by remember {
        mutableStateOf(dev.narval.runtime.BlePeripheral.hasPermissions(nfcLocalContext))
    }
    val blePermissionLauncher = androidx.activity.compose.rememberLauncherForActivityResult(
        androidx.activity.result.contract.ActivityResultContracts.RequestMultiplePermissions(),
    ) {
        blePermissionsGranted = dev.narval.runtime.BlePeripheral.hasPermissions(nfcLocalContext)
    }
    LaunchedEffect(runtime, settings?.bluetoothEnabled) {
        val needed = dev.narval.runtime.BlePeripheral.requiredPermissions()
        if(settings?.bluetoothEnabled != false && needed.isNotEmpty() &&
            !dev.narval.runtime.BlePeripheral.hasPermissions(nfcLocalContext)) {
            blePermissionLauncher.launch(needed)
        }
    }
    DisposableEffect(runtime, settings?.bluetoothEnabled, blePermissionsGranted) {
        if(settings?.bluetoothEnabled != false && blePermissionsGranted) {
            nfcActivity?.let { blePeripheral.enable(it) }
        } else if(!blePermissionsGranted &&
            dev.narval.runtime.BlePeripheral.requiredPermissions().isNotEmpty()) {
            dev.narval.diagnostics.NarvalLog.i(
                "ble",
                "permissions not granted — ble peripheral staying inert",
            )
        }
        onDispose { nfcActivity?.let { blePeripheral.disable(it) } }
    }

    LaunchedEffect(runtime) {
        var frontBitmap = 0
        while (true) {
            // Native expands the packed mono bits into the direct buffer only
            // when content changed; an idle poll is a lock plus a 1kb memcmp,
            // so the cadence can track vsync instead of the old blind 30hz.
            if (runtime.frameIntoDirect(frameByteBuffer, LcdPixel.toArgb())) {
                frameByteBuffer.clear()
                val back = 1 - frontBitmap
                lcdBitmaps[back].copyPixelsFromBuffer(frameByteBuffer)
                lcdFrame = lcdImageBitmaps[back]
                frontBitmap = back
            }
            ledRgb = runtime.ledColor()
            runtime.pollEffect()?.let { effectPlayer?.play(it) }
            if(settings?.infraredEnabled != false) {
                runtime.pollIr()?.let { irBlaster?.transmit(it) }
            }
            if (runtime.isFinished()) {
                // The guest application exited (back navigation or its own
                // lifecycle) — the firmware would land back in the loader
                // menu, so the shell returns to the library. A cpu fault on
                // the way is reported so it doesn't look like a silent exit.
                val crash = runtime.runtimeError()
                dev.narval.diagnostics.NarvalLog.i(
                    "run",
                    if (crash != null) "guest fault: $crash" else "guest exited cleanly",
                )
                onExit(crash)
                break
            }
            // vsync cadence, not a drifting 16ms guess: frame polls already
            // self-gate on content changes, and the effect polls are
            // cheap enough to ride every frame.
            androidx.compose.runtime.withFrameNanos { }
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

    // Entering the emulator means foreground for certain — belt-and-braces
    // unpause independent of how the activity lifecycle events paired up.
    // Background freezing itself is driven by MainActivity.onStop.
    LaunchedEffect(runtime) {
        runtime.setPaused(false)
    }

    BackHandler(onBack = { exitConfirmRequested = true })

    fun zoneAt(l: DeviceLayout, x: Float, y: Float): PadZone {
        fun dist(ax: Float, ay: Float, bx: Float, by: Float): Float {
            val dx = ax - bx
            val dy = ay - by
            return kotlin.math.sqrt(dx * dx + dy * dy)
        }
        // Hit zones run slightly generous versus the drawn parts: the disc is
        // proportionally smaller after the geometry correction, and thumbs
        // are not cursors.
        // Priority order is load-bearing: the inflated zones overlap in the
        // crescent between the disc's lower-right forgiveness ring and the
        // back button, and a stolen press there is fatal — it reads as back
        // and most apps exit instantly. The pad must win the overlap: a
        // missed deliberate back is a harmless retry, a stolen direction is
        // a dead session. The pad's own hit zone never reaches the visible
        // back circle (250px vs 260px of clearance on a 2340px-wide screen),
        // so deliberate back presses are unaffected.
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
        if (dist(x, y, l.backCx, l.backCy) <= l.backR * 1.6f) return PadZone.Back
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
        // Static shell raster cache: everything except the lcd bitmap, the
        // pressed-key visuals and the led is invariant per (size, backlight),
        // so it is painted into offscreen bitmaps once and blitted back —
        // the per-frame path no longer re-tessellates the shell geometry.
        val shellCache = remember { ShellRenderCache() }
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
                                        runtime.injectInput(key, NarvalRuntime.InputType.Press)
                                    }
                                } else if (!change.pressed && change.previousPressed) {
                                    heldByPointer.remove(change.id)?.let { key ->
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
            shellCache.ensure(size, backlightOn, l)
            val behind = shellCache.behind
            val front = shellCache.front
            if (behind != null && front != null) {
                drawImage(behind)
                drawLcdBitmap(l, lcdFrame)
                drawImage(front)
                drawControls(l, pressedKey, ledRgb)
            } else {
                // Zero-size canvas on the very first pass: nothing cached,
                // fall back to direct drawing so the frame is never blank.
                drawShellBehind(l, backlightOn)
                drawLcdBitmap(l, lcdFrame)
                drawShellFront(l, backlightOn)
                drawControls(l, pressedKey, ledRgb)
            }
        }
        // Pointer streams can die without a clean up-transition (cancel,
        // recomposition restart, screen exit): anything still tracked as held
        // would read as pressed forever inside the guest, so drain releases
        // for every outstanding key when this input session ends.
        DisposableEffect(runtime) {
            onDispose {
                for ((_, key) in heldByPointer) {
                    runtime.injectInput(key, NarvalRuntime.InputType.Release)
                }
                heldByPointer.clear()
                pressedKey = null
            }
        }

        // The one deliberate escape hatch: no gestures, no chords — a
        // barely-there mark in the corner, far from every pad zone, behind a
        // confirmation so neither a missed thumb nor a curious child ends a
        // session. The touch target stays generous; only the glyph is faint.
        Box(
            modifier = Modifier
                .align(Alignment.TopStart)
                .padding(top = 10.dp, start = 10.dp)
                .size(44.dp)
                .clickable { exitConfirmRequested = true },
        ) {
            Canvas(modifier = Modifier.align(Alignment.Center).size(13.dp)) {
                val stroke = size.width * 0.14f
                val c = Color.White.copy(alpha = 0.26f)
                drawLine(c, Offset.Zero, Offset(size.width, size.height), strokeWidth = stroke, cap = StrokeCap.Round)
                drawLine(c, Offset(size.width, 0f), Offset(0f, size.height), strokeWidth = stroke, cap = StrokeCap.Round)
            }
        }

        if (exitConfirmRequested) {
            AlertDialog(
                onDismissRequest = { exitConfirmRequested = false },
                containerColor = FlipperDarkSurface,
                title = {
                    Text(
                        "exit ${entry?.displayName ?: "application"}?",
                        color = FlipperWhite,
                        fontFamily = PixelFont,
                        fontSize = 12.sp,
                    )
                },
                text = {
                    Text(
                        "the running application will be stopped",
                        color = FlipperGray,
                        fontFamily = PixelFont,
                        fontSize = 9.sp,
                    )
                },
                confirmButton = {
                    TextButton(onClick = {
                        exitConfirmRequested = false
                        effectPlayer?.buzz(90)
                        onExit(null)
                    }) {
                        Text("EXIT", color = FlipperOrange, fontFamily = PixelFont, fontSize = 10.sp)
                    }
                },
                dismissButton = {
                    TextButton(onClick = { exitConfirmRequested = false }) {
                        Text("CANCEL", color = FlipperGray, fontFamily = PixelFont, fontSize = 10.sp)
                    }
                },
            )
        }
    }
}

// The shell print, extracted cell-for-cell from the official hero render
// (assets/flipper_geometry/spec_hero_render.png): a 98 x 12 pixel grid,
// two-cell strokes, the italic made of one-cell steps every two rows.
private val WordmarkBitmap = listOf(
    ".....##############..##............##...#############..#############..#############..##############",
    ".....#############...##............##...#############..#############..############...#############.",
    "....###.............###...........###..##........###..##........###..###............###.......###..",
    "....##..............##............##...##.......###...##.......###...##.............##.......###...",
    "...###########.....###...........###..############...############...###########....############....",
    "...##########......##............##...###########....###########....##########.....###########.....",
    "..###.............###...........###..###............###............###............###......###.....",
    "..##..............##............##...##.............##.............##.............##........###....",
    ".###.............############..###..###............###............#############..###.........###...",
    ".##..............###########...##...##.............##.............############...##...........###..",
    "###............................................................................................###.",
    "##..............................................................................................##.",
)

private fun DrawScope.drawFlipperMark(centerX: Float, centerY: Float, width: Float) {
    val cols = WordmarkBitmap[0].length
    val cell = width / cols
    val x0 = centerX - width / 2f
    val y0 = centerY - cell * WordmarkBitmap.size / 2f
    // Horizontal runs become single rects so no hairline seams appear
    // between neighbouring cells at fractional scales.
    for ((row, line) in WordmarkBitmap.withIndex()) {
        var col = 0
        while (col < cols) {
            if (line[col] != '#') { col++; continue }
            val start = col
            while (col < cols && line[col] == '#') col++
            drawRect(
                color = WordmarkOrange,
                topLeft = Offset(x0 + start * cell, y0 + row * cell),
                size = Size((col - start) * cell, cell + 0.5f),
            )
        }
    }
}

// A facet polygon between the plateau edge (a -> b) and the silhouette,
// pushed well past the outline so the rounded silhouette clip trims it.
private fun facet(a: Offset, b: Offset, oa: Offset, ob: Offset): Path {
    fun ext(inner: Offset, outer: Offset) = outer + (outer - inner) * 3f
    return polygonOf(listOf(a, b, ext(b, ob), ext(a, oa)))
}

// Sunken recess: dark wall where the light from above can't reach (top),
// lit wall at the bottom, flat floor between.
private fun DrawScope.drawRecess(shape: Path, depth: Float, floor: Color) {
    drawPath(shape, Color(0xFFB3B3AF))
    clipPath(shape) {
        translate(0f, depth) { drawPath(shape, Color(0xFFF1F1EE)) }
        clipPath(Path().apply { addPath(shape, Offset(0f, -depth * 0.6f)) }) {
            translate(0f, depth * 0.6f) { drawPath(shape, floor) }
        }
    }
}

private fun DrawScope.drawButtonFace(center: Offset, r: Float, pressed: Boolean) {
    // Gap ring into the recess, then a soft contact shadow, then the matte
    // face. Pressed: the cap sinks — shadow vanishes, face darkens.
    drawCircle(Color(0x47000000), radius = r * 1.025f, center = center)
    if (!pressed) {
        drawCircle(Color(0x33000000), radius = r, center = center + Offset(0f, r * 0.05f))
    }
    drawCircle(
        brush = Brush.verticalGradient(
            colors = if (pressed) listOf(PadPressed, PadPressed) else listOf(PadFaceTop, PadFace, PadFaceLow),
            startY = center.y - r,
            endY = center.y + r,
        ),
        radius = if (pressed) r * 0.985f else r,
        center = center,
    )
    if (!pressed) {
        // Rounded cap edge catching the light along the top.
        drawArc(
            color = Color(0x22FFFFFF),
            startAngle = 200f,
            sweepAngle = 140f,
            useCenter = false,
            topLeft = center - Offset(r * 0.95f, r * 0.95f),
            size = Size(r * 1.9f, r * 1.9f),
            style = Stroke(width = r * 0.035f, cap = StrokeCap.Round),
        )
    }
}

// Static shell raster cache. The shell splits into two z-ordered layers
// around the dynamic lcd bitmap: [behind] everything up to and including the
// backlit glass, then the live lcd blit, then [front] the parts that must
// composite over the screen — the dot-matrix gap grid, the acrylic glare,
// the bezel rim — plus the button-cluster base geometry (recess, disc face,
// ok rim) which overlaps nothing dynamic. Pressed-key visuals and the led
// stay fully dynamic on top.
//
// The gap grid is baked into the front layer unconditionally even though the
// direct path only drew it when a frame existed: its fill is the very same
// opaque vertical gradient as the glass beneath (same colors, same start/end
// y), and its rects sit strictly inside the glass, so over bare glass every
// pixel — antialiased edges included — blends cover*c(y) + (1-cover)*c(y)
// into exactly c(y). Painting it with no frame present is an exact no-op.
private class ShellRenderCache {
    private var cachedWidth = -1
    private var cachedHeight = -1
    private var cachedBacklight = false
    var behind: ImageBitmap? = null
        private set
    var front: ImageBitmap? = null
        private set

    fun ensure(size: Size, backlight: Boolean, l: DeviceLayout) {
        val w = size.width.roundToInt()
        val h = size.height.roundToInt()
        if (w <= 0 || h <= 0) {
            behind = null
            front = null
            return
        }
        if (w == cachedWidth && h == cachedHeight && backlight == cachedBacklight &&
            behind != null && front != null
        ) {
            return
        }
        cachedWidth = w
        cachedHeight = h
        cachedBacklight = backlight
        behind = renderLayer(w, h) { drawShellBehind(l, backlight) }
        front = renderLayer(w, h) { drawShellFront(l, backlight) }
    }

    private fun renderLayer(width: Int, height: Int, block: DrawScope.() -> Unit): ImageBitmap {
        val bitmap = ImageBitmap(width, height)
        val canvas = androidx.compose.ui.graphics.Canvas(bitmap)
        CanvasDrawScope().draw(
            density = Density(1f),
            layoutDirection = LayoutDirection.Ltr,
            canvas = canvas,
            size = Size(width.toFloat(), height.toFloat()),
            block = block,
        )
        return bitmap
    }
}

// Static shell, everything behind the live lcd bitmap: silhouette sweep,
// faceted body, underside details, wordmark, bezel and backlit glass.
private fun DrawScope.drawShellBehind(l: DeviceLayout, backlight: Boolean) {
    val outerPath = roundedPolygon(l.outer, l.outerRadii)
    val plateauPath = roundedPolygon(l.plateau, l.plateauRadii)

    // Bottom face: the silhouette swept downward — seen from slightly
    // below, a sliver of the underside shows the sd slot and lanyard hole.
    // A true sweep, not one shifted copy: a single copy leaves a notch at
    // the left nose where its shifted tip pokes out unconnected.
    val underBrush = Brush.verticalGradient(
        colors = listOf(ShellUnder, ShellUnderLow),
        startY = l.bodyBottom - l.underDepth,
        endY = l.bodyBottom + l.underDepth * 0.4f,
    )
    val sweepSteps = maxOf(1, (l.underDepth / 1.5f).toInt())
    for (step in 1..sweepSteps) {
        translate(0f, l.underDepth * step / sweepSteps) { drawPath(outerPath, underBrush) }
    }

    // Front shell: base, then every facet lit from above, then the plateau.
    clipPath(outerPath) {
        drawPath(outerPath, ShellFace)
        val o = l.outer
        val pl = l.plateau
        drawPath(
            facet(pl[0], pl[1], o[0], o[1]),
            Brush.verticalGradient(listOf(Color.White, ShellBevelTop), startY = l.bodyTop, endY = l.by(0.07f)),
        )
        drawPath(
            facet(pl[1], pl[2], o[1], o[2]),
            Brush.linearGradient(listOf(ShellBevelTop, ShellChamfer), start = l.p(0.87f, 0.05f), end = l.p(0.97f, 0.35f)),
        )
        drawPath(
            facet(pl[2], pl[3], o[2], o[3]),
            Brush.horizontalGradient(listOf(ShellChamfer, ShellSide), startX = l.bx(0.96f), endX = l.bodyRight),
        )
        drawPath(
            polygonOf(listOf(pl[3], pl[4], pl[4] + (o[5] - pl[4]) * 4f, l.p(0.5f, 1.6f), pl[3] + (o[3] - pl[3]) * 4f)),
            Brush.verticalGradient(listOf(ShellBand, ShellBandLow), startY = l.by(0.80f), endY = l.bodyBottom),
        )
        drawPath(
            facet(pl[4], pl[5], o[5], o[6]),
            Brush.linearGradient(listOf(ShellFacetLower, Color(0xFFBDBCB8)), start = l.p(0.12f, 0.55f), end = l.p(0.05f, 0.85f)),
        )
        drawPath(
            facet(pl[5], pl[0], o[6], o[0]),
            Brush.linearGradient(listOf(ShellFacetUpper, Color(0xFFF6F6F4)), start = l.p(0.14f, 0.45f), end = l.p(0.08f, 0.2f)),
        )
        // Soft fillets along the facet seams.
        val seam = Color(0x14000000)
        for ((a, b) in listOf(pl[0] to o[0], pl[1] to o[1], pl[2] to o[2], pl[3] to o[3], pl[4] to o[5], pl[5] to o[6])) {
            drawLine(seam, a, b + (b - a) * 0.2f, strokeWidth = l.bodyH * 0.01f, cap = StrokeCap.Round)
        }
        drawPath(
            path = plateauPath,
            brush = Brush.verticalGradient(listOf(ShellFace, ShellFaceLow), startY = l.by(0.07f), endY = l.by(0.8f)),
        )
        // Plateau edge reads as a rounded crease: soft dark, crisp light.
        drawPath(plateauPath, Color(0x1F000000), style = Stroke(width = l.bodyH * 0.014f, join = StrokeJoin.Round))
        drawPath(plateauPath, Color(0x99FFFFFF), style = Stroke(width = l.bodyH * 0.005f, join = StrokeJoin.Round))
        // Outer edge highlight where the shell rounds over.
        drawPath(outerPath, Color(0x55FFFFFF), style = Stroke(width = l.bodyH * 0.008f))
    }

    // Underside details below the front silhouette.
    val ucy = l.underCy
    drawRoundRect(
        color = Color(0xFFCDCBC6),
        topLeft = Offset(l.slotCx - l.slotW / 2f - l.slotH * 0.25f, ucy - l.slotH * 0.75f),
        size = Size(l.slotW + l.slotH * 0.5f, l.slotH * 1.5f),
        cornerRadius = CornerRadius(l.slotH * 0.75f),
    )
    drawRoundRect(
        brush = Brush.verticalGradient(listOf(Color(0xFF34322E), Color(0xFF6A6863)), startY = ucy - l.slotH / 2f, endY = ucy + l.slotH / 2f),
        topLeft = Offset(l.slotCx - l.slotW / 2f, ucy - l.slotH / 2f),
        size = Size(l.slotW, l.slotH),
        cornerRadius = CornerRadius(l.slotH / 2f),
    )
    val sdS = l.bodyH * 0.032f
    val sdX = l.sdIconCx - sdS * 0.4f
    val sdY = ucy - sdS * 0.5f
    drawPath(
        polygonOf(listOf(
            Offset(sdX, sdY), Offset(sdX + sdS * 0.55f, sdY), Offset(sdX + sdS * 0.8f, sdY + sdS * 0.25f),
            Offset(sdX + sdS * 0.8f, sdY + sdS), Offset(sdX, sdY + sdS),
        )),
        color = Color(0xFF85837E),
        style = Stroke(width = l.bodyH * 0.005f, join = StrokeJoin.Round),
    )
    drawRoundRect(
        brush = Brush.verticalGradient(listOf(Color(0xFF3A2F2B), Color(0xFF7A6660)), startY = ucy - l.slotH * 0.6f, endY = ucy + l.slotH * 0.6f),
        topLeft = Offset(l.lanyardCx - l.slotH * 0.9f, ucy - l.slotH * 0.6f),
        size = Size(l.slotH * 1.8f, l.slotH * 1.2f),
        cornerRadius = CornerRadius(l.slotH * 0.6f),
    )

    drawFlipperMark(l.logoCx, l.logoCy, l.logoW)

    // LCD: pale rim bevel, recessed glass with flat orange backlight.
    drawRoundRect(
        brush = Brush.verticalGradient(listOf(Color(0xFFB4B5B1), Color(0xFFD9DAD6)), startY = l.frameTop, endY = l.frameTop + l.frameH),
        topLeft = Offset(l.frameLeft, l.frameTop),
        size = Size(l.frameW, l.frameH),
        cornerRadius = CornerRadius(l.frameRadius),
    )
    val glassRect = Offset(l.glassLeft, l.glassTop)
    val glassSize = Size(l.glassW, l.glassH)
    val glassCorner = CornerRadius(l.frameRadius - l.rim)
    drawRoundRect(
        brush = Brush.verticalGradient(
            colors = if (backlight) listOf(LcdTop, LcdBottom) else listOf(Color(0xFF9AA48E), Color(0xFF8A957F)),
            startY = l.glassTop,
            endY = l.glassTop + l.glassH,
        ),
        topLeft = glassRect,
        size = glassSize,
        cornerRadius = glassCorner,
    )
}

// The one truly per-frame element: the lcd pixel blit. Everything painted
// over it in the original z-order (gap grid, acrylic, bezel) is static and
// lives in the cached front layer.
private fun DrawScope.drawLcdBitmap(l: DeviceLayout, lcdFrame: ImageBitmap?) {
    if (lcdFrame != null) {
        val dstLeft = l.lcdLeft
        val dstTop = l.lcdTop
        val dstW = l.lcdW
        val dstH = l.lcdH
        drawImage(
            image = lcdFrame,
            srcOffset = IntOffset.Zero,
            srcSize = IntSize(128, 64),
            dstOffset = IntOffset(dstLeft.roundToInt(), dstTop.roundToInt()),
            dstSize = IntSize(dstW.roundToInt(), dstH.roundToInt()),
            filterQuality = FilterQuality.None,
        )
    }
}

// Static shell parts that composite over the lcd bitmap: the dot-matrix gap
// grid, the acrylic window overlay, the bezel rim — plus the button-cluster
// base geometry (shared recess, disc face, ok rim), which never overlaps the
// screen and must sit under the dynamic pressed-key visuals.
private fun DrawScope.drawShellFront(l: DeviceLayout, backlight: Boolean) {
    // Dot-matrix texture: real lcd pixels do not bleed into each other,
    // so a hairline of bare glass shows between them. The bitmap blit
    // fills edge to edge; the grid is repainted on top with the very
    // same backlight gradient as the glass, restoring the gaps in a
    // single filled path instead of thousands of pixel rects.
    val dstLeft = l.lcdLeft
    val dstTop = l.lcdTop
    val dstW = l.lcdW
    val dstH = l.lcdH
    val cw = dstW / 128f
    val ch = dstH / 64f
    val gapPath = Path()
    for (x in 1..128) {
        val gx = dstLeft + x * cw - cw * 0.1f
        gapPath.addRect(Rect(gx, dstTop, gx + cw * 0.1f, dstTop + dstH))
    }
    for (y in 1..64) {
        val gy = dstTop + y * ch - ch * 0.1f
        gapPath.addRect(Rect(dstLeft, gy, dstLeft + dstW, gy + ch * 0.1f))
    }
    drawPath(
        path = gapPath,
        brush = Brush.verticalGradient(
            colors = if (backlight) listOf(LcdTop, LcdBottom) else listOf(Color(0xFF9AA48E), Color(0xFF8A957F)),
            startY = l.glassTop,
            endY = l.glassTop + l.glassH,
        ),
    )
    val glassRect = Offset(l.glassLeft, l.glassTop)
    val glassSize = Size(l.glassW, l.glassH)
    val glassCorner = CornerRadius(l.frameRadius - l.rim)
    val glassPath = Path().apply {
        addRoundRect(androidx.compose.ui.geometry.RoundRect(Rect(glassRect, glassSize), glassCorner))
    }
    clipPath(glassPath) {
        // Acrylic window: inner shadow under the rim, diagonal glare.
        drawRect(
            brush = Brush.verticalGradient(listOf(Color(0x40000000), Color.Transparent), startY = l.glassTop, endY = l.glassTop + l.bodyH * 0.035f),
            topLeft = glassRect,
            size = glassSize,
        )
        drawPath(
            polygonOf(listOf(
                Offset(l.glassLeft + l.glassW * 0.28f, l.glassTop),
                Offset(l.glassLeft + l.glassW * 0.52f, l.glassTop),
                Offset(l.glassLeft + l.glassW * 0.30f, l.glassTop + l.glassH),
                Offset(l.glassLeft + l.glassW * 0.06f, l.glassTop + l.glassH),
            )),
            Brush.verticalGradient(listOf(Color(0x18FFFFFF), Color(0x00FFFFFF)), startY = l.glassTop, endY = l.glassTop + l.glassH),
        )
    }
    drawRoundRect(
        color = BezelRimDark,
        topLeft = glassRect,
        size = glassSize,
        cornerRadius = glassCorner,
        style = Stroke(width = l.bodyH * 0.004f),
    )

    // One shared recess for the disc and back button. Static: in the
    // original z-order it sat after the led, but the two never overlap
    // (hull edge is ~0.09 bodyH clear of the led glow), so hoisting it
    // into the front layer is exact.
    val padC = Offset(l.padCx, l.padCy)
    val backC = Offset(l.backCx, l.backCy)
    drawRecess(twoCircleHull(padC, l.padR * 1.075f, backC, l.backR * 1.33f), l.bodyH * 0.016f, ShellRecess)

    // Directional disc face: always drawn unpressed — the cap "rocking"
    // is done by the dynamic radial highlight and arrow recoloring on top.
    drawButtonFace(padC, l.padR, pressed = false)

    // OK rim and groove: static base under the dynamic cap.
    drawCircle(PadRim, radius = l.okR * 1.07f, center = padC)
    drawCircle(Color(0x33000000), radius = l.okR * 1.07f, center = padC, style = Stroke(width = l.okR * 0.06f))
}

// Everything that depends on live input state: the status led, the
// direction-press highlight and arrow coloring, the ok and back caps.
// Small geometry only — the expensive shell above is cached.
private fun DrawScope.drawControls(
    l: DeviceLayout,
    pressedKey: NarvalRuntime.InputKey?,
    ledRgb: Int,
) {
    val padC = Offset(l.padCx, l.padCy)
    val backC = Offset(l.backCx, l.backCy)

    // Status led: a clear lens window, dark until the guest drives the rgb
    // led through notification sequences; lit, it glows in that color.
    val led = Offset(l.ledCx, l.ledCy)
    val ledR = l.bodyH * 0.015f
    if (ledRgb != 0) {
        val glow = Color(0xFF000000.toInt() or ledRgb)
        drawCircle(
            brush = Brush.radialGradient(listOf(glow.copy(alpha = 0.55f), glow.copy(alpha = 0f)), center = led, radius = ledR * 3.2f),
            radius = ledR * 3.2f,
            center = led,
        )
        drawCircle(glow, radius = ledR, center = led)
        drawCircle(Color(0xB3FFFFFF), radius = ledR * 0.45f, center = led - Offset(ledR * 0.15f, ledR * 0.15f))
    } else {
        drawCircle(
            brush = Brush.radialGradient(listOf(Color(0xFFEDEFEA), Color(0xFFB9BCB5)), center = led - Offset(ledR * 0.3f, ledR * 0.3f), radius = ledR * 1.4f),
            radius = ledR,
            center = led,
        )
    }
    drawCircle(Color(0xFF9FA39B), radius = ledR, center = led, style = Stroke(width = l.bodyH * 0.004f))

    // Directional disc: the cap rocks toward the held direction.
    val dirKeys = listOf(
        NarvalRuntime.InputKey.Up, NarvalRuntime.InputKey.Down,
        NarvalRuntime.InputKey.Left, NarvalRuntime.InputKey.Right,
    )
    val heldDir = dirKeys.indexOf(pressedKey)
    val arrowR = l.padR * 0.66f
    val offsets = listOf(Offset(0f, -arrowR), Offset(0f, arrowR), Offset(-arrowR, 0f), Offset(arrowR, 0f))
    val angles = listOf(0f, 180f, -90f, 90f)
    if (heldDir >= 0) {
        drawCircle(
            brush = Brush.radialGradient(
                listOf(Color(0x38401000), Color(0x00401000)),
                center = padC + offsets[heldDir],
                radius = l.padR * 0.75f,
            ),
            radius = l.padR,
            center = padC,
        )
    }
    val arrowSize = l.padR * 0.15f
    for (i in 0 until 4) {
        val c = padC + offsets[i]
        val held = i == heldDir
        val tri = trianglePath(c.x, c.y, arrowSize, angles[i])
        val soft = Stroke(width = arrowSize * 0.22f, join = StrokeJoin.Round)
        if (!held) {
            val shadow = trianglePath(c.x, c.y + arrowSize * 0.12f, arrowSize, angles[i])
            drawPath(shadow, Color(0x40802E00))
            drawPath(shadow, Color(0x40802E00), style = soft)
        }
        val fill = if (held) PadPressed else PadRaised
        drawPath(tri, fill)
        drawPath(tri, fill, style = soft)
    }

    // OK: flat cylinder cap in a dark groove.
    val okPressed = pressedKey == NarvalRuntime.InputKey.Ok
    drawButtonFace(padC, l.okR, okPressed)

    // Back: matte cap with the firmware return glyph engraved — head at
    // upper-left pointing left, line right, u-turn down, line back left.
    val backPressed = pressedKey == NarvalRuntime.InputKey.Back
    drawButtonFace(backC, l.backR, backPressed)
    val g = l.backR
    val gy = if (backPressed) g * 0.02f else 0f
    val glyph = Path().apply {
        moveTo(backC.x - g * 0.42f, backC.y - g * 0.26f + gy)
        lineTo(backC.x + g * 0.10f, backC.y - g * 0.26f + gy)
        arcTo(
            Rect(Offset(backC.x + g * 0.10f, backC.y + gy), g * 0.26f),
            -90f, 180f, false,
        )
        lineTo(backC.x - g * 0.30f, backC.y + g * 0.26f + gy)
        moveTo(backC.x - g * 0.22f, backC.y - g * 0.46f + gy)
        lineTo(backC.x - g * 0.44f, backC.y - g * 0.26f + gy)
        lineTo(backC.x - g * 0.22f, backC.y - g * 0.06f + gy)
    }
    drawPath(glyph, PadRim, style = Stroke(width = g * 0.085f, cap = StrokeCap.Round, join = StrokeJoin.Round))
}
