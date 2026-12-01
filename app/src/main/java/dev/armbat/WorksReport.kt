// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.os.Build
import java.net.HttpURLConnection
import java.net.URL
import java.util.UUID
import org.json.JSONObject

/**
 * One "does this game work?" answer for the public works list: the
 * works_reports table of the project's Supabase (supabase/migrations), which
 * the publishable key may insert into and nothing else. The list shows
 * grouped counts only; the note stays private.
 *
 * It holds the game, the verdict, the phone's maker, model and Android
 * version, this app's version and how the game ran (in the container or
 * through the root module). No device or account IDs: the [id] is random,
 * made for this one answer, and the [installId] is a random UUID this app
 * made once for this install ([installId] below), so the list counts one
 * vote per install and game version, the newest answer winning.
 */
data class WorksReport(
    val id: String,
    val game: Game,
    val verdict: Verdict,
    val phone: Phone,
    val app: App,
    val note: String,
    val installId: String,
) {
    data class Game(val packageName: String, val label: String, val version: String)
    data class Phone(val maker: String, val model: String, val android: String, val sdk: Int)
    data class App(val version: String, val mode: Mode)

    enum class Verdict(val wire: String) { WORKS("works"), PARTLY("partly"), BROKEN("broken") }

    /** "app": the container ran it; "module": the root module's zygote did. */
    enum class Mode(val wire: String) { APP("app"), MODULE("module") }

    /** The row as the table takes it; every text cut to the table's limits. */
    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("schema", SCHEMA)
        .put(
            "game",
            JSONObject()
                .put("package", game.packageName.take(200))
                .put("label", game.label.take(100))
                .put("version", game.version.take(64)),
        )
        .put("verdict", verdict.wire)
        .put(
            "phone",
            JSONObject()
                .put("maker", phone.maker.take(64))
                .put("model", phone.model.take(64).ifEmpty { "unknown" })
                .put("android", phone.android.take(16).ifEmpty { "unknown" })
                .put("sdk", phone.sdk),
        )
        .put("app", JSONObject().put("version", app.version.take(32)).put("mode", app.mode.wire))
        .put("note", note)
        .put("install_id", installId)

    companion object {
        /** 2: rows carry install_id (supabase/migrations/20261201011500_works_install_id.sql). */
        const val SCHEMA = 2

        private const val PREFS = "works"
        private const val INSTALL_ID = "install_id"

        /** The app stops the note here; the table refuses longer ones. */
        const val NOTE_MAX = 300

        /** Next to crash_reports in the same project (REPORT_ENDPOINT names that table). */
        val endpoint: String
            get() = BuildConfig.REPORT_ENDPOINT.substringBeforeLast('/') + "/works_reports"

        val canSend: Boolean
            get() = CrashReports.canSend

        /**
         * This install's random UUID (v4, lower case), made on first use and
         * kept in the app's own settings, which are never backed up
         * (allowBackup is off). Not made from Android ID, IMEI, serial or any
         * other hardware or account ID: "clear data" or a reinstall makes a
         * new one.
         */
        @Synchronized
        fun installId(context: Context): String {
            val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            prefs.getString(INSTALL_ID, null)?.let { return it }
            val id = UUID.randomUUID().toString()
            prefs.edit().putString(INSTALL_ID, id).commit()
            return id
        }

        /** An answer about [game] from this phone; the note goes through the crash report redaction. */
        fun of(game: Game, verdict: Verdict, mode: Mode, note: String, installId: String): WorksReport = WorksReport(
            id = CrashReports.newId(),
            game = game,
            verdict = verdict,
            phone = Phone(Build.MANUFACTURER.orEmpty(), Build.MODEL.orEmpty(), Build.VERSION.RELEASE.orEmpty(), Build.VERSION.SDK_INT),
            app = App(BuildConfig.VERSION_NAME, mode),
            note = CrashRedaction.line(note.trim()).take(NOTE_MAX),
            installId = installId,
        )

        /**
         * Posts [report] to [url]. The key may insert but not read, so the
         * request asks for no row back (return=minimal): a 201 with an empty
         * body is "accepted". Blocking; call it off the main thread.
         */
        fun send(report: WorksReport, url: String = endpoint, key: String = BuildConfig.REPORT_KEY): Result<Unit> = runCatching {
            check(url.isNotEmpty() && key.isNotEmpty()) { "no report server in this build" }
            val connection = URL(url).openConnection() as HttpURLConnection
            try {
                connection.requestMethod = "POST"
                connection.connectTimeout = 15_000
                connection.readTimeout = 20_000
                connection.doOutput = true
                connection.setRequestProperty("Content-Type", "application/json")
                connection.setRequestProperty("Prefer", "return=minimal")
                for ((name, value) in CrashReports.keyHeaders(key)) {
                    connection.setRequestProperty(name, value)
                }
                connection.outputStream.use { it.write(report.toJson().toString().toByteArray(Charsets.UTF_8)) }
                val code = connection.responseCode
                check(code in 200..299) { "server answered $code" }
            } finally {
                connection.disconnect()
            }
        }
    }
}
