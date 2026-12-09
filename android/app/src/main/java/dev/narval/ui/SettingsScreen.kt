package dev.narval.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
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
private val Amber = Color(0xFFFFB340)
private val ShellOrange = Color(0xFFE86A17)
private val PaperWhite = Color(0xFFF5EFE4)

@Composable
fun SettingsScreen(
    settings: SettingsStore,
    onBack: () -> Unit,
) {
    var vibration by remember { mutableStateOf(settings.vibrationEnabled) }
    var sound by remember { mutableStateOf(settings.soundEnabled) }
    var backlight by remember { mutableStateOf(settings.lcdBacklight) }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(InkDark)
            .padding(horizontal = 24.dp, vertical = 16.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                "SETTINGS",
                color = ShellOrange,
                fontSize = 18.sp,
                fontWeight = FontWeight.Black,
                letterSpacing = 4.sp,
            )
            TextButton(onClick = onBack) {
                Text("done", color = Amber)
            }
        }
        Spacer(modifier = Modifier.height(24.dp))

        SettingRow(
            title = "Vibration",
            subtitle = "Buzz when the app asks the firmware for it",
            checked = vibration,
        ) {
            vibration = it
            settings.vibrationEnabled = it
        }
        SettingRow(
            title = "Sound",
            subtitle = "Piezo beeps and melodies from notification sequences",
            checked = sound,
        ) {
            sound = it
            settings.soundEnabled = it
        }
        SettingRow(
            title = "LCD backlight tint",
            subtitle = "Amber glow behind the emulated screen",
            checked = backlight,
        ) {
            backlight = it
            settings.lcdBacklight = it
        }

        Spacer(modifier = Modifier.weight(1f))
        Text(
            "Narval — HLE runtime for Flipper Zero apps",
            color = PaperWhite.copy(alpha = 0.35f),
            fontSize = 12.sp,
        )
    }
}

@Composable
private fun SettingRow(
    title: String,
    subtitle: String,
    checked: Boolean,
    onChange: (Boolean) -> Unit,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 10.dp)
            .background(Color(0xFF1A1512), RoundedCornerShape(10.dp))
            .padding(horizontal = 16.dp, vertical = 12.dp),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(modifier = Modifier.weight(1f)) {
            Text(title, color = PaperWhite, fontSize = 16.sp, fontWeight = FontWeight.Bold)
            Text(subtitle, color = PaperWhite.copy(alpha = 0.55f), fontSize = 12.sp)
        }
        Switch(
            checked = checked,
            onCheckedChange = onChange,
            colors = SwitchDefaults.colors(
                checkedTrackColor = ShellOrange,
                checkedThumbColor = InkDark,
                uncheckedTrackColor = Color(0xFF3A2E24),
            ),
        )
    }
}
