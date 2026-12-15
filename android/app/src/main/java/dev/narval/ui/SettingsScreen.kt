package dev.narval.ui

import android.content.Intent
import android.content.pm.PackageManager
import android.hardware.ConsumerIrManager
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
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.activity.compose.BackHandler
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.narval.diagnostics.NarvalLog
import dev.narval.settings.SettingsStore
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

private val InkDark = Color(0xFF0D0B09)
private val PanelDark = Color(0xFF17120E)
private val Amber = Color(0xFFFFB340)
private val AmberDim = Color(0xFF8A5A1E)
private val ShellOrange = Color(0xFFE86A17)
private val PaperWhite = Color(0xFFF5EFE4)

private data class SettingSpec(
    val title: String,
    val subtitle: String,
    val read: (SettingsStore) -> Boolean,
    val write: (SettingsStore, Boolean) -> Unit,
)

// The settings list mirrors hardware a phone can actually have. Radios the
// flipper has but phones never do (sub-ghz) or services with no real bridge
// implementation (bluetooth) have no business being user-facing toggles.
@Composable
fun SettingsScreen(
    settings: SettingsStore,
    onBack: () -> Unit,
) {
    BackHandler(onBack = onBack)
    val context = LocalContext.current
    val scope = rememberCoroutineScope()

    val hasNfc = remember {
        context.packageManager.hasSystemFeature(PackageManager.FEATURE_NFC)
    }
    val hasIr = remember {
        val ir = context.getSystemService(android.content.Context.CONSUMER_IR_SERVICE) as? ConsumerIrManager
        ir?.hasIrEmitter() == true
    }

    val specs = remember(hasNfc, hasIr) {
        buildList {
            add(
                SettingSpec(
                    "VIBRATION",
                    "buzz when the app asks the firmware for it",
                    { it.vibrationEnabled },
                    { s, v -> s.vibrationEnabled = v },
                ),
            )
            add(
                SettingSpec(
                    "SOUND",
                    "piezo beeps from notification sequences",
                    { it.soundEnabled },
                    { s, v -> s.soundEnabled = v },
                ),
            )
            add(
                SettingSpec(
                    "LCD BACKLIGHT",
                    "amber glow behind the emulated screen",
                    { it.lcdBacklight },
                    { s, v -> s.lcdBacklight = v },
                ),
            )
            if (hasIr) {
                add(
                    SettingSpec(
                        "INFRARED",
                        "blast ir signals through the phone emitter",
                        { it.infraredEnabled },
                        { s, v -> s.infraredEnabled = v },
                    ),
                )
            }
            if (hasNfc) {
                add(
                    SettingSpec(
                        "NFC",
                        "detect real cards with the phone reader",
                        { it.nfcEnabled },
                        { s, v -> s.nfcEnabled = v },
                    ),
                )
            }
        }
    }

    var exportStatus by remember { mutableStateOf<String?>(null) }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(InkDark)
            .statusBarsPadding()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp, vertical = 14.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                "SETTINGS",
                color = ShellOrange,
                fontFamily = PixelFont,
                fontSize = 16.sp,
                letterSpacing = 3.sp,
            )
            Box(
                modifier = Modifier
                    .border(2.dp, AmberDim, RoundedCornerShape(4.dp))
                    .clickable(onClick = onBack)
                    .padding(horizontal = 14.dp, vertical = 8.dp),
            ) {
                Text("done", color = Amber, fontFamily = PixelFont, fontSize = 10.sp)
            }
        }
        Spacer(modifier = Modifier.height(22.dp))

        Text(
            "HARDWARE",
            color = PaperWhite.copy(alpha = 0.4f),
            fontFamily = PixelFont,
            fontSize = 8.sp,
            letterSpacing = 2.sp,
        )
        Spacer(modifier = Modifier.height(8.dp))

        specs.forEach { spec ->
            var checked by remember { mutableStateOf(spec.read(settings)) }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 6.dp)
                    .background(PanelDark, RoundedCornerShape(6.dp))
                    .border(1.dp, AmberDim.copy(alpha = 0.35f), RoundedCornerShape(6.dp))
                    .clickable {
                        checked = !checked
                        spec.write(settings, checked)
                        NarvalLog.i("settings", "${spec.title} = $checked")
                    }
                    .padding(horizontal = 14.dp, vertical = 13.dp),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        spec.title,
                        color = PaperWhite,
                        fontFamily = PixelFont,
                        fontSize = 11.sp,
                    )
                    Spacer(modifier = Modifier.height(5.dp))
                    Text(
                        spec.subtitle,
                        color = PaperWhite.copy(alpha = 0.5f),
                        fontFamily = PixelFont,
                        fontSize = 7.sp,
                        lineHeight = 11.sp,
                    )
                }
                Spacer(modifier = Modifier.size(12.dp))
                PixelToggle(checked)
            }
        }

        Spacer(modifier = Modifier.height(22.dp))
        Text(
            "DIAGNOSTICS",
            color = PaperWhite.copy(alpha = 0.4f),
            fontFamily = PixelFont,
            fontSize = 8.sp,
            letterSpacing = 2.sp,
        )
        Spacer(modifier = Modifier.height(8.dp))

        ActionRow(
            title = "EXPORT LOGS",
            subtitle = "share the diagnostic log — helps when something misbehaves",
        ) {
            NarvalLog.i("settings", "log export requested")
            scope.launch {
                val text = withContext(Dispatchers.IO) { NarvalLog.readAll() }
                if (text.isBlank()) {
                    exportStatus = "log is empty"
                    return@launch
                }
                val intent = Intent(Intent.ACTION_SEND).apply {
                    type = "text/plain"
                    putExtra(Intent.EXTRA_SUBJECT, "narval logs")
                    putExtra(Intent.EXTRA_TEXT, text)
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                }
                try {
                    context.startActivity(Intent.createChooser(intent, "export narval logs").apply {
                        addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    })
                    exportStatus = null
                } catch (e: Exception) {
                    NarvalLog.e("settings", "log export failed", e)
                    exportStatus = "export failed"
                }
            }
        }

        ActionRow(
            title = "CLEAR LOGS",
            subtitle = "wipe the on-device diagnostic log",
        ) {
            NarvalLog.clear()
            exportStatus = "log cleared"
        }

        exportStatus?.let {
            Spacer(modifier = Modifier.height(8.dp))
            Text(
                it,
                color = Amber,
                fontFamily = PixelFont,
                fontSize = 8.sp,
            )
        }

        Spacer(modifier = Modifier.height(28.dp))
        Text(
            "narval — hle runtime for flipper apps",
            color = PaperWhite.copy(alpha = 0.3f),
            fontFamily = PixelFont,
            fontSize = 7.sp,
        )
    }
}

