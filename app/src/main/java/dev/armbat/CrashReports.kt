// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.os.Build
import android.system.Os
import android.system.OsConstants
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.net.HttpURLConnection
import java.net.URL
import java.security.SecureRandom

/**
 * The crash reports the phone keeps, the user's choice of what happens to
 * them, and the two ways one leaves the phone that need no other app: the
 * notification that offers it and the POST to the report server.
 *
 * Everything is a file under filesDir/crash-reports, because three processes
 * use it: the shell writes the running game's session, the watcher in
 * ":report" writes reports, and the review screen (also ":report") reads and
 * updates them. A file needs no locking for one writer at a time, which is how
 * these are used.
 */
object CrashReports {
    /** What happens when a game crashes; the first is the default. */
    enum class Mode(val file: String) { ASK("ask"), AUTO("auto"), OFF("off") }

    const val CHANNEL = "crash-reports"

    /** How many reports the phone keeps; the oldest go first. */
    private const val KEEP = 20

    /** How much of the end of the log is read to find the crash and its tail. */
    private const val LOG_TAIL_BYTES = 512 * 1024

    private const val SESSION = "session.json"
    private const val MODE = "mode"

    fun dir(context: Context): File = File(context.filesDir, "crash-reports").apply { mkdirs() }

    fun mode(context: Context): Mode {
        val text = runCatching { File(dir(context), MODE).readText().trim() }.getOrDefault("")
        return Mode.entries.firstOrNull { it.file == text } ?: Mode.ASK
    }

    fun setMode(context: Context, mode: Mode) {
        File(dir(context), MODE).writeText(mode.file)
    }

    /** True when this build was given a report server; without one, Send is off. */
    val canSend: Boolean
        get() = BuildConfig.REPORT_ENDPOINT.isNotEmpty()

    // ---- the running game -------------------------------------------------

    /** What the watcher needs to know about the game that runs now. */
    data class Session(
        val pid: Int,
        val game: CrashReport.Game,
        val iconPath: String?,
        val startTime: Long,
        val logPath: String,
    )

    fun writeSession(context: Context, session: Session) {
        val json = JSONObject()
            .put("pid", session.pid)
            .put("package", session.game.packageName)
            .put("label", session.game.label)
            .put("version", session.game.version)
            .put("icon", session.iconPath ?: "")
            .put("start", session.startTime)
            .put("log", session.logPath)
        File(dir(context), SESSION).writeText(json.toString())
    }

    fun readSession(context: Context): Session? = runCatching {
        val json = JSONObject(File(dir(context), SESSION).readText())
        Session(
            pid = json.getInt("pid"),
            game = CrashReport.Game(json.getString("package"), json.getString("label"), json.getString("version")),
            iconPath = json.optString("icon").ifEmpty { null },
            startTime = json.getLong("start"),
            logPath = json.getString("log"),
        )
    }.getOrNull()

    fun clearSession(context: Context) {
        File(dir(context), SESSION).delete()
    }

    // ---- making a report --------------------------------------------------

    /**
     * The report for the session's process, which has just died, or null
     * when it did not crash. [exit] is the platform's record of that death.
     */
    fun build(context: Context, session: Session, exit: ApplicationExitInfo?): CrashReport? {
        val time = exit?.timestamp?.takeIf { it > 0 } ?: System.currentTimeMillis()
        return CrashReportBuilder.build(
            id = newId(),
            time = time,
            session = CrashReportBuilder.Session(session.game, session.startTime),
            exit = exit?.let { CrashReportBuilder.Exit(reasonName(it.reason), it.status, it.description.orEmpty()) },
            logLines = logTail(session.logPath),
            app = appBuild(),
            phone = phone(),
        )?.copy(iconPath = session.iconPath)
    }

    /** The platform's exit record of a process of this app, once it exists. */
    fun exitOf(context: Context, pid: Int): ApplicationExitInfo? {
        val manager = context.getSystemService(ActivityManager::class.java) ?: return null
        return runCatching { manager.getHistoricalProcessExitReasons(null, pid, 1).firstOrNull() }.getOrNull()
    }

