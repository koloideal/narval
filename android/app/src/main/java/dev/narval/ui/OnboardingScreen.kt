package dev.narval.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

private val InkDark = Color(0xFF0D0B09)
private val Amber = Color(0xFFFFB340)
private val AmberDim = Color(0xFF8A5A1E)
private val ShellOrange = Color(0xFFE86A17)
private val PaperWhite = Color(0xFFF5EFE4)

/** Pixel-flavored narwhal in amber, drawn with simple primitives. */
@Composable
fun NarwhalMark(modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val u = w / 24f // pixel-grid unit

        fun px(x: Float, y: Float, color: Color, sw: Float = 1f, sh: Float = 1f) {
            drawRect(color, Offset(x * u, y * u * 0.6f), Size(u * sw, u * 0.6f * sh))
        }

        // silhouette encoded as row -> (x0, x1)
        val silhouette = mapOf(
            4 to (10f to 15f),
            5 to (8f to 16f),
            6 to (7f to 17f),
            7 to (6f to 18f),
            8 to (6f to 19f),
            9 to (6f to 18f),
            10 to (7f to 17f),
            11 to (8f to 16f),
        )
        for ((y, xr) in silhouette) {
            val x0 = xr.first.toInt()
            val x1 = xr.second.toInt()
            for (x in x0..x1) {
                val shade = if (y >= 9) Amber.copy(alpha = 0.85f) else Amber
                px(x.toFloat(), y.toFloat(), shade)
            }
        }
        // head melon bump
        for (x in 6..7) for (y in 5..6) px(x.toFloat(), y.toFloat(), Amber)
        // tail flukes
        val tail = listOf(19 to 7, 20 to 6, 21 to 5, 19 to 8, 20 to 9, 21 to 10, 19 to 6, 19 to 9)
        for ((x, y) in tail) px(x.toFloat(), y.toFloat(), AmberDim)
        // tusk: long thin cone to the left
        val tusk = listOf(5 to 7, 4 to 7, 3 to 6, 2 to 6, 1 to 5, 0 to 5)
        for ((i, xy) in tusk.withIndex()) {
            px(xy.first.toFloat(), xy.second.toFloat(), if (i % 2 == 0) PaperWhite else AmberDim)
        }
        // eye
        px(8f, 7f, InkDark)
        // smile hint
        px(7f, 8f, InkDark)
    }
}

private data class OnboardPage(
    val title: String,
    val body: String,
)

private val pages = listOf(
    OnboardPage(
        "Unmodified Flipper apps",
        "Narval runs real .fap applications — the exact ARM binaries built for Flipper Zero — by reimplementing the firmware underneath them. No ports, no recompiles.",
    ),
    OnboardPage(
        "The device is the controller",
        "The shell is a Flipper: one big rocker with a center OK and the small round back key. Tap for short presses, hold for long ones. Games that need chords accept multi-touch.",
    ),
    OnboardPage(
        "Stock your library",
        "Browse the official catalog inside the app and install with one tap, or import any .fap file from storage. Everything lands in your library.",
    ),
    OnboardPage(
        "Leaving an app",
        "Back inside the emulated device exits the application — exactly like on hardware. The system gesture always works too.",
    ),
)

@Composable
fun OnboardingScreen(onFinish: () -> Unit) {
    var page by remember { mutableIntStateOf(0) }
    val current = pages[page]

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(InkDark),
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = 28.dp, vertical = 20.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Spacer(modifier = Modifier.height(24.dp))
            NarwhalMark(modifier = Modifier.size(width = 200.dp, height = 120.dp))
            Spacer(modifier = Modifier.height(8.dp))
            Text(
                text = "NARVAL",
                color = ShellOrange,
                fontSize = 22.sp,
                fontWeight = FontWeight.Black,
                letterSpacing = 6.sp,
            )
            Spacer(modifier = Modifier.weight(1f))
            Text(
                text = current.title,
                color = Amber,
                fontSize = 20.sp,
                fontWeight = FontWeight.Bold,
                textAlign = TextAlign.Center,
            )
            Spacer(modifier = Modifier.height(14.dp))
            Text(
                text = current.body,
                color = PaperWhite.copy(alpha = 0.85f),
                fontSize = 15.sp,
                lineHeight = 22.sp,
                textAlign = TextAlign.Center,
            )
            Spacer(modifier = Modifier.weight(1f))

            Row(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                repeat(pages.size) { index ->
                    val active = index == page
                    Box(
                        modifier = Modifier
                            .size(if (active) 10.dp else 6.dp)
                            .background(
                                if (active) Amber else AmberDim.copy(alpha = 0.4f),
                                RoundedCornerShape(50),
                            ),
                    )
                }
            }
            Spacer(modifier = Modifier.height(18.dp))

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                TextButton(onClick = onFinish) {
                    Text("skip", color = AmberDim)
                }
                Button(
                    onClick = {
                        if (page + 1 < pages.size) page += 1 else onFinish()
                    },
                    colors = ButtonDefaults.buttonColors(
                        containerColor = ShellOrange,
                        contentColor = InkDark,
                    ),
                    shape = RoundedCornerShape(10.dp),
                ) {
                    Text(
                        if (page + 1 < pages.size) "next" else "dive in",
                        fontWeight = FontWeight.Bold,
                    )
                }
            }
        }
    }
}
