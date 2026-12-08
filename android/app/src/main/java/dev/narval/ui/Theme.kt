package dev.narval.ui

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color

// Flipper Zero brandbook: signature orange, high-contrast black/white.
val FlipperOrange = Color(0xFFFF8200)
val FlipperBlack = Color(0xFF110F0E)
val FlipperDarkSurface = Color(0xFF1C1B1A)
val FlipperWhite = Color(0xFFFFFFFF)
val FlipperGray = Color(0xFF919191)
val FlipperDarkGray = Color(0xFF2E2D2B)

// Pixel typeface bundled under OFL — the flipper aesthetic reads through
// bitmap-ish glyphs far more than through monospace.
val PixelFont = androidx.compose.ui.text.font.FontFamily(
    androidx.compose.ui.text.font.Font(dev.narval.R.font.press_start_2p),
)

private val NarvalColors = darkColorScheme(
    primary = FlipperOrange,
    onPrimary = FlipperBlack,
    primaryContainer = FlipperOrange.copy(alpha = 0.2f),
    onPrimaryContainer = FlipperOrange,
    background = FlipperBlack,
    onBackground = FlipperWhite,
    surface = FlipperDarkSurface,
    onSurface = FlipperWhite,
    surfaceVariant = FlipperDarkGray,
    onSurfaceVariant = FlipperGray,
    secondary = FlipperGray,
    outline = FlipperDarkGray,
)

@Composable
fun NarvalTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = NarvalColors,
        content = content,
    )
}
