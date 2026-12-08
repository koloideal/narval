package dev.narval.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.runtime.DisposableEffect
import androidx.compose.ui.platform.LocalContext
import android.app.Activity
import android.content.pm.ActivityInfo
import dev.narval.library.FapEntry
import dev.narval.runtime.NarvalRuntime
import kotlinx.coroutines.delay

// Device body palette: flipper zero shell is off-white with orange accents,
// the lcd bezel is deep black, the panel itself black-on-light monochrome.
private val ShellWhite = Color(0xFFF2F0EB)
private val ShellShade = Color(0xFFD8D5CE)
private val BezelBlack = Color(0xFF171513)
private val LcdBacklight = Color(0xFFFFFBEF)
private val ButtonDark = Color(0xFF3A3733)

@Composable
fun FlipperDisplay(
    pixels: IntArray?,
    modifier: Modifier = Modifier,
) {
    Canvas(
        modifier = modifier
            .fillMaxWidth()
            .aspectRatio(2f)
            .background(LcdBacklight),
    ) {
        if (pixels == null) return@Canvas
        val cellWidth = size.width / 128f
        val cellHeight = size.height / 64f
        for (y in 0 until 64) {
            for (x in 0 until 128) {
                if (pixels[y * 128 + x] != 0) {
                    drawRect(
                        color = BezelBlack,
                        topLeft = Offset(x * cellWidth, y * cellHeight),
                        size = Size(cellWidth + 0.5f, cellHeight + 0.5f),
                    )
                }
            }
        }
    }
}

/** A press/release touch zone that emits proper key-down and key-up events
 *  and visually presses in while held. */
@Composable
fun DeviceButton(
    label: String,
    onKey: (NarvalRuntime.InputKey, NarvalRuntime.InputType) -> Unit,
    key: NarvalRuntime.InputKey,
    modifier: Modifier = Modifier,
    filled: Boolean = false,
    round: Boolean = true,
) {
    var held by remember { mutableStateOf(false) }
    Box(
        modifier = modifier
            .clip(if (round) CircleShape else RoundedCornerShape(8.dp))
            .background(
                when {
                    held -> FlipperOrange
                    filled -> FlipperOrange
                    else -> ButtonDark
                },
            )
            .pointerInput(key) {
                detectTapGestures(
                    onPress = {
                        held = true
                        onKey(key, NarvalRuntime.InputType.Press)
                        tryAwaitRelease()
                        onKey(key, NarvalRuntime.InputType.Release)
                        held = false
                    },
                )
            },
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = label,
            color = if (held || filled) FlipperBlack else FlipperWhite,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.Bold,
            fontSize = 16.sp,
        )
    }
}

/** The device shell: flipper body rendered around the lcd, controls laid out
 *  like the physical unit — d-pad cross on the left, ok in its center, back
 *  on the right. */
@Composable
fun EmulatorScreen(
    runtime: NarvalRuntime,
    entry: FapEntry? = null,
    onExit: () -> Unit,
) {
    var pixels by remember { mutableStateOf<IntArray?>(null) }

    LaunchedEffect(runtime) {
        while (true) {
            pixels = runtime.framebuffer()
            if (runtime.isFinished()) {
                kotlinx.coroutines.delay(120)
                pixels = runtime.framebuffer()
                break
            }
            delay(33)
        }
    }

    fun inject(key: NarvalRuntime.InputKey, type: NarvalRuntime.InputType) {
        runtime.injectInput(key, type)
    }

    // The device is a horizontal handheld; the shell only reads true in
    // landscape, so the activity is rotated for the lifetime of the run.
    val activity = LocalContext.current as? Activity
    DisposableEffect(Unit) {
        val previous = activity?.requestedOrientation
        activity?.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        onDispose {
            if (previous != null) activity?.requestedOrientation = previous
        }
    }

    Row(
        modifier = Modifier
            .fillMaxSize()
            .background(FlipperBlack)
            .padding(10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        // Device body fills the screen edge to edge like the real shell.
        Row(
            modifier = Modifier
                .fillMaxSize()
                .clip(RoundedCornerShape(28.dp))
                .background(ShellWhite)
                .padding(horizontal = 18.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            // Left cluster: d-pad cross with center cap.
            Box(modifier = Modifier.size(150.dp)) {
                DeviceButton(
                    label = "^", key = NarvalRuntime.InputKey.Up, onKey = ::inject,
                    modifier = Modifier
                        .size(50.dp)
                        .align(Alignment.TopCenter), round = false,
                )
                DeviceButton(
                    label = "<", key = NarvalRuntime.InputKey.Left, onKey = ::inject,
                    modifier = Modifier
                        .size(50.dp)
                        .align(Alignment.CenterStart), round = false,
                )
                DeviceButton(
                    label = ">", key = NarvalRuntime.InputKey.Right, onKey = ::inject,
                    modifier = Modifier
                        .size(50.dp)
                        .align(Alignment.CenterEnd), round = false,
                )
                DeviceButton(
                    label = "v", key = NarvalRuntime.InputKey.Down, onKey = ::inject,
                    modifier = Modifier
                        .size(50.dp)
                        .align(Alignment.BottomCenter), round = false,
                )
                Box(
                    modifier = Modifier
                        .size(34.dp)
                        .align(Alignment.Center)
                        .clip(CircleShape)
                        .background(ShellShade),
                )
            }

            Spacer(modifier = Modifier.width(14.dp))

            // Center: bezel + lcd take all remaining width.
            Column(modifier = Modifier.weight(1f)) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(12.dp))
                        .background(BezelBlack)
                        .padding(horizontal = 12.dp, vertical = 10.dp),
                ) {
                    FlipperDisplay(
                        pixels = pixels,
                        modifier = Modifier.clip(RoundedCornerShape(2.dp)),
                    )
                }
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(top = 6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(
                        text = entry?.displayName ?: "running",
                        color = ShellShade,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 11.sp,
                    )
                    Spacer(modifier = Modifier.weight(1f))
                    Text(
                        text = "eject",
                        color = FlipperOrange,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier
                            .clip(RoundedCornerShape(4.dp))
                            .pointerInput(Unit) {
                                detectTapGestures(onPress = { onExit() })
                            }
                            .padding(horizontal = 8.dp, vertical = 2.dp),
                    )
                }
            }

            Spacer(modifier = Modifier.width(14.dp))

            // Right cluster: big orange ok above round back.
            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.Center,
            ) {
                DeviceButton(
                    label = "OK", key = NarvalRuntime.InputKey.Ok, onKey = ::inject,
                    modifier = Modifier.size(72.dp), filled = true,
                )
                Spacer(modifier = Modifier.height(14.dp))
                DeviceButton(
                    label = "<-", key = NarvalRuntime.InputKey.Back, onKey = ::inject,
                    modifier = Modifier.size(54.dp),
                )
            }
        }
    }
}
