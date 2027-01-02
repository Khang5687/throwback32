// Throwback32 file, GPL-3.0-or-later; see LICENSE.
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

    private const val SESSION_PREFIX = "session-"
    private const val RECORD_PREFIX = "record-"
    private const val MODE = "mode"
    private const val PENDING = "pending"

    fun dir(context: Context): File = File(context.filesDir, "crash-reports").apply { mkdirs() }

    /** The user's choice; "send automatically" reads as "ask" in a build with no report server. */
    fun mode(context: Context): Mode {
        val text = runCatching { File(dir(context), MODE).readText().trim() }.getOrDefault("")
        val mode = Mode.entries.firstOrNull { it.file == text } ?: Mode.ASK
        return if (mode == Mode.AUTO && !canSend) Mode.ASK else mode
    }

    fun setMode(context: Context, mode: Mode) {
        File(dir(context), MODE).writeText(mode.file)
    }

    /** True when this build was given a report server and its key; without them, Send is off. */
    val canSend: Boolean
        get() = BuildConfig.REPORT_ENDPOINT.isNotEmpty() && BuildConfig.REPORT_KEY.isNotEmpty()

    // ---- the running game -------------------------------------------------

    /** The [Session.key] of the shell's own process, where a game's activities run. */
    const val MAIN = "main"

    /**
     * What the watcher needs to know about one process of the game that runs
     * now: the shell's ([MAIN]) or a slot that runs one of its services
     * ("slot3"; [process] is then the game's own name for that process).
     */
    data class Session(
        val key: String,
        val pid: Int,
        val game: CrashReport.Game,
        val iconPath: String?,
        val startTime: Long,
        val logPath: String,
        val process: String = "",
    ) {
        /** Names the session's files: a new launch never writes over the ones of a run that just crashed. */
        val id: String get() = "$key-$pid"
    }

    private fun sessionFile(context: Context, id: String) = File(dir(context), "$SESSION_PREFIX$id.json")

    /** Where the session's process writes its own native crash ([CrashRecord]). */
    fun recordFile(context: Context, id: String) = File(dir(context), "$RECORD_PREFIX$id.crash")

    fun writeSession(context: Context, session: Session) {
        val json = JSONObject()
            .put("key", session.key)
            .put("pid", session.pid)
            .put("package", session.game.packageName)
            .put("label", session.game.label)
            .put("version", session.game.version)
            .put("icon", session.iconPath ?: "")
            .put("start", session.startTime)
            .put("log", session.logPath)
            .put("process", session.process)
        sessionFile(context, session.id).writeText(json.toString())
    }

    fun readSession(context: Context, id: String): Session? = sessionOf(sessionFile(context, id))

    /** Every session that has not ended: the processes that run now, and any whose death nobody saw. */
    fun sessions(context: Context): List<Session> =
        dir(context).listFiles { file -> file.name.startsWith(SESSION_PREFIX) }.orEmpty().mapNotNull(::sessionOf)

    private fun sessionOf(file: File): Session? = runCatching {
        val json = JSONObject(file.readText())
        Session(
            key = json.getString("key"),
            pid = json.getInt("pid"),
            game = CrashReport.Game(json.getString("package"), json.getString("label"), json.getString("version")),
            iconPath = json.optString("icon").ifEmpty { null },
            startTime = json.getLong("start"),
            logPath = json.getString("log"),
            process = json.optString("process"),
        )
    }.getOrNull()

    fun clearSession(context: Context, id: String) {
        sessionFile(context, id).delete()
        recordFile(context, id).delete()
    }

    /**
     * Whether the session's process is gone. The platform keeps an exit record
     * of it even when another process got its pid since.
     */
    fun ended(context: Context, session: Session): Boolean =
        !File("/proc/${session.pid}").exists() || exitOf(context, session) != null

    // ---- a report the user could not be told about -----------------------

    /**
     * Notifications were off when the watcher kept report [id], so the user
     * never saw it; the shell asks for the permission the next time it is
     * on screen ([takePending]). Only the newest such report is remembered.
     */
    fun markPending(context: Context, id: String) {
        File(dir(context), PENDING).writeText(id)
    }

    /** The report [markPending] remembered, forgotten as it is read. */
    fun takePending(context: Context): String? {
        val file = File(dir(context), PENDING)
        val id = runCatching { file.readText().trim() }.getOrNull()?.ifEmpty { null }
        file.delete()
        return id
    }

    fun hasPending(context: Context): Boolean = File(dir(context), PENDING).isFile

    fun notificationsAllowed(context: Context): Boolean =
        context.getSystemService(NotificationManager::class.java)?.areNotificationsEnabled() == true

    // ---- making a report --------------------------------------------------

    /**
     * The report for the session's process, which has died, or null when it
     * did not crash. [exit] is the platform's record of that death.
     */
    fun build(context: Context, session: Session, exit: ApplicationExitInfo?): CrashReport? {
        val record = runCatching { CrashRecord.parse(recordFile(context, session.id).readText()) }.getOrNull()
        val time = exit?.timestamp?.takeIf { it > 0 } ?: record?.time?.takeIf { it > 0 } ?: System.currentTimeMillis()
        return CrashReportBuilder.build(
            id = newId(),
            time = time,
            session = CrashReportBuilder.Session(session.game, session.startTime, session.process),
            exit = exit?.let {
                CrashReportBuilder.Exit(
                    reasonName(it.reason),
                    it.status,
                    it.description.orEmpty(),
                    onScreen = it.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE,
                    memoryKb = it.rss,
                    mainThread = mainThread(it),
                )
            },
            logLines = logTail(logOf(session.logPath, session.pid)),
            app = appBuild(),
            phone = phone(),
            record = record,
        )?.copy(iconPath = session.iconPath)
    }

    /** Where the main thread stood when Android called the process "not responding"; empty for another end. */
    private fun mainThread(exit: ApplicationExitInfo): List<String> {
        // A native crash has a trace too, which is a protobuf.
        if (exit.reason != ApplicationExitInfo.REASON_ANR) {
            return emptyList()
        }
        return runCatching { exit.traceInputStream?.bufferedReader()?.useLines(CrashReportBuilder::mainThread) }
            .getOrNull().orEmpty()
    }

    /**
     * A new report reaches the user: kept, sent first when the user chose
     * "send automatically", then announced. Blocking (the send): off the
     * main thread. The caller has already checked that the mode is not OFF.
     */
    fun deliver(context: Context, report: CrashReport) {
        save(context, report)
        val shown = if (mode(context) == Mode.AUTO) send(context, report).getOrElse { report } else report
        // Without notifications the user would never hear of the report;
        // the shell asks for them the next time it is on screen.
        if (!notificationsAllowed(context)) {
            markPending(context, report.id)
        }
        notify(context, shown)
    }

    /** The platform's exit record of the session's process, once it exists; one from before is another process's. */
    fun exitOf(context: Context, session: Session): ApplicationExitInfo? {
        val manager = context.getSystemService(ActivityManager::class.java) ?: return null
        return runCatching { manager.getHistoricalProcessExitReasons(null, session.pid, 1).firstOrNull() }.getOrNull()
            ?.takeIf { it.timestamp >= session.startTime }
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

    private val LOG_OWNER = Regex("""^=+ armbat \S+ pid=(\d+) """)

    /** The log files that are there, newest first: [path], then the ones it was moved to (log.cpp). */
    fun logFiles(path: String): List<File> {
        val stem = path.removeSuffix(".log")
        return (listOf(path) + (1..4).map { "$stem.$it.log" }).map(::File).filter { it.isFile }
    }

    /** The process a log file names on its first line; null when it continues the next older file. */
    fun logOwner(file: File): String? =
        runCatching { file.bufferedReader().use { it.readLine() } }.getOrNull()?.let { LOG_OWNER.find(it)?.groupValues?.get(1) }

    /**
     * The newest log file process [pid] wrote to. A launch since then has moved
     * its log from <stem>.log to <stem>.1.log and so on (log.cpp), and a file
     * says on its first line whose it is; one that continues a full file does
     * not, and belongs to the run of the next older file that does (to the one
     * looked for when that file is gone).
     */
    fun logOf(path: String, pid: Int): String {
        val files = logFiles(path)
        val owners = files.map(::logOwner)
        return files.filterIndexed { index, _ ->
            owners.drop(index).firstNotNullOfOrNull { it }.let { it == null || it == pid.toString() }
        }.firstOrNull()?.path.orEmpty()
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

    fun newId(): String {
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
        dir.listFiles { file -> file.name.endsWith(".json") && !file.name.startsWith(SESSION_PREFIX) }
            // The new one first: a clock set back makes it look older than the rest.
            ?.sortedWith(compareByDescending<File> { it.name == "${report.id}.json" }.thenByDescending { it.lastModified() })
            ?.drop(KEEP)
            ?.forEach { old ->
                old.delete()
                File(dir, old.name.removeSuffix(".json") + ".txt").delete()
            }
    }

    fun load(context: Context, id: String): CrashReport? = runCatching {
        CrashReport.fromJson(JSONObject(File(dir(context), "$id.json").readText()))
    }.getOrNull()

    /** Every report the phone keeps, newest first. */
    fun all(context: Context): List<CrashReport> =
        dir(context).listFiles { file -> file.name.endsWith(".json") && !file.name.startsWith(SESSION_PREFIX) }
            .orEmpty()
            .mapNotNull { file -> runCatching { CrashReport.fromJson(JSONObject(file.readText())) }.getOrNull() }
            .sortedByDescending { it.time }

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
            .setContentTitle(
                context.getString(
                    if (report.crash.inService) R.string.crash_notification_title_service else R.string.crash_notification_title,
                    report.game.label,
                ),
            )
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
     *
     * The server is the crash_reports table of the project's Supabase
     * (supabase/migrations): the publishable key may only insert, so the
     * request asks for no row back (return=minimal) and a 201 with an empty
     * body is a plain "accepted".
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
            connection.setRequestProperty("Prefer", "return=minimal")
            for ((name, value) in keyHeaders(BuildConfig.REPORT_KEY)) {
                connection.setRequestProperty(name, value)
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

    /**
     * How the key travels. A publishable key (sb_publishable_...) is not a
     * JWT and goes in apikey alone, as Supabase asks; a legacy anon key is a
     * JWT and goes in Authorization as well.
     */
    fun keyHeaders(key: String): List<Pair<String, String>> =
        if (key.startsWith("sb_")) listOf("apikey" to key) else listOf("apikey" to key, "Authorization" to "Bearer $key")
}
