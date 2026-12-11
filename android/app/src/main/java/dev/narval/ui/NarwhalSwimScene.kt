package dev.narval.ui

import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.random.Random

// Deep-water palette: the onboarding bg is a warm ink black, the dive shifts
// the scene into cool abyssal teal so the transition reads as submersion.
private val DeepWater = Color(0xFF03202E)
private val WaterMid = Color(0xFF063448)
private val BubbleTint = Color(0xFFB7E4F2)
private val RayTint = Color(0xFF9FD8E8)

private const val DIVE_DURATION_SEC = 1.9f
private const val STRIP_COUNT = 56

internal fun smoothstep(x: Float): Float {
    val t = x.coerceIn(0f, 1f)
    return t * t * (3f - 2f * t)
}

private class Bubble(
    var x: Float,
    var y: Float,
    val size: Float,
    val riseSpeed: Float,
    val wobbleAmp: Float,
    val wobbleFreq: Float,
    val phase: Float,
    var age: Float = 0f,
    val alpha: Float,
)

/**
 * Simulation state for the swimming narwhal. Advance time with [onFrame]
 * from a withFrameNanos loop, render with [draw] inside a full-screen Canvas.
 *
 * The narwhal bitmap is sliced into vertical strips and each strip is offset
 * by a travelling sine wave whose amplitude grows toward the tail — the
 * classic fish-locomotion decomposition. Amplitude and frequency ramp up when
 * the dive starts, the body follows a curved path past the bottom-left corner
 * (the sprite faces left) pitching along the velocity direction, and the
 * scene floods with deep water.
 */
class NarwhalSwimScene {
    private var lastFrameNanos = 0L
    private var timeSec = 0f
    private var swimPhase = 0f
    private var freqHz = 0.9f
    private var ampNorm = 0.32f
    private var diveProgress = 0f
    private var spawnAcc = 0f
    private var idleSpawnAcc = 0f
    private val bubbles = ArrayList<Bubble>()
    private val random = Random(System.nanoTime())

    var diving = false
        private set
    private var finishSignaled = false

    /** Seconds since dive start, 0 while idle — exposed for content fadeout. */
    val diveU: Float get() = diveProgress

    fun startDive() {
        diving = true
    }

    fun onFrame(nowNanos: Long, onFinished: () -> Unit) {
        if (lastFrameNanos == 0L) {
            lastFrameNanos = nowNanos
            return
        }
        val dt = ((nowNanos - lastFrameNanos) / 1e9f).coerceAtMost(0.05f)
        lastFrameNanos = nowNanos
        timeSec += dt

        // Frequency/amplitude chase their targets so the wag spools up like a
        // real animal starting a sprint instead of snapping on.
        val targetFreq = if (diving) 3.2f else 0.9f
        val targetAmp = if (diving) 1f else 0.32f
        val chase = min(1f, dt * 3.2f)
        freqHz += (targetFreq - freqHz) * chase
        ampNorm += (targetAmp - ampNorm) * chase
        swimPhase += freqHz * dt * (PI * 2f).toFloat()

        if (diving && diveProgress < 1f) {
            diveProgress = min(1f, diveProgress + dt / DIVE_DURATION_SEC)
        }

        val it = bubbles.iterator()
        while (it.hasNext()) {
            val b = it.next()
            b.age += dt
            b.y -= b.riseSpeed * dt
            if (b.age > 7f || b.y < -40f) it.remove()
        }

        if (diving && diveProgress >= 1f && !finishSignaled) {
            finishSignaled = true
            onFinished()
        }
    }

    private fun spawnBubble(x: Float, y: Float, sizeBoost: Float, velocityScale: Float) {
        if (bubbles.size > 90) return
        val size = (2.2f + random.nextFloat() * 4.5f + sizeBoost)
        bubbles += Bubble(
            x = x + (random.nextFloat() - 0.5f) * 14f,
            y = y + (random.nextFloat() - 0.5f) * 10f,
            size = size,
            riseSpeed = (95f + size * 12f + random.nextFloat() * 55f) * velocityScale,
            wobbleAmp = 5f + random.nextFloat() * 9f,
            wobbleFreq = 1.6f + random.nextFloat() * 2.2f,
            phase = random.nextFloat() * (PI * 2f).toFloat(),
            alpha = 0.35f + random.nextFloat() * 0.35f,
        )
    }