@Composable
private fun ActionRow(title: String, subtitle: String, onClick: () -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 6.dp)
            .background(PanelDark, RoundedCornerShape(6.dp))
            .border(1.dp, AmberDim.copy(alpha = 0.35f), RoundedCornerShape(6.dp))
            .clickable(onClick = onClick)
            .padding(horizontal = 14.dp, vertical = 13.dp),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(modifier = Modifier.weight(1f)) {
            Text(
                title,
                color = PaperWhite,
                fontFamily = PixelFont,
                fontSize = 11.sp,
            )
            Spacer(modifier = Modifier.height(5.dp))
            Text(
                subtitle,
                color = PaperWhite.copy(alpha = 0.5f),
                fontFamily = PixelFont,
                fontSize = 7.sp,
                lineHeight = 11.sp,
            )
        }
        Spacer(modifier = Modifier.size(12.dp))
        Text(">", color = ShellOrange, fontFamily = PixelFont, fontSize = 12.sp)
    }
}

@Composable
private fun PixelToggle(checked: Boolean) {
    // Square pixel toggle: a bordered box with the inner slab snapped to the
    // on or off end — no material chrome anywhere near the shell aesthetic.
    Box(
        modifier = Modifier
            .size(width = 46.dp, height = 24.dp)
            .border(2.dp, if (checked) ShellOrange else AmberDim.copy(alpha = 0.6f), RoundedCornerShape(3.dp))
            .padding(3.dp),
    ) {
        Box(
            modifier = Modifier
                .size(16.dp)
                .align(if (checked) Alignment.CenterEnd else Alignment.CenterStart)
                .background(
                    if (checked) ShellOrange else AmberDim.copy(alpha = 0.5f),
                    RoundedCornerShape(2.dp),
                ),
        )
    }
}
