package dev.narval.ui

import android.graphics.BitmapFactory
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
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
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.CircularProgressIndicator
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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.narval.library.CatalogApp
import dev.narval.library.CatalogClient
import dev.narval.library.CatalogDetail
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope

private val ScreenshotAmber = Color(0xFFFFB521)
private val BezelBlack = Color(0xFF17130F)

private suspend fun decodeAsset(url: String): ImageBitmap? {
    val bytes = CatalogClient.downloadAsset(url) ?: return null
    return BitmapFactory.decodeByteArray(bytes, 0, bytes.size)?.asImageBitmap()
}

/** The store-style page for one catalog application: icon, author metadata,
 *  lcd-framed screenshot strip, long description, changelog and the install
 *  action — mirroring what the official catalog shows for the same entry. */
@Composable
fun CatalogDetailScreen(
    app: CatalogApp,
    installing: Boolean,
    installed: Boolean,
    onInstall: () -> Unit,
    onUninstall: () -> Unit,
    onOpen: () -> Unit,
    onBack: () -> Unit,
) {
    // System back must mirror the explicit affordance: without this handler
    // the gesture tore down the whole activity instead of returning to the
    // catalog list the detail page sits on top of.
    BackHandler(onBack = onBack)

    val context = androidx.compose.ui.platform.LocalContext.current
    // Firmware built-ins have no remote store page: their detail is
    // synthesized locally and the icon falls back to a bundled glyph — the
    // catalog asset pipeline simply does not apply to them.
    val isSystemApp = app.uid.startsWith("system/")

    var detail by remember(app.uid) { mutableStateOf<CatalogDetail?>(null) }
    var failed by remember(app.uid) { mutableStateOf(false) }
    var shots by remember(app.uid) { mutableStateOf<List<ImageBitmap>>(emptyList()) }
    var icon by remember(app.uid) { mutableStateOf<ImageBitmap?>(null) }

    LaunchedEffect(app.uid) {
        if (isSystemApp) {
            val local = dev.narval.library.SystemAppsRepository.detailFor(context, app)
            if (local == null) {
                failed = true
            } else {
                detail = local
            }
            return@LaunchedEffect
        }
        val loaded = CatalogClient.fetchDetail(app)
        if (loaded == null) {
            failed = true
        } else {
            detail = loaded
            coroutineScope {
                val images = loaded.screenshots.map { url -> async(Dispatchers.IO) { decodeAsset(url) } }
                shots = images.awaitAll().filterNotNull()
            }
            if (loaded.iconUri.isNotBlank()) {
                icon = decodeAsset(loaded.iconUri)
            }
        }
    }

    Column(modifier = Modifier.fillMaxSize()) {
        // Header row: back affordance plus the application name.
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = "< back",
                color = FlipperOrange,
                fontFamily = PixelFont,
                fontSize = 12.sp,
                modifier = Modifier
                    .clip(RoundedCornerShape(4.dp))
                    .clickable { onBack() }
                    .padding(horizontal = 6.dp, vertical = 4.dp),
            )
        }

        Column(
            modifier = Modifier
                .fillMaxSize()
                .verticalScroll(rememberScrollState())
                .padding(horizontal = 16.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                if (icon != null || isSystemApp) {
                    // Catalog glyphs are monochrome black-on-transparent and
                    // vanish against the dark page, so they sit on the same
                    // amber tile the lcd screenshots do.
                    Box(
                        modifier = Modifier
                            .size(52.dp)
                            .clip(RoundedCornerShape(8.dp))
                            .background(ScreenshotAmber)
                            .padding(6.dp),
                    ) {
                        if (isSystemApp) {
                            // Vector glyphs rasterize at density, so the
                            // pixel-snap filterQuality knob of bitmap icons
                            // neither exists nor is needed on this overload.
                            Image(
                                painter = androidx.compose.ui.res.painterResource(
                                    dev.narval.R.drawable.ic_system_app,
                                ),
                                contentDescription = null,
                                modifier = Modifier.fillMaxSize(),
                                contentScale = ContentScale.Fit,
                            )
                        } else {
                            Image(
                                bitmap = icon!!,
                                contentDescription = null,
                                modifier = Modifier.fillMaxSize(),
                                contentScale = ContentScale.Fit,
                                filterQuality = FilterQuality.None,
                            )
                        }
                    }
                    Spacer(modifier = Modifier.width(12.dp))
                }
                Column {
                    Text(
                        text = app.name,
                        color = FlipperWhite,
                        fontFamily = PixelFont,
                        fontSize = 15.sp,
                    )
                    Text(
                        text = listOf("v${app.versionName}", app.author).filter { it.isNotBlank() }.joinToString("  ·  "),
                        color = FlipperGray,
                        fontFamily = PixelFont,
                        fontSize = 9.sp,
                    )
                }
            }

            Spacer(modifier = Modifier.height(14.dp))

            if (shots.isNotEmpty()) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    for (shot in shots) {
                        // Every screenshot is framed like the physical panel:
                        // black bezel, amber backlight, chunky unfiltered pixels.
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(6.dp))
                                .background(BezelBlack)
                                .padding(6.dp),
                        ) {
                            Box(
                                modifier = Modifier
                                    .width(220.dp)
                                    .aspectRatio(2f)
                                    .background(ScreenshotAmber),
                                contentAlignment = Alignment.Center,
                            ) {
                                Image(
                                    bitmap = shot,
                                    contentDescription = null,
                                    modifier = Modifier.fillMaxSize(),
                                    contentScale = ContentScale.Fit,
                                    filterQuality = FilterQuality.None,
                                )
                            }
                        }
                    }
                }
                Spacer(modifier = Modifier.height(14.dp))
            }

            // Action row sits directly under the screenshots, mirroring the
            // store layout: installed entries open in place rather than
            // navigating anywhere, uninstall drops to a quiet text action.
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(8.dp))
                    .background(FlipperOrange)
                    .clickable(enabled = !installing) { if (installed) onOpen() else onInstall() }
                    .padding(vertical = 12.dp),
                contentAlignment = Alignment.Center,
            ) {
                if (installing) {
                    CircularProgressIndicator(color = FlipperBlack, modifier = Modifier.size(18.dp), strokeWidth = 2.dp)
                } else {
                    Text(
                        text = if (installed) "open" else "install",
                        color = FlipperBlack,
                        fontFamily = PixelFont,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Bold,
                    )
                }
            }
            if (installed) {
                Spacer(modifier = Modifier.height(6.dp))
                Text(
                    text = "uninstall",
                    color = FlipperGray,
                    fontFamily = PixelFont,
                    fontSize = 8.sp,
                    modifier = Modifier
                        .align(Alignment.CenterHorizontally)
                        .clickable(enabled = !installing) { onUninstall() }
                        .padding(4.dp),
                )
            }
            Spacer(modifier = Modifier.height(14.dp))

            when {
                detail == null && !failed -> Row(verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(color = FlipperOrange, modifier = Modifier.size(16.dp), strokeWidth = 2.dp)
                    Spacer(modifier = Modifier.width(8.dp))
                    Text("loading details…", color = FlipperGray, fontFamily = PixelFont, fontSize = 9.sp)
                }
                detail == null && failed -> Text(
                    text = if (dev.narval.library.NetworkStatus.isOnline(
                            androidx.compose.ui.platform.LocalContext.current,
                        )
                    ) {
                        "details unavailable"
                    } else {
                        "no internet connection"
                    },
                    color = FlipperGray,
                    fontFamily = PixelFont,
                    fontSize = 9.sp,
                )
                detail != null -> {
                    if (detail!!.description.isNotBlank()) {
                        MarkdownText(detail!!.description.trim())
                        Spacer(modifier = Modifier.height(12.dp))
                    }
                    if (detail!!.changelog.isNotBlank()) {
                        Text(
                            text = "changelog",
                            color = FlipperOrange,
                            fontFamily = PixelFont,
                            fontSize = 9.sp,
                        )
                        Spacer(modifier = Modifier.height(4.dp))
                        Text(
                            text = detail!!.changelog.trim(),
                            color = FlipperGray,
                            fontFamily = PixelFont,
                            fontSize = 8.sp,
                            lineHeight = 13.sp,
                        )
                        Spacer(modifier = Modifier.height(12.dp))
                    }
                }
            }

        }
    }
}

