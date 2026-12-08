package dev.narval

import android.net.Uri
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import dev.narval.runtime.NarvalRuntime
import dev.narval.ui.EmulatorControls
import dev.narval.ui.FlipperDisplay
import dev.narval.ui.FlipperOrange
import dev.narval.ui.NarvalTheme
import kotlinx.coroutines.delay
import java.io.ByteArrayOutputStream

class MainActivity : ComponentActivity() {
    private val pendingUri = mutableStateOf<Uri?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        pendingUri.value = intent?.data
        setContent {
            NarvalTheme {
                NarvalApp(initialUri = pendingUri.value)
            }
        }
    }

    override fun onNewIntent(intent: android.content.Intent) {
        super.onNewIntent(intent)
        pendingUri.value = intent.data
    }
}

private sealed interface AppState {
    data object Library : AppState
    data class Running(val runtime: NarvalRuntime) : AppState
    data class Error(val message: String) : AppState
}

@Composable
fun NarvalApp(initialUri: Uri? = null) {
    var state by remember { mutableStateOf<AppState>(AppState.Library) }

    val context = androidx.compose.ui.platform.LocalContext.current
    LaunchedEffect(initialUri) {
        if (initialUri != null) {
            try {
                context.contentResolver.openInputStream(initialUri)?.use { input ->
                    val output = ByteArrayOutputStream()
                    input.copyTo(output)
                    val bytes = output.toByteArray()
                    val runtime = NarvalRuntime()
                    val error = runtime.loadFap(bytes)
                    if (error != null) {
                        state = AppState.Error(error)
                    } else {
                        runtime.start()
                        state = AppState.Running(runtime)
                    }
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
                onFapLoaded = { bytes ->
                    val runtime = NarvalRuntime()
                    val error = runtime.loadFap(bytes)
                    if (error != null) {
                        state = AppState.Error(error)
                    } else {
                        runtime.start()
                        state = AppState.Running(runtime)
                    }
                },
            )
            is AppState.Running -> EmulatorScreen(
                runtime = current.runtime,
                onExit = {
                    current.runtime.stop()
                    current.runtime.destroy()
                    state = AppState.Library
                },
            )
            is AppState.Error -> ErrorScreen(
                message = current.message,
                onBack = { state = AppState.Library },
            )
        }
    }
}

@Composable
private fun LibraryScreen(onFapLoaded: (ByteArray) -> Unit) {
    val picker = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.OpenDocument(),
    ) { uri: Uri? ->
        if (uri != null) {
            // ContentResolver access happens inside the composable host.
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text = "narval",
            style = MaterialTheme.typography.displayMedium,
            color = FlipperOrange,
        )
        Spacer(modifier = Modifier.height(8.dp))
        Text(
            text = "Flipper Zero application runtime",
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
        )
        Spacer(modifier = Modifier.height(48.dp))
        val openDocument = rememberLauncherForActivityResult(
            contract = ActivityResultContracts.OpenDocument(),
        ) { uri: Uri? ->
            uri ?: return@rememberLauncherForActivityResult
        }
        // The actual file read requires context; delegate to a helper button composable.
        FapPickerButton(onFapLoaded = onFapLoaded)
    }
}

@Composable
private fun FapPickerButton(onFapLoaded: (ByteArray) -> Unit) {
    val context = androidx.compose.ui.platform.LocalContext.current
    var loading by remember { mutableStateOf(false) }
    val launcher = rememberLauncherForActivityResult(
        contract = ActivityResultContracts.OpenDocument(),
    ) { uri: Uri? ->
        if (uri == null) return@rememberLauncherForActivityResult
        loading = true
        try {
            context.contentResolver.openInputStream(uri)?.use { input ->
                val output = ByteArrayOutputStream()
                input.copyTo(output)
                onFapLoaded(output.toByteArray())
            }
        } finally {
            loading = false
        }
    }

    Button(
        onClick = { launcher.launch(arrayOf("*/*")) },
        shape = RoundedCornerShape(12.dp),
        colors = ButtonDefaults.buttonColors(
            containerColor = FlipperOrange,
            contentColor = MaterialTheme.colorScheme.onPrimary,
        ),
        modifier = Modifier
            .fillMaxWidth()
            .height(56.dp),
    ) {
        if (loading) {
            CircularProgressIndicator(modifier = Modifier.size(20.dp))
        } else {
            Text("Open .fap file")
        }
    }
}

@Composable
private fun EmulatorScreen(
    runtime: NarvalRuntime,
    onExit: () -> Unit,
) {
    var pixels by remember { mutableStateOf<IntArray?>(null) }
    var finished by remember { mutableStateOf(false) }

    LaunchedEffect(runtime) {
        while (true) {
            pixels = runtime.framebuffer()
            finished = runtime.isFinished()
            if (finished) break
            delay(16)
        }
    }

    DisposableEffect(runtime) {
        onDispose {
            runtime.stop()
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(16.dp),
        verticalArrangement = Arrangement.SpaceBetween,
    ) {
        FlipperDisplay(
            pixels = pixels,
            modifier = Modifier.padding(top = 16.dp),
        )

        if (finished) {
            Text(
                text = "application finished",
                color = FlipperOrange,
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(8.dp),
                textAlign = TextAlign.Center,
            )
        }

        EmulatorControls(
            onKey = { key, type -> runtime.injectInput(key, type) },
        )

        Button(
            onClick = onExit,
            shape = RoundedCornerShape(12.dp),
            colors = ButtonDefaults.buttonColors(
                containerColor = MaterialTheme.colorScheme.surfaceVariant,
                contentColor = MaterialTheme.colorScheme.onSurface,
            ),
            modifier = Modifier
                .fillMaxWidth()
                .height(48.dp),
        ) {
            Text("Close application")
        }
    }
}

@Composable
private fun ErrorScreen(message: String, onBack: () -> Unit) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text = "Failed to load application",
            style = MaterialTheme.typography.titleLarge,
            color = FlipperOrange,
        )
        Spacer(modifier = Modifier.height(16.dp))
        Text(
            text = message,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center,
        )
        Spacer(modifier = Modifier.height(32.dp))
        Button(onClick = onBack) {
            Text("Back")
        }
    }
}
