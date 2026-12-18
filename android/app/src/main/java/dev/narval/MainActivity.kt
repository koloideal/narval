package dev.narval

import android.net.Uri
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import dev.narval.library.FapEntry
import dev.narval.library.FapLibrary
import dev.narval.runtime.NarvalRuntime
import dev.narval.ui.EmulatorScreen
import dev.narval.ui.LibraryScreen
import dev.narval.ui.NarvalTheme
import java.io.ByteArrayOutputStream
import kotlinx.coroutines.launch

class MainActivity : ComponentActivity() {
    private val pendingUri = mutableStateOf<Uri?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        dev.narval.diagnostics.NarvalLog.init(applicationContext)
        dev.narval.diagnostics.NarvalLog.device(applicationContext)
        dev.narval.diagnostics.NarvalLog.i("app", "onCreate")
        pendingUri.value = intent?.data
        val library = FapLibrary(applicationContext).also {
            dev.narval.library.CatalogClient.initDiskCache(applicationContext.cacheDir)
        }
        val settings = dev.narval.settings.SettingsStore(applicationContext)
        setContent {
            NarvalTheme {
                NarvalApp(
                    library = library,
                    settings = settings,
                    initialUri = pendingUri.value,
                    onUriConsumed = { pendingUri.value = null },
                    lastPlayedStore = {
                        getSharedPreferences("narval", MODE_PRIVATE)
                    },
                )
            }
        }
    }

    override fun onNewIntent(intent: android.content.Intent) {
        super.onNewIntent(intent)
        pendingUri.value = intent.data
    }

    // Pause control lives in the activity, not in compose observers: event
    // pairing across destruction/recreation is guaranteed here, and a game
    // frozen because an ON_START never reached a composable observer is
    // indistinguishable from a crash to the user.
    override fun onStart() {
        super.onStart()
        ActiveRuntime.foregrounded = true
        if (ActiveRuntime.runtime != null) {
            dev.narval.diagnostics.NarvalLog.i("app", "foreground — runtime resumed")
        }
        ActiveRuntime.runtime?.setPaused(false)
    }

    override fun onStop() {
        super.onStop()
        ActiveRuntime.foregrounded = false
        if (ActiveRuntime.runtime != null) {
            dev.narval.diagnostics.NarvalLog.i("app", "backgrounded — runtime paused")
        }
        ActiveRuntime.runtime?.setPaused(true)
    }
}

sealed interface AppState {
    data object Library : AppState
    data object Settings : AppState
    data object Onboarding : AppState
    data class Running(val runtime: NarvalRuntime, val entry: FapEntry) : AppState
    data class Error(val message: String) : AppState
}

/** Process-level holder for the one running guest. Configuration changes
 *  (rotation, theme, multi-window) recreate the activity and would otherwise
 *  orphan the native pump thread — still running, unreachable, unkillable.
 *  Keeping the bridge object here lets the recreated composition re-attach
 *  instead, so the game survives rotation exactly where it was. */
object ActiveRuntime {
    var runtime: NarvalRuntime? = null
    var entry: FapEntry? = null

    // Written by MainActivity.onStart/onStop; the adoption path reads it
    // because composable scope has no access to the activity lifecycle.
    @Volatile
    var foregrounded: Boolean = true

    fun adopt(runtime: NarvalRuntime, entry: FapEntry) {
        this.runtime = runtime
        this.entry = entry
    }

    fun release(): Pair<NarvalRuntime, FapEntry>? {
        val r = runtime
        val e = entry
        runtime = null
        entry = null
        return if (r != null && e != null) r to e else null
    }
}