    /** ApplicationExitInfo's reason as the report names it. */
    fun reasonName(reason: Int): String = when (reason) {
        ApplicationExitInfo.REASON_EXIT_SELF -> "exit-self"
        ApplicationExitInfo.REASON_SIGNALED -> "signaled"
        ApplicationExitInfo.REASON_LOW_MEMORY -> "low-memory"
        ApplicationExitInfo.REASON_CRASH -> "crash"
        ApplicationExitInfo.REASON_CRASH_NATIVE -> "crash-native"
        ApplicationExitInfo.REASON_ANR -> "anr"
        ApplicationExitInfo.REASON_INITIALIZATION_FAILURE -> "initialization-failure"
        ApplicationExitInfo.REASON_PERMISSION_CHANGE -> "permission-change"
        ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE -> "excessive-resource-usage"
        ApplicationExitInfo.REASON_USER_REQUESTED -> "user-requested"
        ApplicationExitInfo.REASON_USER_STOPPED -> "user-stopped"
        ApplicationExitInfo.REASON_DEPENDENCY_DIED -> "dependency-died"
        ApplicationExitInfo.REASON_OTHER -> "other"
        else -> "unknown-$reason"
    }

    /** The last lines of the run's log file; a reader starts at a line break. */
    fun logTail(path: String): List<String> {
        val file = File(path)
        if (path.isEmpty() || !file.isFile) {
            return emptyList()
        }
        return runCatching {
            RandomAccessFile(file, "r").use { input ->
                val start = maxOf(0L, input.length() - LOG_TAIL_BYTES)
                val bytes = ByteArray((input.length() - start).toInt())
                input.seek(start)
                input.readFully(bytes)
                val lines = String(bytes, Charsets.UTF_8).split('\n').map { it.trimEnd('\r') }
                (if (start > 0) lines.drop(1) else lines).dropLastWhile { it.isEmpty() }
            }
        }.getOrDefault(emptyList())
    }

    private fun newId(): String {
        val bytes = ByteArray(4).also { SecureRandom().nextBytes(it) }
        return bytes.joinToString("") { "%02X".format(it) }
    }

    fun appBuild(): CrashReport.AppBuild = CrashReport.AppBuild(
        version = BuildConfig.VERSION_NAME,
        versionCode = BuildConfig.VERSION_CODE,
        commit = BuildConfig.BUILD_ID.ifEmpty { BuildConfig.GIT_COMMIT },
        channel = BuildConfig.CHANNEL,
        buildTag = BuildConfig.BUILD_TAG,
    )

    fun phone(): CrashReport.Phone = CrashReport.Phone(
        maker = Build.MANUFACTURER,
        brand = Build.BRAND,
        model = Build.MODEL,
        android = Build.VERSION.RELEASE,
        sdk = Build.VERSION.SDK_INT,
        pageSize = Os.sysconf(OsConstants._SC_PAGESIZE),
        soc = listOf(Build.SOC_MANUFACTURER, Build.SOC_MODEL)
            .filter { it.isNotEmpty() && it != Build.UNKNOWN }
            .joinToString(" ")
            .ifEmpty { Build.HARDWARE },
    )

    // ---- the reports on the phone -----------------------------------------

    fun save(context: Context, report: CrashReport) {
        val dir = dir(context)
        File(dir, "${report.id}.json").writeText(report.toStored().toString())
        File(dir, "${report.id}.txt").writeText(report.toText())
        // The oldest reports go once there are more than KEEP of them.
        dir.listFiles { file -> file.name.endsWith(".json") && file.name != SESSION }
            ?.sortedByDescending { it.lastModified() }
            ?.drop(KEEP)
            ?.forEach { old ->
                old.delete()
                File(dir, old.name.removeSuffix(".json") + ".txt").delete()
            }
    }

    fun load(context: Context, id: String): CrashReport? = runCatching {
        CrashReport.fromJson(JSONObject(File(dir(context), "$id.json").readText()))
    }.getOrNull()

