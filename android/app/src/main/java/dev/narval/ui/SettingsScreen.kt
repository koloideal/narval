package dev.narval.ui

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
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import dev.narval.settings.SettingsStore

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

private val settingSpecs = listOf(
    SettingSpec(
        "VIBRATION",
        "buzz when the app asks the firmware for it",
        { it.vibrationEnabled },
        { s, v -> s.vibrationEnabled = v },
    ),
    SettingSpec(
        "SOUND",
        "piezo beeps from notification sequences",
        { it.soundEnabled },
        { s, v -> s.soundEnabled = v },
    ),
    SettingSpec(
        "LCD BACKLIGHT",
        "amber glow behind the emulated screen",
        { it.lcdBacklight },
        { s, v -> s.lcdBacklight = v },
    ),
    SettingSpec(
        "INFRARED",
        "blast ir signals through the phone emitter",
        { it.infraredEnabled },
        { s, v -> s.infraredEnabled = v },
    ),
    SettingSpec(
        "NFC",
        "detect real cards with the phone reader",
        { it.nfcEnabled },
        { s, v -> s.nfcEnabled = v },
    ),
    SettingSpec(
        "BLUETOOTH",
        "radio services for bt-aware apps",
        { it.bluetoothEnabled },
        { s, v -> s.bluetoothEnabled = v },
    ),
    SettingSpec(
        "SUB-GHZ",
        "virtual radio backend for rf apps",
        { it.subghzEnabled },
        { s, v -> s.subghzEnabled = v },
    ),
)

@Composable
fun SettingsScreen(
    settings: SettingsStore,
    onBack: () -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(InkDark)
            .statusBarsPadding()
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

        settingSpecs.forEach { spec ->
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

        Spacer(modifier = Modifier.weight(1f))
        Text(
            "narval — hle runtime for flipper apps",
            color = PaperWhite.copy(alpha = 0.3f),
            fontFamily = PixelFont,
            fontSize = 7.sp,
        )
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
