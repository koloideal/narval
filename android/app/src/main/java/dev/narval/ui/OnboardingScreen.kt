package dev.narval.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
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
import androidx.compose.foundation.pager.HorizontalPager
import androidx.compose.foundation.pager.rememberPagerState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.boundsInRoot
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.res.imageResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.narval.R
import kotlinx.coroutines.launch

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
        "UNMODIFIED FLIPPER APPS",
        "Narval runs real .fap applications — the exact ARM binaries built for Flipper Zero — by reimplementing the firmware underneath them.\n\nNo ports. No recompiles.",
    ),
    OnboardPage(
        "THE DEVICE IS THE CONTROLLER",
        "The shell is a Flipper: one big rocker with a center OK and the small round back key.\n\nTap for short presses, hold for long ones. Games that need chords accept multi-touch.",
    ),
    OnboardPage(
        "STOCK YOUR LIBRARY",
        "Browse the official catalog inside the app and install with one tap, or import any .fap file from storage.\n\nEverything lands in your library.",
    ),
    OnboardPage(
        "LEAVING AN APP",
        "Back inside the emulated device exits the application — exactly like on hardware.\n\nThe system gesture always works too.",
    ),
)

@Composable
fun OnboardingScreen(onFinish: () -> Unit) {
    val pagerState = rememberPagerState(pageCount = { pages.size })
    val scope = rememberCoroutineScope()
    val narwhalBitmap = ImageBitmap.imageResource(R.drawable.narwhal_banner)

    // The narwhal is never laid out as a widget: a placeholder box measures
    // where it belongs, and the full-screen overlay canvas draws the swimming
    // body there. That is what lets the dive escape the layout flow and cross
    // the whole screen without a handoff discontinuity.
    val scene = remember { NarwhalSwimScene() }
    var frameTick by remember { mutableLongStateOf(0L) }
    var fishRect by remember { mutableStateOf<Rect?>(null) }
    var finishFired by remember { mutableStateOf(false) }

    fun fireFinish() {
        if (!finishFired) {
            finishFired = true
            onFinish()
        }
    }

    LaunchedEffect(Unit) {
        while (true) {
            withFrameNanos { now ->
                scene.onFrame(now, onFinished = ::fireFinish)
                frameTick = now
            }
        }
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(InkDark),
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = 24.dp)
                .graphicsLayer {
                    // frameTick invalidates every frame; the content is gone
                    // by the time the narwhal hits its stride.
                    val tick = frameTick
                    alpha = 1f - smoothstep(scene.diveU / 0.30f)
                },
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            // The composition sits low on purpose: weighted void above, the
            // brand block in the lower-middle band rather than glued to the
            // status bar.
            Spacer(modifier = Modifier.weight(0.9f))
            Text(
                text = "NARVAL",
                color = ShellOrange,
                fontFamily = PixelFont,
                fontSize = 30.sp,
                fontWeight = FontWeight.Black,
                letterSpacing = 4.sp,
            )
            Spacer(modifier = Modifier.height(22.dp))
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(110.dp)
                    .onGloballyPositioned { fishRect = it.boundsInRoot() },
            )
            Spacer(modifier = Modifier.height(24.dp))

            HorizontalPager(
                state = pagerState,
                modifier = Modifier.weight(1f),
                userScrollEnabled = !scene.diving,
            ) { pageIndex ->
                val page = pages[pageIndex]
                Column(
                    modifier = Modifier.fillMaxSize().padding(horizontal = 8.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Text(
                        text = page.title,
                        color = Amber,
                        fontFamily = PixelFont,
                        fontSize = 13.sp,
                        lineHeight = 20.sp,
                        textAlign = TextAlign.Center,
                    )
                    Spacer(modifier = Modifier.height(18.dp))
                    Text(
                        text = page.body,
                        color = PaperWhite.copy(alpha = 0.85f),
                        fontFamily = PixelFont,
                        fontSize = 9.sp,
                        lineHeight = 16.sp,
                        textAlign = TextAlign.Center,
                    )
                }
            }

            Row(
                horizontalArrangement = Arrangement.spacedBy(10.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                repeat(pages.size) { index ->
                    val active = index == pagerState.currentPage
                    Box(
                        modifier = Modifier
                            .size(if (active) 12.dp else 8.dp)
                            .then(
                                if (active) {
                                    Modifier.background(ShellOrange, RoundedCornerShape(2.dp))
                                } else {
                                    Modifier.border(1.dp, AmberDim.copy(alpha = 0.5f), RoundedCornerShape(2.dp))
                                },
                            ),
                    )
                }
            }
            Spacer(modifier = Modifier.height(24.dp))

            Row(
                modifier = Modifier.fillMaxWidth().padding(bottom = 28.dp),
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                OnboardButton(
                    label = "skip",
                    borderColor = AmberDim,
                    textColor = AmberDim,
                    modifier = Modifier.weight(1f),
                    onClick = { if (!scene.diving) fireFinish() },
                )
                OnboardButton(
                    label = if (pagerState.currentPage + 1 < pages.size) "next" else "dive in",
                    borderColor = ShellOrange,
                    textColor = InkDark,
                    fillColor = ShellOrange,
                    modifier = Modifier.weight(1f),
                    onClick = {
                        if (pagerState.currentPage + 1 < pages.size) {
                            scope.launch { pagerState.animateScrollToPage(pagerState.currentPage + 1) }
                        } else {
                            scene.startDive()
                        }
                    },
                )
            }
        }

        Canvas(modifier = Modifier.fillMaxSize()) {
            val tick = frameTick
            fishRect?.let { scene.draw(this, narwhalBitmap, it) }
        }
    }
}

@Composable
private fun OnboardButton(
    label: String,
    borderColor: Color,
    textColor: Color,
    modifier: Modifier = Modifier,
    fillColor: Color = Color.Transparent,
    onClick: () -> Unit,
) {
    androidx.compose.material3.Surface(
        onClick = onClick,
        modifier = modifier.height(48.dp),
        shape = RoundedCornerShape(6.dp),
        color = fillColor,
        border = androidx.compose.foundation.BorderStroke(2.dp, borderColor),
    ) {
        Box(contentAlignment = Alignment.Center) {
            Text(
                text = label,
                color = textColor,
                fontFamily = PixelFont,
                fontSize = 11.sp,
            )
        }
    }
}
