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
            androidx.compose.foundation.Image(
                painter = androidx.compose.ui.res.painterResource(dev.narval.R.drawable.narwhal_banner),
                contentDescription = null,
                modifier = Modifier.size(width = 240.dp, height = 82.dp),
                contentScale = androidx.compose.ui.layout.ContentScale.Fit,
            )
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
