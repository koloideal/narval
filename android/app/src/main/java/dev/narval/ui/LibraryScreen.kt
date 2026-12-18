package dev.narval.ui

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.narval.library.CatalogApp
import dev.narval.library.CatalogClient
import dev.narval.library.FapEntry
import dev.narval.library.FapLibrary
import dev.narval.library.NetworkStatus
import dev.narval.library.SystemAppsRepository
import dev.narval.library.normalizedFapName
import kotlinx.coroutines.launch
import java.io.ByteArrayOutputStream

private val mono = PixelFont

/** 32x32 1bpp application icon from the fap manifest, xbm bit order. */
@Composable
fun FapIcon(icon32: ByteArray?, modifier: Modifier = Modifier) {
    Canvas(
        modifier = modifier
            .size(32.dp)
            .clip(RoundedCornerShape(4.dp))
            .background(FlipperDarkGray),
    ) {
        if (icon32 == null || icon32.size < 128) {
            // Placeholder: simple flipper-ish square blob.
            drawRect(
                color = FlipperOrange,
                topLeft = Offset(size.width * 0.25f, size.height * 0.25f),
                size = Size(size.width * 0.5f, size.height * 0.5f),
            )
            return@Canvas
        }
        val cell = size.width / 32f
        for (y in 0 until 32) {
            for (x in 0 until 32) {
                val byteIndex = y * 4 + x / 8
                if (byteIndex >= icon32.size) break
                val bit = (icon32[byteIndex].toInt() shr (x % 8)) and 1
                if (bit != 0) {
                    drawRect(
                        color = FlipperOrange,
                        topLeft = Offset(x * cell, y * cell),
                        size = Size(cell + 0.5f, cell + 0.5f),
                    )
                }
            }
        }
    }
}

