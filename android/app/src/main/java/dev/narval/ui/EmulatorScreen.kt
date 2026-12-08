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

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(FlipperBlack)
            .padding(horizontal = 12.dp, vertical = 8.dp),
    ) {
        // Top bar: app name + exit.
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(bottom = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = entry?.displayName ?: "running",
                color = FlipperGray,
                fontFamily = FontFamily.Monospace,
                fontSize = 12.sp,
            )
            Spacer(modifier = Modifier.weight(1f))
            Text(
                text = "eject",
                color = FlipperOrange,
                fontFamily = FontFamily.Monospace,
                fontSize = 12.sp,
                modifier = Modifier
                    .clip(RoundedCornerShape(4.dp))
                    .pointerInput(Unit) {
                        detectTapGestures(onPress = { onExit() })
                    }
                    .padding(horizontal = 8.dp, vertical = 4.dp),
            )
        }

        // Device body.
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(24.dp))
                .background(ShellWhite)
                .padding(14.dp),
        ) {
            // Bezel + lcd.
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

            Spacer(modifier = Modifier.height(16.dp))

            // Controls row — physical layout: cross left, ok center-right, back far right.
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                // D-pad cross.
                Box(modifier = Modifier.size(132.dp)) {
                    DeviceButton(
                        label = "^", key = NarvalRuntime.InputKey.Up, onKey = ::inject,
                        modifier = Modifier
                            .size(44.dp)
                            .align(Alignment.TopCenter), round = false,
                    )
                    DeviceButton(
                        label = "<", key = NarvalRuntime.InputKey.Left, onKey = ::inject,
                        modifier = Modifier
                            .size(44.dp)
                            .align(Alignment.CenterStart), round = false,
                    )
                    DeviceButton(
                        label = ">", key = NarvalRuntime.InputKey.Right, onKey = ::inject,
                        modifier = Modifier
                            .size(44.dp)
                            .align(Alignment.CenterEnd), round = false,
                    )
                    DeviceButton(
                        label = "v", key = NarvalRuntime.InputKey.Down, onKey = ::inject,
                        modifier = Modifier
                            .size(44.dp)
                            .align(Alignment.BottomCenter), round = false,
                    )
                    // Center cap of the cross.
                    Box(
                        modifier = Modifier
                            .size(30.dp)
                            .align(Alignment.Center)
                            .clip(CircleShape)
                            .background(ShellShade),
                    )
                }

                // OK — the big orange round button.
                DeviceButton(
                    label = "OK", key = NarvalRuntime.InputKey.Ok, onKey = ::inject,
                    modifier = Modifier.size(64.dp), filled = true,
                )

                // Back — round dark button with return arrow.
                DeviceButton(
                    label = "<-", key = NarvalRuntime.InputKey.Back, onKey = ::inject,
                    modifier = Modifier.size(52.dp),
                )
            }
        }

        Spacer(modifier = Modifier.weight(1f))
    }
}
