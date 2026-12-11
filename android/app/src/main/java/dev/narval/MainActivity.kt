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

class MainActivity : ComponentActivity() {
    private val pendingUri = mutableStateOf<Uri?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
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
}

sealed interface AppState {
    data object Library : AppState
    data object Settings : AppState
    data object Onboarding : AppState
    data class Running(val runtime: NarvalRuntime, val entry: FapEntry) : AppState
    data class Error(val message: String) : AppState
}

@Composable
fun NarvalApp(
    library: FapLibrary,
    settings: dev.narval.settings.SettingsStore,
    initialUri: Uri? = null,
    lastPlayedStore: () -> android.content.SharedPreferences,
) {
    var state by remember {
        mutableStateOf<AppState>(
            if (settings.onboardingSeen) AppState.Library else AppState.Onboarding,
        )
    }
    val context = androidx.compose.ui.platform.LocalContext.current

    fun launch(entry: FapEntry) {
        val bytes = library.readBytes(entry)
        if (bytes == null) {
            state = AppState.Error("cannot read ${entry.file.name}")
            return
        }
        val runtime = NarvalRuntime(java.io.File(context.filesDir, "vfs").absolutePath)
        val error = runtime.loadFap(bytes, entry.file.name.removeSuffix(".fap"))
        if (error != null) {
            state = AppState.Error(error)
        } else {
            runtime.start()
            lastPlayedStore().edit().putString("last_fap", entry.file.name).apply()
            state = AppState.Running(runtime, entry)
        }
    }

    androidx.compose.runtime.LaunchedEffect(initialUri) {
        if (initialUri != null) {
            try {
                context.contentResolver.openInputStream(initialUri)?.use { input ->
                    val output = ByteArrayOutputStream()
                    input.copyTo(output)
                    val entry = library.import(output.toByteArray())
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
                onExit = {
                    current.runtime.stop()
                    current.runtime.destroy()
                    state = AppState.Library
                },
            )
            is AppState.Error -> dev.narval.ui.ErrorScreen(
                message = current.message,
                onBack = { state = AppState.Library },
            )
        }
    }
}