/** Minimal markdown for catalog descriptions: headers and bold segments in
 *  amber, bullets and paragraphs in white — the pixel face has no bold cut,
 *  so weight is carried by color instead. */
@Composable
private fun MarkdownText(raw: String) {
    Column {
        for (line in raw.lines()) {
            val trimmed = line.trimEnd()
            when {
                trimmed.isBlank() -> Spacer(modifier = Modifier.height(6.dp))
                trimmed.startsWith("#") -> {
                    val title = trimmed.trimStart('#').trim()
                    Spacer(modifier = Modifier.height(4.dp))
                    InlineMarkdown(title, amber = true, size = 10.sp)
                }
                else -> InlineMarkdown(trimmed, amber = false, size = 9.sp)
            }
        }
    }
}

@Composable
private fun InlineMarkdown(text: String, amber: Boolean, size: androidx.compose.ui.unit.TextUnit) {
    val base = if (amber) FlipperOrange else FlipperWhite
    val annotated = androidx.compose.ui.text.AnnotatedString.Builder().apply {
        var rest = text
        while (rest.contains("**")) {
            val before = rest.substringBefore("**")
            val afterFirst = rest.substringAfter("**", "")
            if (!afterFirst.contains("**")) {
                append(before); append(afterFirst); rest = ""; break
            }
            val bold = afterFirst.substringBefore("**")
            append(before)
            pushStyle(androidx.compose.ui.text.SpanStyle(color = FlipperOrange))
            append(bold)
            pop()
            rest = afterFirst.substringAfter("**", "")
        }
        append(rest)
    }.toAnnotatedString()
    Text(
        text = annotated,
        color = base,
        fontFamily = PixelFont,
        fontSize = size,
        lineHeight = size * 1.55f,
    )
}
