package dev.narval.settings

import android.content.Context
import android.content.SharedPreferences

/** User-tunable shell preferences, persisted across launches. */
class SettingsStore(context: Context) {
    private val prefs: SharedPreferences =
        context.getSharedPreferences("narval_settings", Context.MODE_PRIVATE)

    var vibrationEnabled: Boolean
        get() = prefs.getBoolean(KEY_VIBRATION, true)
        set(value) = prefs.edit().putBoolean(KEY_VIBRATION, value).apply()

    var soundEnabled: Boolean
        get() = prefs.getBoolean(KEY_SOUND, true)
        set(value) = prefs.edit().putBoolean(KEY_SOUND, value).apply()

    var infraredEnabled: Boolean
        get() = prefs.getBoolean(KEY_INFRARED, true)
        set(value) = prefs.edit().putBoolean(KEY_INFRARED, value).apply()

    var nfcEnabled: Boolean
        get() = prefs.getBoolean(KEY_NFC, true)
        set(value) = prefs.edit().putBoolean(KEY_NFC, value).apply()

    var bluetoothEnabled: Boolean
        get() = prefs.getBoolean(KEY_BLUETOOTH, true)
        set(value) = prefs.edit().putBoolean(KEY_BLUETOOTH, value).apply()

    var subghzEnabled: Boolean
        get() = prefs.getBoolean(KEY_SUBGHZ, true)
        set(value) = prefs.edit().putBoolean(KEY_SUBGHZ, value).apply()

    var onboardingSeen: Boolean
        get() = prefs.getBoolean(KEY_ONBOARDING, false)
        set(value) = prefs.edit().putBoolean(KEY_ONBOARDING, value).apply()

    /** Wipes every stored preference back to factory defaults. */
    fun clearAll() = prefs.edit().clear().apply()

    var lcdBacklight: Boolean
        get() = prefs.getBoolean(KEY_BACKLIGHT, true)
        set(value) = prefs.edit().putBoolean(KEY_BACKLIGHT, value).apply()

    private companion object {
        const val KEY_INFRARED = "infrared_enabled"
        const val KEY_NFC = "nfc_enabled"
        const val KEY_BLUETOOTH = "bluetooth_enabled"
        const val KEY_SUBGHZ = "subghz_enabled"
        const val KEY_VIBRATION = "vibration_enabled"
        const val KEY_SOUND = "sound_enabled"
        const val KEY_ONBOARDING = "onboarding_seen"
        const val KEY_BACKLIGHT = "lcd_backlight"
    }
}