@Composable
fun NarvalApp(
    library: FapLibrary,
    settings: dev.narval.settings.SettingsStore,
    initialUri: Uri? = null,
    onUriConsumed: () -> Unit = {},
    lastPlayedStore: () -> android.content.SharedPreferences,
) {
    var state by remember {
        mutableStateOf<AppState>(
            when {
                // A recreated activity re-attaches to the still-running guest
                // instead of dropping it on the floor.
                ActiveRuntime.runtime != null && ActiveRuntime.entry != null ->
                    AppState.Running(ActiveRuntime.runtime!!, ActiveRuntime.entry!!)
                settings.onboardingSeen -> AppState.Library
                else -> AppState.Onboarding
            },
        )
    }
    val context = androidx.compose.ui.platform.LocalContext.current

    val launchScope = androidx.compose.runtime.rememberCoroutineScope()

    fun launch(entry: FapEntry) {
        dev.narval.diagnostics.NarvalLog.i("run", "launch: ${entry.file.name}")
        // Launching over a live runtime (a new VIEW intent arriving mid-game)
        // must retire the old one first — adoption overwrites the holder, and
        // an overwritten runtime is a leaked native thread nobody can stop.
        ActiveRuntime.release()?.first?.let { old ->
            dev.narval.diagnostics.NarvalLog.w("run", "launching over a live runtime — retiring it")
            old.stop()
            old.destroy()
        }
        // Disk reads, the system-data seeding walk, ELF parsing and memory
        // mapping all block for hundreds of milliseconds on large apps —
        // none of that may run on the UI thread.
        launchScope.launch(kotlinx.coroutines.Dispatchers.IO + kotlinx.coroutines.NonCancellable) {
            val bytes = library.readBytes(entry)
            if (bytes == null) {
                dev.narval.diagnostics.NarvalLog.e("run", "cannot read ${entry.file.name}")
                kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                    state = AppState.Error("cannot read ${entry.file.name}")
                }
                return@launch
            }
            val vfsRoot = java.io.File(context.filesDir, "vfs")
            // Firmware system applications expect the factory sd-image data —
            // the apps_data plugin trees their resources bundle ships. The seed
            // is copy-if-missing, so re-running it before every launch heals
            // deletions without ever overwriting user-written data. System
            // entries import under their appid filename, which is what makes
            // this check reliable.
            if (entry.file.nameWithoutExtension in dev.narval.library.SystemAppsRepository.systemAppIds(context)) {
                dev.narval.library.SystemAppsRepository.seedSystemData(context, vfsRoot)
            }
            val runtime = NarvalRuntime(vfsRoot.absolutePath)
            val error = runtime.loadFap(bytes, entry.file.name.removeSuffix(".fap"))
            kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Main) {
                if (error != null) {
                    dev.narval.diagnostics.NarvalLog.e("run", "load failed for ${entry.file.name}: $error")
                    runtime.destroy()
                    state = AppState.Error(error)
                } else {
                    runtime.start()
                    dev.narval.diagnostics.NarvalLog.i("run", "started: ${entry.file.name}")
                    lastPlayedStore().edit().putString("last_fap", entry.file.name).apply()
                    // The load window is long enough for the user to
                    // background the app mid-launch; adopting unpaused would
                    // run the pump with nobody watching.
                    if (!ActiveRuntime.foregrounded) {
                        runtime.setPaused(true)
                    }
                    ActiveRuntime.adopt(runtime, entry)
                    state = AppState.Running(runtime, entry)
                }
            }
        }
    }

    // Exit is idempotent: the chord, the long-back hold, the guest finishing
    // and the system back gesture can all fire within the same frame, but the
    // teardown must happen exactly once.
    fun exitRuntime(crashError: String? = null) {
        val released = ActiveRuntime.release() ?: return
        if (crashError != null) {
            dev.narval.diagnostics.NarvalLog.e("run", "${released.second.file.name} crashed: $crashError")
        } else {
            dev.narval.diagnostics.NarvalLog.i("run", "exit: ${released.second.file.name}")
        }
        // Transition the UI first — the entry is already released so nothing
        // else references it. The stop/join itself can block on a guest NFC
        // card round-trip and must not stall the main thread.
        state = if (crashError != null) {
            AppState.Error("${released.second.displayName} crashed: $crashError")
        } else {
            AppState.Library
        }
        Thread {
            released.first.stop()
            released.first.destroy()
        }.start()
    }

    androidx.compose.runtime.LaunchedEffect(initialUri) {
        if (initialUri != null) {
            // Consumed immediately: configuration changes re-deliver the same
            // VIEW intent, and re-importing it would spawn a second runtime
            // over the one the activity just re-attached to.
            onUriConsumed()
            try {
                // The stream copy and ELF parse can block for hundreds of
                // milliseconds — the LaunchedEffect itself runs on Main.
                val bytes = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                    context.contentResolver.openInputStream(initialUri)?.use { input ->
                        val output = ByteArrayOutputStream()
                        input.copyTo(output)
                        output.toByteArray()
                    }
                }
                if (bytes != null) {
                    val entry = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                        library.import(bytes)
                    }
                    if (entry != null) launch(entry)
                }
            } catch (e: Exception) {
                state = AppState.Error("failed to read fap: ${e.message}")
            }
        }
    }

    Surface(
        modifier = Modifier.fillMaxSize(),
        color = MaterialTheme.colorScheme.background,
    ) {
        when (val current = state) {
            is AppState.Library -> LibraryScreen(
                library = library,
                onLaunch = ::launch,
                onOpenSettings = { state = AppState.Settings },
                settings = settings,
                onResetData = {
                    library.clear()
                    dev.narval.library.CatalogClient.clearCache()
                    dev.narval.library.SystemAppsRepository.clearCache(context)
                    settings.clearAll()
                    context.getSharedPreferences("narval", android.content.Context.MODE_PRIVATE)
                        .edit().clear().apply()
                    java.io.File(context.filesDir, "vfs").deleteRecursively()
                    state = AppState.Onboarding
                },
            )
            is AppState.Settings -> dev.narval.ui.SettingsScreen(
                settings = settings,
                onBack = { state = AppState.Library },
            )
            is AppState.Onboarding -> dev.narval.ui.OnboardingScreen(
                onFinish = {
                    settings.onboardingSeen = true
                    state = AppState.Library
                },
            )
            is AppState.Running -> EmulatorScreen(
                runtime = current.runtime,
                entry = current.entry,
                settings = settings,
                onExit = { error -> exitRuntime(error) },
            )
            is AppState.Error -> dev.narval.ui.ErrorScreen(
                message = current.message,
                onBack = { state = AppState.Library },
            )
        }
    }
}
