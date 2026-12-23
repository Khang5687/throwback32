// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import org.json.JSONObject

/**
 * Whether a newer root module is published: the module's own update file
 * (module/update.json, the `updateJson` of module.prop) against the installed
 * module.prop. A notice only: the root manager installs the module, the app
 * never does. Asked at most once a day, like the app's own check ([Updates]),
 * and only while Settings lets the launch check run.
 */
object ModuleUpdates {
    const val UPDATE_JSON = "https://raw.githubusercontent.com/Khang5687/throwback32/main/module/update.json"

    private const val DAY_MS = 24 * 60 * 60 * 1000L
    private const val TIMEOUT_MS = 15_000
    private const val PREFS = "updates"
    private const val CHECKED_AT = "module_checked_at"
    private const val LATEST = "module_latest"

    /** One published module: what module/update.json says. */
    data class Info(val version: String, val versionCode: Int, val zipUrl: String)

    /** The published module when it is newer than [installed], else null. Never throws. */
    fun check(context: Context, installed: RootModule.State, url: String = UPDATE_JSON): Info? {
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val now = System.currentTimeMillis()
        var latest = prefs.getString(LATEST, null)?.let { runCatching { parse(it) }.getOrNull() }
        if (UpdateRules.due(prefs.getLong(CHECKED_AT, 0L), now, DAY_MS)) {
            val fetched = runCatching { GuestOffline.ourselves { fetch(url) } }
                .onFailure { ArmbatLog.w("Armbat", "module update check failed: ${it.message}") }
                .getOrNull()
            ArmbatLog.i("Armbat", "module update check: ${installed.versionCode} -> ${fetched?.versionCode}")
            prefs.edit().apply {
                putLong(CHECKED_AT, now)
                fetched?.let { putString(LATEST, it.toJson()) }
            }.apply()
            latest = fetched ?: latest
        }
        return latest?.takeIf { newer(it, installed) }
    }

    fun newer(published: Info, installed: RootModule.State): Boolean = published.versionCode > installed.versionCode

    fun parse(text: String): Info {
        val json = JSONObject(text)
        val version = json.getString("version")
        val code = json.getInt("versionCode")
        if (version.isBlank() || code <= 0) throw IOException("no module version in update.json")
        return Info(version, code, json.optString("zipUrl"))
    }

    fun fetch(url: String): Info {
        val connection = (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = TIMEOUT_MS
            readTimeout = TIMEOUT_MS
            // raw.githubusercontent.com, like the API, wants a user agent.
            setRequestProperty("User-Agent", "Armbat/${BuildConfig.VERSION_NAME}")
        }
        try {
            if (connection.responseCode != HttpURLConnection.HTTP_OK) {
                throw IOException("HTTP ${connection.responseCode}")
            }
            return parse(connection.inputStream.bufferedReader().use { it.readText() })
        } finally {
            connection.disconnect()
        }
    }

    private fun Info.toJson(): String =
        JSONObject().put("version", version).put("versionCode", versionCode).put("zipUrl", zipUrl).toString()
}