@Composable
fun LibraryScreen(
    library: FapLibrary,
    onLaunch: (FapEntry) -> Unit,
    onOpenSettings: (() -> Unit)? = null,
    settings: dev.narval.settings.SettingsStore? = null,
    onResetData: (() -> Unit)? = null,
) {
    var tab by remember { mutableIntStateOf(0) }
    val appContext = androidx.compose.ui.platform.LocalContext.current
    val lastPlayed = remember {
        appContext.getSharedPreferences("narval", android.content.Context.MODE_PRIVATE)
            .getString("last_fap", null)
    }
    var entries by remember { mutableStateOf<List<FapEntry>>(emptyList()) }
    var pendingDelete by remember { mutableStateOf<FapEntry?>(null) }
    val scope = rememberCoroutineScope()
    val context = androidx.compose.ui.platform.LocalContext.current

    val importLauncher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.OpenDocument(),
    ) { uri: Uri? ->
        if (uri == null) return@rememberLauncherForActivityResult
        // Content-resolver reads block arbitrarily long on slow providers —
        // the copy, the ELF parse and the refresh belong off the UI thread.
        scope.launch(kotlinx.coroutines.Dispatchers.IO) {
            try {
                context.contentResolver.openInputStream(uri)?.use { input ->
                    val output = ByteArrayOutputStream()
                    input.copyTo(output)
                    library.import(output.toByteArray())
                    val refreshed = library.list()
                    kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                        entries = refreshed
                    }
                }
            } catch (_: Exception) {
            }
        }
    }

    androidx.compose.runtime.LaunchedEffect(Unit) {
        val loaded = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
            library.list().sortedByDescending { it.file.name == lastPlayed }
        }
        entries = loaded
    }

    Box(modifier = Modifier.fillMaxSize()) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .statusBarsPadding(),
    ) {
        // Header — flipper-style brandline.
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = "narval",
                color = FlipperOrange,
                fontFamily = mono,
                fontWeight = FontWeight.Bold,
                fontSize = 24.sp,
            )
            Spacer(modifier = Modifier.weight(1f))
            if (onOpenSettings != null) {
                PixelGear(
                    color = FlipperOrange,
                    modifier = Modifier
                        .size(22.dp)
                        .clickable { onOpenSettings() },
                )
            }
        }

        // Tab row.
        Row(modifier = Modifier.fillMaxWidth()) {
            listOf("INSTALLED", "CATALOG").forEachIndexed { index, label ->
                val active = tab == index
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .clickable { tab = index }
                        .padding(vertical = 10.dp),
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        text = label,
                        color = if (active) FlipperOrange else FlipperGray,
                        fontFamily = mono,
                        fontWeight = if (active) FontWeight.Bold else FontWeight.Normal,
                        fontSize = 13.sp,
                    )
                }
            }
        }
        HorizontalDivider(color = FlipperDarkGray)

        when (tab) {
            0 -> InstalledTab(
                entries = entries,
                lastPlayed = lastPlayed,
                onLaunch = onLaunch,
                onImport = { importLauncher.launch(arrayOf("*/*")) },
                onDeleteRequest = { pendingDelete = it },
            )
            else -> CatalogTab(
                library = library,
                onInstalled = {
                    scope.launch(kotlinx.coroutines.Dispatchers.IO) {
                        val refreshed = library.list()
                        kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                            entries = refreshed
                        }
                    }
                },
                onLaunch = onLaunch,
            )
        }
    }

    pendingDelete?.let { entry ->
        AlertDialog(
            onDismissRequest = { pendingDelete = null },
            containerColor = FlipperDarkSurface,
            title = { Text("delete ${entry.displayName}?", color = FlipperWhite, fontFamily = mono) },
            text = { Text("the .fap file will be removed from the library", color = FlipperGray, fontFamily = mono) },
            confirmButton = {
                TextButton(onClick = {
                    scope.launch(kotlinx.coroutines.Dispatchers.IO) {
                        library.delete(entry)
                        val refreshed = library.list()
                        kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                            entries = refreshed
                            pendingDelete = null
                        }
                    }
                }) {
                    Text("DELETE", color = FlipperOrange, fontFamily = mono)
                }
            },
            dismissButton = {
                TextButton(onClick = { pendingDelete = null }) {
                    Text("CANCEL", color = FlipperGray, fontFamily = mono)
                }
            },
        )
    }

    // Test-only affordance: full data wipe straight back into onboarding.
    if (onResetData != null) {
        Text(
            text = "reset",
            color = FlipperDarkGray,
            fontFamily = mono,
            fontSize = 9.sp,
            modifier = Modifier
                .align(Alignment.BottomEnd)
                .padding(bottom = 20.dp, end = 20.dp)
                .clip(RoundedCornerShape(4.dp))
                .border(1.dp, FlipperDarkGray.copy(alpha = 0.6f), RoundedCornerShape(4.dp))
                .clickable(onClick = onResetData)
                .padding(horizontal = 10.dp, vertical = 6.dp),
        )
    }
    }
}

@Composable
private fun InstalledTab(
    entries: List<FapEntry>,
    lastPlayed: String?,
    onLaunch: (FapEntry) -> Unit,
    onImport: () -> Unit,
    onDeleteRequest: (FapEntry) -> Unit,
) {
    LazyColumn(modifier = Modifier.fillMaxSize()) {
        item {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clickable(onClick = onImport)
                    .padding(16.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Box(
                    modifier = Modifier
                        .size(32.dp)
                        .clip(RoundedCornerShape(4.dp))
                        .background(FlipperOrange),
                    contentAlignment = Alignment.Center,
                ) {
                    Text("+", color = FlipperBlack, fontSize = 20.sp, fontWeight = FontWeight.Bold)
                }
                Spacer(modifier = Modifier.width(12.dp))
                Text(
                    text = "import .fap file",
                    color = FlipperOrange,
                    fontFamily = mono,
                    fontSize = 14.sp,
                )
            }
            HorizontalDivider(color = FlipperDarkGray)
        }
        if (entries.isEmpty()) {
            item {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(48.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Text(
                        text = "library is empty",
                        color = FlipperGray,
                        fontFamily = mono,
                        fontSize = 14.sp,
                    )
                    Spacer(modifier = Modifier.height(8.dp))
                    Text(
                        text = "import files or install from catalog",
                        color = FlipperDarkGray,
                        fontFamily = mono,
                        fontSize = 12.sp,
                    )
                }
            }
        }
        items(entries, key = { it.file.absolutePath }) { entry ->
            val isLast = entry.file.name == lastPlayed
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clickable { onLaunch(entry) }
                    .padding(horizontal = 16.dp, vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                FapIcon(icon32 = entry.icon32)
                Spacer(modifier = Modifier.width(12.dp))
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = entry.displayName,
                        color = FlipperWhite,
                        fontFamily = mono,
                        fontSize = 14.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        text = "api ${entry.apiMajor}.${entry.apiMinor}",
                        color = if (isLast) FlipperOrange else FlipperGray,
                        fontFamily = mono,
                        fontSize = 11.sp,
                    )
                }
                Text(
                    text = "DEL",
                    color = FlipperDarkGray,
                    fontFamily = mono,
                    fontSize = 11.sp,
                    modifier = Modifier
                        .clip(RoundedCornerShape(4.dp))
                        .clickable { onDeleteRequest(entry) }
                        .padding(horizontal = 8.dp, vertical = 4.dp),
                )
            }
            HorizontalDivider(color = FlipperDarkGray.copy(alpha = 0.5f))
        }
    }
}