    fun draw(scope: DrawScope, bitmap: ImageBitmap, baseRect: Rect) = with(scope) {
        val aspect = bitmap.height.toFloat() / bitmap.width.toFloat()
        val fishW = baseRect.width
        val fishH = fishW * aspect
        val startCx = baseRect.center.x
        val startCy = baseRect.center.y - baseRect.height / 2f + fishH / 2f

        val u = diveProgress
        // Path: surges forward (left, the way the sprite faces) first, then
        // arcs downward past the bottom corner. The horizontal leg stays
        // short on purpose — the exit is vertical, and a long sideways run
        // would throw the body out of frame before the dive even reads.
        val endCx = -fishW * 0.15f
        val endCy = size.height + fishH * 1.2f
        val cx = startCx + (endCx - startCx) * u.pow(1.6f)
        val cy = startCy + (endCy - startCy) * u.pow(2.6f)

        // Pitch follows the velocity direction, so the nose leads the arc.
        var pitchDeg = 0f
        if (diving && u > 0.001f) {
            val u2 = min(1f, u + 0.02f)
            val sx = startCx + (endCx - startCx) * u2.pow(1.6f)
            val sy = startCy + (endCy - startCy) * u2.pow(2.6f)
            val dx = sx - cx
            val dy = sy - cy
            val raw = Math.toDegrees(kotlin.math.atan2(dy.toDouble(), (-dx).toDouble())).toFloat()
            pitchDeg = raw.coerceIn(0f, 82f) * smoothstep(u / 0.25f)
        }

        val bodyScale = 1f - u * 0.22f
        val idleBob = if (diving) 0f else sin(timeSec * 1.1f) * 3.5f
        val idlePitch = if (diving) 0f else sin(timeSec * 0.7f) * 1.4f

        // Compose rotates clockwise in screen coords; for a sprite facing
        // left, nose-down is a NEGATIVE angle. Everything below shares this
        // signed rotation so body, spawn points and yaw stay consistent.
        val rotationZ = -pitchDeg + idlePitch + sin(swimPhase * 0.5f) * 1.1f

        // --- bubbles: spawn at the blowhole in idle, along the body in dive ---
        val velocityScale = (size.height / 2200f).coerceIn(0.7f, 1.6f)
        if (!diving) {
            idleSpawnAcc += 0.011f
            if (idleSpawnAcc >= 1f) {
                idleSpawnAcc = 0f
                spawnBubble(
                    cx - fishW * 0.31f,
                    cy - fishH * 0.28f,
                    sizeBoost = -1.2f,
                    velocityScale = velocityScale,
                )
            }
        } else {
            // Roughly 30-55 bubbles a second at 60fps, ramping with speed.
            spawnAcc += 0.5f + u * 0.45f
            if (spawnAcc >= 1f) {
                spawnAcc -= 1f
                val rad = Math.toRadians(rotationZ.toDouble())
                val cosR = cos(rad).toFloat()
                val sinR = sin(rad).toFloat()
                // Tail turbulence and mouth stream, rotated with the body.
                val tailLX = fishW * 0.42f * bodyScale
                val headLX = -fishW * 0.38f * bodyScale
                spawnBubble(cx + tailLX * cosR, cy + tailLX * sinR, sizeBoost = 1.5f, velocityScale)
                spawnBubble(cx + headLX * cosR, cy + headLX * sinR, sizeBoost = 0f, velocityScale)
                if (random.nextFloat() < 0.6f) {
                    spawnBubble(cx, cy + (random.nextFloat() - 0.5f) * fishH * 0.4f, sizeBoost = 0.5f, velocityScale)
                }
            }
        }

        // --- fish: vertical strips displaced by a head-to-tail travelling wave ---
        withTransform({
            translate(cx, cy + idleBob)
            // Offset.Zero is the fish center post-translate; the default
            // pivot of rotate/scale is the canvas center, which swings the
            // body around the screen instead of pitching it in place.
            rotate(rotationZ, pivot = Offset.Zero)
            scale(bodyScale, bodyScale, pivot = Offset.Zero)
        }) {
            val left = -fishW / 2f
            val top = -fishH / 2f
            val dstStripW = fishW / STRIP_COUNT
            for (i in 0 until STRIP_COUNT) {
                val frac = i / STRIP_COUNT.toFloat()
                // Amplitude envelope: stiff at the head, thrashing at the tail.
                val envelope = frac.pow(1.6f)
                val amp = fishH * 0.055f * ampNorm * envelope
                val wave = sin(swimPhase - frac * (PI * 2f).toFloat() * 1.15f)
                val yOff = (amp * wave).roundToInt()

                val sx0 = (frac * bitmap.width).toInt()
                val sx1 = (((i + 1) / STRIP_COUNT.toFloat()) * bitmap.width).toInt()
                if (sx1 <= sx0) continue
                val dx0 = left + i * dstStripW
                val dx1 = left + (i + 1) * dstStripW
                drawImage(
                    image = bitmap,
                    srcOffset = IntOffset(sx0, 0),
                    srcSize = IntSize(sx1 - sx0, bitmap.height),
                    // One pixel of horizontal overlap hides the shear seams.
                    dstOffset = IntOffset(dx0.roundToInt(), top.roundToInt() + yOff),
                    dstSize = IntSize((dx1 - dx0).roundToInt() + 1, fishH.roundToInt()),
                    filterQuality = FilterQuality.None,
                )
            }
        }

        // --- bubbles ---
        for (b in bubbles) {
            val wobble = sin(b.age * b.wobbleFreq + b.phase) * b.wobbleAmp
            val fade = (1f - b.age / 7f).coerceIn(0f, 1f)
            val grow = 1f + b.age * 0.04f
            val s = b.size * grow * (size.width / 1080f).coerceIn(0.7f, 1.6f)
            drawRect(
                color = BubbleTint.copy(alpha = b.alpha * fade),
                topLeft = Offset(b.x + wobble - s / 2f, b.y - s / 2f),
                size = androidx.compose.ui.geometry.Size(s, s),
            )
        }

        // --- water: depth veil, light rays, final abyss fill ---
        val veil = smoothstep((u - 0.06f) / 0.55f)
        if (veil > 0f) {
            // Two beams of light from the surface, drifting gently.
            for (beam in 0..1) {
                val drift = sin(timeSec * 0.35f + beam * 2.4f) * size.width * 0.02f
                val topX = size.width * (0.18f + beam * 0.42f) + drift
                val beamAlpha = (0.05f + beam * 0.02f) * veil
                val path = Path().apply {
                    moveTo(topX, 0f)
                    lineTo(topX + size.width * 0.09f, 0f)
                    lineTo(topX + size.width * 0.26f, size.height)
                    lineTo(topX + size.width * 0.05f, size.height)
                    close()
                }
                drawPath(
                    path = path,
                    brush = Brush.verticalGradient(
                        0f to RayTint.copy(alpha = beamAlpha),
                        1f to RayTint.copy(alpha = 0f),
                    ),
                )
            }

            drawRect(
                brush = Brush.verticalGradient(
                    0f to DeepWater.copy(alpha = 0.0f),
                    0.35f to WaterMid.copy(alpha = 0.38f * veil),
                    1f to DeepWater.copy(alpha = 0.96f * veil),
                ),
            )
        }

        // Terminal fill: at u=1 the scene is uniformly abyssal, so the cut to
        // the library reads as surfacing out of the dive rather than a snap.
        val abyss = smoothstep((u - 0.72f) / 0.28f)
        if (abyss > 0f) {
            drawRect(color = DeepWater.copy(alpha = abyss))
        }
    }
}