    /** The plain-text file Share attaches. */
    fun textFile(context: Context, id: String): File = File(dir(context), "$id.txt")

    // ---- telling the user -------------------------------------------------

    fun ensureChannel(context: Context) {
        val manager = context.getSystemService(NotificationManager::class.java) ?: return
        manager.createNotificationChannel(
            NotificationChannel(CHANNEL, context.getString(R.string.crash_channel_name), NotificationManager.IMPORTANCE_DEFAULT),
        )
    }

    /**
     * "<Game> stopped", or "Report #… sent" after an automatic send; a tap
     * opens the review (or the sent) screen. Without the notification
     * permission the report is still kept; the post is just not shown.
     */
    fun notify(context: Context, report: CrashReport) {
        ensureChannel(context)
        val manager = context.getSystemService(NotificationManager::class.java) ?: return
        val open = PendingIntent.getActivity(
            context,
            report.id.hashCode(),
            CrashReportActivity.intent(context, report.id),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val sent = report.sent != null
        val notification = android.app.Notification.Builder(context, CHANNEL)
            .setSmallIcon(R.drawable.ic_notification_mark)
            .setContentTitle(context.getString(R.string.crash_notification_title, report.game.label))
            .setContentText(
                if (sent) {
                    context.getString(R.string.crash_notification_sent, report.id)
                } else {
                    context.getString(R.string.crash_notification_text)
                },
            )
            .setContentIntent(open)
            .setAutoCancel(true)
            .setCategory(android.app.Notification.CATEGORY_ERROR)
            .build()
        runCatching { manager.notify(report.id.hashCode(), notification) }
    }

    fun cancelNotification(context: Context, id: String) {
        context.getSystemService(NotificationManager::class.java)?.cancel(id.hashCode())
    }

    // ---- sending ----------------------------------------------------------

    /**
     * POSTs the report to the build's report server; on success the stored
     * report records the answer (how many others reported the same crash, a
     * matching known issue) and is returned. Blocking: call it off the main
     * thread.
     */
    fun send(context: Context, report: CrashReport): Result<CrashReport> = runCatching {
        check(canSend) { "no report server in this build" }
        val connection = URL(BuildConfig.REPORT_ENDPOINT).openConnection() as HttpURLConnection
        try {
            connection.requestMethod = "POST"
            connection.connectTimeout = 15_000
            connection.readTimeout = 20_000
            connection.doOutput = true
            connection.setRequestProperty("Content-Type", "application/json")
            connection.setRequestProperty("Accept", "application/json")
            if (BuildConfig.REPORT_KEY.isNotEmpty()) {
                // Supabase takes the public (anon) key both ways.
                connection.setRequestProperty("apikey", BuildConfig.REPORT_KEY)
                connection.setRequestProperty("Authorization", "Bearer ${BuildConfig.REPORT_KEY}")
            }
            connection.outputStream.use { it.write(report.toJson().toString().toByteArray(Charsets.UTF_8)) }
            val code = connection.responseCode
            check(code in 200..299) { "server answered $code" }
            val body = runCatching { connection.inputStream.use { it.readBytes().toString(Charsets.UTF_8) } }
                .getOrDefault("")
            val sent = report.copy(sent = answerOf(body))
            save(context, sent)
            sent
        } finally {
            connection.disconnect()
        }
    }

    /**
     * The server's optional answer: {"others": n, "known_issue": {number,
     * title, url, status}}, or a one-element array of it (PostgREST's
     * return=representation). Anything else is a plain "accepted".
     */
    fun answerOf(body: String, now: Long = System.currentTimeMillis()): CrashReport.Sent {
        val json = runCatching {
            val text = body.trim()
            when {
                text.startsWith("[") -> JSONArray(text).optJSONObject(0)
                text.startsWith("{") -> JSONObject(text)
                else -> null
            }
        }.getOrNull()
        val others = json?.takeIf { it.has("others") && !it.isNull("others") }?.optInt("others")
        val known = json?.optJSONObject("known_issue")?.let(CrashReport::issueOf)
        return CrashReport.Sent(now, others, known)
    }
}