/** The installed entry backing a catalog application, if any. Matches the
 *  canonical alias first, then falls back to normalized display names for
 *  side-loaded files that never knew their catalog identity. */
private fun installedEntryOf(entries: List<FapEntry>, app: CatalogApp): FapEntry? =
    entries.firstOrNull { entry ->
        entry.file.nameWithoutExtension.equals(app.alias, ignoreCase = true) ||
            normalizedFapName(entry.displayName) == normalizedFapName(app.name) ||
            normalizedFapName(entry.displayName) == normalizedFapName(app.alias)
    }

@Composable
@OptIn(androidx.compose.material3.ExperimentalMaterial3Api::class)
private fun CatalogTab(
    library: FapLibrary,
    onInstalled: () -> Unit,
    onLaunch: (FapEntry) -> Unit,
) {
    var apps by remember { mutableStateOf<List<CatalogApp>?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    var offline by remember { mutableStateOf(false) }
    var installing by remember { mutableStateOf<String?>(null) }
    var statusLine by remember { mutableStateOf<String?>(null) }
    var query by remember { mutableStateOf("") }
    var selected by remember { mutableStateOf<CatalogApp?>(null) }
    // library.list() walks and ELF-parses every installed fap — far too
    // heavy for first composition on the main thread.
    var installedEntries by remember { mutableStateOf(listOf<dev.narval.library.FapEntry>()) }
    var refreshing by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    val context = androidx.compose.ui.platform.LocalContext.current
    // The firmware built-ins are bundled capability, not network data: they
    // lead the listing regardless of catalog reachability, and the system/
    // uid namespace keeps them collision-free against official entries.
    val systemApps = remember { SystemAppsRepository.systemApps(context) }

    fun refresh(force: Boolean) {
        scope.launch {
            refreshing = true
            error = null
            try {
                val result = CatalogClient.fetchApplications(forceRefresh = force)
                offline = !NetworkStatus.isOnline(context)
                if (result != null) {
                    apps = systemApps + result
                    // Warm store pages in the background so opening one is a
                    // cache read instead of a visible network wait.
                    CatalogClient.prefetchDetails(result)
                } else if (apps == null) {
                    // Offline with no catalog cache still leaves a meaningful
                    // list: the system entries install from their own cached
                    // resources and everything else is honestly badged offline.
                    apps = systemApps
                    if (systemApps.isEmpty()) {
                        error = if (offline) "offline" else "catalog unavailable"
                    }
                }
            } catch (e: Exception) {
                offline = !NetworkStatus.isOnline(context)
                if (apps == null) error = if (offline) "offline" else (e.message ?: "catalog unavailable")
            }
            refreshing = false
        }
    }

    fun install(app: CatalogApp) {
        if (installing != null) return
        installing = app.versionUid
        dev.narval.diagnostics.NarvalLog.i("catalog", "installing ${app.alias}")
        scope.launch {
            val bytes = if (app.uid.startsWith("system/")) {
                // System faps live inside the firmware resources bundle; the
                // first install suspends on the one-time download, later ones
                // read straight from the extracted cache — offline included.
                if (SystemAppsRepository.ensureResources(context)) {
                    SystemAppsRepository.fapBytes(context, app.alias)
                } else {
                    null
                }
            } else {
                CatalogClient.downloadFap(app)
            }
            if (bytes != null) {
                val entry = library.import(bytes, app.alias)
                if (entry != null) {
                    dev.narval.diagnostics.NarvalLog.i("catalog", "installed: ${entry.displayName}")
                    statusLine = "installed: ${entry.displayName}"
                    installedEntries = library.list()
                    onInstalled()
                } else {
                    dev.narval.diagnostics.NarvalLog.e("catalog", "install failed, cannot write: ${app.alias}")
                    statusLine = "install failed: cannot write file"
                }
            } else {
                statusLine = if (!NetworkStatus.isOnline(context) &&
                    !(app.uid.startsWith("system/") && SystemAppsRepository.resourcesReady(context))
                ) {
                    "install failed: no internet connection"
                } else if (app.uid.startsWith("system/")) {
                    "install failed: firmware resources unavailable"
                } else {
                    "install failed: no compatible build"
                }
            }
            installing = null
        }
    }

    fun uninstall(app: CatalogApp) {
        val entry = installedEntryOf(installedEntries, app) ?: return
        scope.launch(kotlinx.coroutines.Dispatchers.IO) {
            library.delete(entry)
            dev.narval.diagnostics.NarvalLog.i("catalog", "removed: ${entry.displayName}")
            val refreshed = library.list()
            kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                installedEntries = refreshed
                statusLine = "removed: ${entry.displayName}"
                onInstalled()
            }
        }
    }

    LaunchedEffect(Unit) {
        installedEntries = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
            library.list()
        }
        if (apps == null) refresh(force = false)
    }

    // Category chips mirror the official store: the catalog tags every app
    // with a category id, the distinct set becomes the filter row. The
    // synthetic system category is local-only — the remote category list
    // never knows it, so the label is seeded here instead of degrading to
    // the raw-id fallback.
    var categoryFilter by remember { mutableStateOf<String?>(null) }
    var categoryNames by remember { mutableStateOf(mapOf("system" to "system")) }
    // Retried whenever the listing changes and self-heals within the same
    // composition: the first attempt can fire while the network is still
    // down (offline disk cache fills the listing before connectivity comes
    // back), and a one-shot effect would leave raw hex category ids on
    // screen even after the network returns. A few spaced retries cover the
    // reconnect window; after that the next listing refresh re-arms them.
    LaunchedEffect(apps) {
        repeat(5) {
            val missing = apps.orEmpty().map { it.category }.distinct().filter { it !in categoryNames }
            if (missing.isEmpty()) return@LaunchedEffect
            val fetched = try {
                CatalogClient.fetchCategories().associate { it.id to it.name }
            } catch (_: Exception) {
                emptyMap()
            }
            if (fetched.isNotEmpty()) {
                categoryNames = fetched + mapOf("system" to "system")
                return@LaunchedEffect
            }
            kotlinx.coroutines.delay(4000)
        }
        if (apps.orEmpty().map { it.category }.distinct().any { it !in categoryNames }) {
            dev.narval.diagnostics.NarvalLog.w("catalog", "category names unresolved after retries")
        }
    }
    val presentIds = apps?.map { it.category }?.distinct() ?: emptyList()
    // The system group is pinned ahead of the generic row with a divider —
    // firmware natives are a separate class of thing, not one more category.
    val categories = presentIds.filter { it != "system" }.sortedBy { categoryNames[it] ?: it }
    val filtered = apps?.filter {
        (categoryFilter == null || it.category == categoryFilter) &&
            (query.isBlank() ||
                it.name.contains(query, ignoreCase = true) ||
                it.alias.contains(query, ignoreCase = true))
    }

    val picked = selected
    if (picked != null) {
        CatalogDetailScreen(
            app = picked,
            installing = installing == picked.versionUid,
            installed = installedEntryOf(installedEntries, picked) != null,
            onInstall = { install(picked) },
            onUninstall = { uninstall(picked) },
            onOpen = {
                installedEntryOf(installedEntries, picked)?.let { entry -> onLaunch(entry) }
            },
            onBack = { selected = null },
        )
        return
    }

    Column(modifier = Modifier.fillMaxSize()) {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 8.dp)
                .clip(RoundedCornerShape(6.dp))
                .background(FlipperDarkGray)
                .padding(horizontal = 12.dp, vertical = 8.dp),
        ) {
            androidx.compose.material3.TextField(
                value = query,
                onValueChange = { query = it },
                placeholder = { Text("search catalog", fontFamily = mono, fontSize = 13.sp) },
                singleLine = true,
                modifier = Modifier.fillMaxWidth(),
                colors = androidx.compose.material3.TextFieldDefaults.colors(
                    focusedContainerColor = Color.Transparent,
                    unfocusedContainerColor = Color.Transparent,
                    focusedIndicatorColor = Color.Transparent,
                    unfocusedIndicatorColor = Color.Transparent,
                    focusedTextColor = FlipperWhite,
                    unfocusedTextColor = FlipperWhite,
                    cursorColor = FlipperOrange,
                ),
            )
        }
        if (presentIds.size > 1) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp)
                    .then(Modifier),
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                androidx.compose.foundation.lazy.LazyRow(
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    if ("system" in presentIds) {
                        item {
                            CategoryChip("system", categoryFilter == "system") {
                                categoryFilter = if (categoryFilter == "system") null else "system"
                            }
                        }
                        item {
                            Box(
                                modifier = Modifier
                                    .width(1.dp)
                                    .height(16.dp)
                                    .background(FlipperGray.copy(alpha = 0.4f)),
                            )
                        }
                    }
                    item {
                        CategoryChip("all", categoryFilter == null) { categoryFilter = null }
                    }
                    items(categories.size) { index ->
                        val cat = categories[index]
                        CategoryChip(categoryNames[cat] ?: cat.takeLast(4), categoryFilter == cat) {
                            categoryFilter = if (categoryFilter == cat) null else cat
                        }
                    }
                }
            }
            Spacer(modifier = Modifier.height(4.dp))
        }
        statusLine?.let { line ->
            Text(
                text = line,
                color = if (line.startsWith("installed")) FlipperOrange else FlipperGray,
                fontFamily = mono,
                fontSize = 11.sp,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp),
            )
        }
        when {
            error != null -> Box(
                modifier = Modifier
                    .fillMaxSize()
                    .padding(horizontal = 32.dp),
                contentAlignment = Alignment.Center,
            ) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    if (error == "offline") {
                        Text(
                            text = "no internet",
                            color = FlipperWhite,
                            fontFamily = mono,
                            fontSize = 15.sp,
                            textAlign = androidx.compose.ui.text.style.TextAlign.Center,
                        )
                        Spacer(modifier = Modifier.height(8.dp))
                        Text(
                            text = "catalog needs network\ncheck connection and retry",
                            color = FlipperGray,
                            fontFamily = mono,
                            fontSize = 9.sp,
                            lineHeight = 14.sp,
                            textAlign = androidx.compose.ui.text.style.TextAlign.Center,
                        )
                    } else {
                        Text(
                            text = "catalog error: $error",
                            color = FlipperGray,
                            fontFamily = mono,
                            fontSize = 10.sp,
                            textAlign = androidx.compose.ui.text.style.TextAlign.Center,
                        )
                    }
                    Spacer(modifier = Modifier.height(18.dp))
                    Text(
                        text = "retry",
                        color = FlipperBlack,
                        fontFamily = mono,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.Bold,
                        modifier = Modifier
                            .clip(RoundedCornerShape(4.dp))
                            .background(FlipperOrange)
                            .clickable { refresh(force = true) }
                            .padding(horizontal = 22.dp, vertical = 8.dp),
                    )
                }
            }
            filtered == null -> Box(
                modifier = Modifier.fillMaxSize(),
                contentAlignment = Alignment.Center,
            ) {
                CircularProgressIndicator(color = FlipperOrange)
            }
            else -> androidx.compose.material3.pulltorefresh.PullToRefreshBox(
                isRefreshing = refreshing,
                onRefresh = { refresh(force = true) },
                modifier = Modifier.fillMaxSize(),
            ) {
                Column(modifier = Modifier.fillMaxSize()) {
                if (offline) {
                    // Stale cache beats an empty screen, but the user must
                    // know installs and fresh entries are unavailable.
                    Text(
                        // Short on purpose: the pixel face is wide, and the
                        // catalog context carries the rest of the meaning —
                        // longer strings forced a tiny font or an ugly wrap.
                        text = "offline · cached",
                        color = FlipperBlack,
                        fontFamily = mono,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.Bold,
                        maxLines = 1,
                        softWrap = false,
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(FlipperOrange)
                            .padding(horizontal = 16.dp, vertical = 5.dp),
                    )
                }
                LazyColumn(modifier = Modifier.fillMaxSize()) {
                items(filtered, key = { it.versionUid }) { app ->
                    val busy = installing == app.versionUid
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { selected = app }
                            .padding(horizontal = 16.dp, vertical = 10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = app.name,
                                color = FlipperWhite,
                                fontFamily = mono,
                                fontSize = 14.sp,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            if (app.shortDescription.isNotBlank()) {
                                Text(
                                    text = app.shortDescription,
                                    color = FlipperGray,
                                    fontFamily = mono,
                                    fontSize = 11.sp,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                        }
                        Spacer(modifier = Modifier.width(8.dp))
                        val isInstalled = installedEntryOf(installedEntries, app) != null
                        if (busy) {
                            CircularProgressIndicator(
                                color = FlipperOrange,
                                modifier = Modifier.size(18.dp),
                                strokeWidth = 2.dp,
                            )
                        } else if (isInstalled) {
                            Text(
                                text = "INSTALLED",
                                color = FlipperDarkGray,
                                fontFamily = mono,
                                fontSize = 10.sp,
                                fontWeight = FontWeight.Bold,
                                modifier = Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
                            )
                        } else {
                            Text(
                                text = "GET",
                                color = FlipperOrange,
                                fontFamily = mono,
                                fontSize = 12.sp,
                                fontWeight = FontWeight.Bold,
                                modifier = Modifier
                                    .clip(RoundedCornerShape(4.dp))
                                    .clickable { install(app) }
                                    .padding(horizontal = 10.dp, vertical = 6.dp),
                            )
                        }
                    }
                    HorizontalDivider(color = FlipperDarkGray.copy(alpha = 0.5f))
                }
                }
                }
            }
        }
    }
}

