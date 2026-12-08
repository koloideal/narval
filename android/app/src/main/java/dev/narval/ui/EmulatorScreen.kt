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
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import dev.narval.runtime.NarvalRuntime

@Composable
fun FlipperDisplay(
    pixels: IntArray?,
    modifier: Modifier = Modifier,
) {
    Canvas(
        modifier = modifier
            .fillMaxWidth()
            .aspectRatio(2f)
            .clip(RoundedCornerShape(4.dp))
            .background(Color.White),
    ) {
        if (pixels == null) return@Canvas
        val cellWidth = size.width / 128f
        val cellHeight = size.height / 64f
        for (y in 0 until 64) {
            for (x in 0 until 128) {
                if (pixels[y * 128 + x] != 0) {
                    drawRect(
                        color = Color.Black,
                        topLeft = Offset(x * cellWidth, y * cellHeight),
                        size = Size(cellWidth + 0.5f, cellHeight + 0.5f),
                    )
                }
            }
        }
    }
}

@Composable
fun NarvalButton(
    label: String,
    onPress: () -> Unit,
    onRelease: () -> Unit,
    modifier: Modifier = Modifier,
    filled: Boolean = false,
) {
    Box(
        modifier = modifier
            .size(56.dp)
            .clip(CircleShape)
            .background(if (filled) FlipperOrange else FlipperDarkGray),
        contentAlignment = Alignment.Center,
    ) {
        IconButton(
            onClick = {
                onPress()
                onRelease()
            },
            modifier = Modifier.fillMaxSize(),
        ) {
            Text(
                text = label,
                color = if (filled) FlipperBlack else FlipperWhite,
            )
        }
    }
}

@Composable
fun EmulatorControls(
    onKey: (NarvalRuntime.InputKey, NarvalRuntime.InputType) -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier = modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceEvenly,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        // D-pad cluster.
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            NarvalButton(
                label = "^",
                onPress = { onKey(NarvalRuntime.InputKey.Up, NarvalRuntime.InputType.Press) },
                onRelease = { onKey(NarvalRuntime.InputKey.Up, NarvalRuntime.InputType.Release) },
            )
            Row {
                NarvalButton(
                    label = "<",
                    onPress = { onKey(NarvalRuntime.InputKey.Left, NarvalRuntime.InputType.Press) },
                    onRelease = { onKey(NarvalRuntime.InputKey.Left, NarvalRuntime.InputType.Release) },
                )
                Spacer(modifier = Modifier.size(56.dp))
                NarvalButton(
                    label = ">",
                    onPress = { onKey(NarvalRuntime.InputKey.Right, NarvalRuntime.InputType.Press) },
                    onRelease = { onKey(NarvalRuntime.InputKey.Right, NarvalRuntime.InputType.Release) },
                )
            }
            NarvalButton(
                label = "v",
                onPress = { onKey(NarvalRuntime.InputKey.Down, NarvalRuntime.InputType.Press) },
                onRelease = { onKey(NarvalRuntime.InputKey.Down, NarvalRuntime.InputType.Release) },
            )
        }

        // OK / Back cluster.
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            NarvalButton(
                label = "OK",
                onPress = { onKey(NarvalRuntime.InputKey.Ok, NarvalRuntime.InputType.Press) },
                onRelease = { onKey(NarvalRuntime.InputKey.Ok, NarvalRuntime.InputType.Release) },
                filled = true,
            )
            Spacer(modifier = Modifier.height(12.dp))
            NarvalButton(
                label = "<-",
                onPress = { onKey(NarvalRuntime.InputKey.Back, NarvalRuntime.InputType.Press) },
                onRelease = { onKey(NarvalRuntime.InputKey.Back, NarvalRuntime.InputType.Release) },
            )
        }
    }
}