@Composable
fun ErrorScreen(message: String, onBack: () -> Unit) {
    androidx.activity.compose.BackHandler(onBack = onBack)
    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text("runtime error", color = FlipperOrange, fontFamily = mono, fontSize = 18.sp)
        Spacer(modifier = Modifier.height(12.dp))
        Text(message, color = FlipperGray, fontFamily = mono, fontSize = 12.sp)
        Spacer(modifier = Modifier.height(24.dp))
        Text(
            text = "< BACK",
            color = FlipperOrange,
            fontFamily = mono,
            modifier = Modifier
                .clip(RoundedCornerShape(4.dp))
                .clickable(onClick = onBack)
                .padding(8.dp),
        )
    }
}

/** Eight-tooth gear rasterized onto a pixel grid: filled cells are drawn as
 *  squares, so it reads as pixel art at any size instead of a smooth vector. */
@Composable
private fun PixelGear(color: androidx.compose.ui.graphics.Color, modifier: Modifier = Modifier) {
    androidx.compose.foundation.Canvas(modifier = modifier) {
        val grid = 16
        val cell = size.width / grid
        for (gy in 0 until grid) {
            for (gx in 0 until grid) {
                val dx = gx - grid / 2f + 0.5f
                val dy = gy - grid / 2f + 0.5f
                val r = kotlin.math.sqrt(dx * dx + dy * dy)
                val angle = kotlin.math.atan2(dy, dx)
                val tooth = kotlin.math.cos(4f * angle) > 0.55f && r in 3.8f..6.9f
                val body = r <= 5.1f
                val hole = r <= 1.9f
                if ((body || tooth) && !hole) {
                    drawRect(
                        color = color,
                        topLeft = androidx.compose.ui.geometry.Offset(gx * cell, gy * cell),
                        size = androidx.compose.ui.geometry.Size(cell + 0.5f, cell + 0.5f),
                    )
                }
            }
        }
    }
}

@Composable
private fun CategoryChip(label: String, active: Boolean, onClick: () -> Unit) {
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(4.dp))
            .background(if (active) FlipperOrange else FlipperDarkGray)
            .clickable(onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
    ) {
        Text(
            text = label,
            color = if (active) Color.Black else FlipperGray,
            fontFamily = mono,
            fontSize = 10.sp,
            fontWeight = if (active) FontWeight.Bold else FontWeight.Normal,
        )
    }
}


