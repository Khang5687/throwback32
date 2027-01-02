// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.json.JSONArray
import org.json.JSONObject
import java.net.URLEncoder
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** What ended the game, as the report names it. */
enum class CrashKind(val wire: String, val label: String) {
    JAVA("java-exception", "Java exception"),
    NATIVE("native-crash", "Native crash"),
    ABORT("abort", "Abort"),
    ANR("not-responding", "Not responding"),
    MEMORY("low-memory", "Closed for memory"),
    ;

    companion object {
        fun of(wire: String): CrashKind = entries.firstOrNull { it.wire == wire } ?: NATIVE
    }
}

/**
 * The words [CrashReport.contents] writes around a report's values. What is
 * sent, shared or filed as a GitHub issue uses [English]; only the review
 * screen passes the player's own.
 */
interface CrashWords {
    fun pageSize(bytes: Long): String
    fun kind(kind: CrashKind): String
    fun signal(number: Int): String
    fun platform(reason: String): String
    fun serviceProcess(name: String): String
    fun playedFor(stamp: String, minutes: Long): String
    fun frames(count: Int, registers: Boolean): String
    fun log(count: Int): String
    val none: String

    object English : CrashWords {
        override fun pageSize(bytes: Long) = "$bytes-byte pages"
        override fun kind(kind: CrashKind) = kind.label
        override fun signal(number: Int) = "signal $number"
        override fun platform(reason: String) = "platform: $reason"
        override fun serviceProcess(name: String) = "service process $name"
        override fun playedFor(stamp: String, minutes: Long) = "$stamp · after $minutes min of play"
        private fun lines(count: Int) = if (count == 1) "1 line" else "$count lines"
        override fun frames(count: Int, registers: Boolean) = lines(count) + if (registers) ", with CPU registers" else ""
        override fun log(count: Int) = "Last ${lines(count)}"
        override val none = "None"
    }
}

/** A GitHub issue the server matched a report to. */
data class KnownIssue(val number: Int, val title: String, val url: String, val status: String)

/**
 * One crash report: what the phone keeps in its files and what Send, Share and
 * the GitHub issue carry. Every field is shown in the review screen's "What is
 * in this report" list ([contents]), and [toJson] writes those same sections
 * and nothing else, so the list cannot drift from what leaves the phone.
 *
 * Only facts about the game, this build and the phone model are in it, and
 * the log lines and frames have been through [CrashRedaction]: no account
 * names, e-mail addresses, phone numbers or paths into the user's own files.
 */
data class CrashReport(
    val id: String,
    /** Wall-clock time of the crash, epoch milliseconds. */
    val time: Long,
    /** How long the game ran before it ended, in milliseconds; 0 when unknown. */
    val playMillis: Long,
    val game: Game,
    val app: AppBuild,
    val phone: Phone,
    val crash: Crash,
    /**
     * Where the guest was: for a native crash with a [CrashRecord], its
     * [CrashRecord.summary] and then `#00 lib+offset`. For a game that did not
     * respond, the main thread's stack as Android wrote it down.
     */
    val frames: List<String>,
    val log: List<String>,
    /** "What were you doing?", as the user typed it (redacted on the way in). */
    val note: String = "",
    /** Set once the server took the report. */
    val sent: Sent? = null,
    /** The game's icon as the library extracted it; for the review screen only. */
    val iconPath: String? = null,
) {
    data class Game(val packageName: String, val label: String, val version: String)

    data class AppBuild(
        val version: String,
        val versionCode: Int,
        val commit: String,
        val channel: String,
        val buildTag: String,
    )

    data class Phone(
        val maker: String,
        val brand: String,
        val model: String,
        val android: String,
        val sdk: Int,
        val pageSize: Long,
        val soc: String,
    )

    data class Crash(
        val kind: CrashKind,
        /** The fatal signal for a native crash or an abort, else null. */
        val signal: Int?,
        /** Where it died: a guest library and offset, or the exception and its top frame. */
        val point: String,
        /** The platform's own word for how the process ended (ApplicationExitInfo). */
        val exitReason: String,
        /**
         * The game's own name for the process that died when it was one of
         * its service processes (run in a slot); empty for the process its
         * activities run in.
         */
        val process: String = "",
    ) {
        /** True when a service process died and the game itself may still run. */
        val inService: Boolean get() = process.isNotEmpty()
    }

    data class Sent(val time: Long, val others: Int?, val known: KnownIssue?)

    /** One line of "What is in this report": [section] is the JSON key that carries it. */
    data class Item(val key: String, val section: String, val label: String, val value: String)

    /** Everything the report carries, in the order the review screen lists it. */
    fun contents(words: CrashWords = CrashWords.English): List<Item> = listOf(
        Item("game", "game", "Game", "${game.label} ${game.version} · ${game.packageName}"),
        Item(
            "app",
            "app",
            "Throwback32",
            listOf("${app.version} (${app.versionCode})", app.commit, app.channel, app.buildTag)
                .filter { it.isNotEmpty() }
                .joinToString(" · "),
        ),
        Item("phone", "phone", "Phone", "${phone.brand} ${phone.model} · ${phone.maker} · ${phone.soc} · ${words.pageSize(phone.pageSize)}"),
        Item("android", "phone", "Android", "${phone.android} (API ${phone.sdk})"),
        Item(
            "crash",
            "crash",
            "Crash",
            listOfNotNull(
                words.kind(crash.kind),
                crash.signal?.let(words::signal),
                words.platform(crash.exitReason),
                crash.process.ifEmpty { null }?.let(words::serviceProcess),
            )
                .joinToString(" · "),
        ),
        Item("point", "crash", "Crash point", crash.point),
        Item("when", "crash", "When", whenText(words)),
        Item("frames", "frames", "Guest frames", words.frames(frames.size, frames.any { it.startsWith("r0 ") })),
        Item("log", "log", "Throwback32 log", words.log(log.size)),
        Item("note", "note", "Your note", note.ifEmpty { words.none }),
    )

    private fun whenText(words: CrashWords): String {
        val stamp = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(Date(time))
        return if (playMillis > 0) words.playedFor(stamp, playMinutes()) else stamp
    }

    /** Whole minutes of play, at least 1 once the game ran at all. */
    fun playMinutes(): Long = if (playMillis <= 0) 0 else maxOf(1, playMillis / 60_000)

    /** The report as the server takes it; [sent] is the phone's own bookkeeping and stays local. */
    fun toJson(): JSONObject = JSONObject()
        .put("schema", SCHEMA)
        .put("id", id)
        .put("game", JSONObject().put("package", game.packageName).put("label", game.label).put("version", game.version))
        .put(
            "app",
            JSONObject()
                .put("version", app.version)
                .put("version_code", app.versionCode)
                .put("commit", app.commit)
                .put("channel", app.channel)
                .put("build_tag", app.buildTag),
        )
        .put(
            "phone",
            JSONObject()
                .put("maker", phone.maker)
                .put("brand", phone.brand)
                .put("model", phone.model)
                .put("android", phone.android)
                .put("sdk", phone.sdk)
                .put("page_size", phone.pageSize)
                .put("soc", phone.soc),
        )
        .put(
            "crash",
            JSONObject()
                .put("kind", crash.kind.wire)
                .put("signal", crash.signal ?: JSONObject.NULL)
                .put("point", crash.point)
                .put("exit_reason", crash.exitReason)
                .put("time", time)
                // A start that crashed at once counts as a second: 0 is "unknown".
                .put("play_seconds", if (playMillis in 1..999) 1 else playMillis / 1000)
                // Only a service process is named; absent means the game's own.
                .apply { if (crash.inService) put("process", crash.process) },
        )
        .put("frames", JSONArray(frames))
        .put("log", JSONArray(log))
        // Redaction can make a note longer than it was typed.
        .put("note", note.take(NOTE_MAX))

    /**
     * The file the phone keeps: [toJson] plus its own bookkeeping, which never
     * leaves the phone (whether and when it was sent, where the icon is).
     */
    fun toStored(): JSONObject = toJson().also { json ->
        sent?.let { sent ->
            json.put(
                "sent",
                JSONObject()
                    .put("time", sent.time)
                    .put("others", sent.others ?: JSONObject.NULL)
                    .put("known_issue", sent.known?.let(::issueJson) ?: JSONObject.NULL),
            )
        }
        iconPath?.let { json.put("icon", it) }
    }

    /** The plain-text file Share attaches: the summary, the frames and every log line. */
    fun toText(): String = buildString {
        append("Throwback32 crash report #").append(id).append('\n')
        for (item in contents()) {
            append(item.label).append(": ").append(item.value).append('\n')
        }
        if (note.isNotEmpty()) {
            append("\nWhat I was doing:\n").append(note).append('\n')
        }
        append("\nGuest frames:\n")
        frames.forEach { append(it).append('\n') }
        append("\nThrowback32 log (last ").append(log.size).append(" lines):\n")
        log.forEach { append(it).append('\n') }
    }

    companion object {
        const val SCHEMA = 1

        /** The server refuses a longer note (supabase/migrations). */
        const val NOTE_MAX = 500

        fun fromJson(json: JSONObject): CrashReport {
            val game = json.getJSONObject("game")
            val app = json.getJSONObject("app")
            val phone = json.getJSONObject("phone")
            val crash = json.getJSONObject("crash")
            val sent = json.optJSONObject("sent")
            return CrashReport(
                id = json.getString("id"),
                time = crash.getLong("time"),
                playMillis = crash.optLong("play_seconds") * 1000,
                game = Game(game.getString("package"), game.getString("label"), game.getString("version")),
                app = AppBuild(
                    app.getString("version"),
                    app.getInt("version_code"),
                    app.getString("commit"),
                    app.getString("channel"),
                    app.optString("build_tag"),
                ),
                phone = Phone(
                    phone.getString("maker"),
                    phone.optString("brand"),
                    phone.getString("model"),
                    phone.getString("android"),
                    phone.getInt("sdk"),
                    phone.getLong("page_size"),
                    phone.getString("soc"),
                ),
                crash = Crash(
                    CrashKind.of(crash.getString("kind")),
                    if (crash.isNull("signal")) null else crash.getInt("signal"),
                    crash.getString("point"),
                    crash.getString("exit_reason"),
                    crash.optString("process"),
                ),
                frames = json.getJSONArray("frames").strings(),
                log = json.getJSONArray("log").strings(),
                note = json.optString("note"),
                sent = sent?.let {
                    Sent(
                        it.getLong("time"),
                        if (it.isNull("others")) null else it.getInt("others"),
                        it.optJSONObject("known_issue")?.let(::issueOf),
                    )
                },
                iconPath = json.optString("icon").ifEmpty { null },
            )
        }

        /** A known issue as the server sends it: {number, title, url, status}. */
        fun issueOf(json: JSONObject): KnownIssue? {
            val url = json.optString("url")
            if (!url.startsWith("https://github.com/")) {
                return null
            }
            return KnownIssue(json.optInt("number"), json.optString("title"), url, json.optString("status"))
        }

        private fun issueJson(issue: KnownIssue): JSONObject = JSONObject()
            .put("number", issue.number)
            .put("title", issue.title)
            .put("url", issue.url)
            .put("status", issue.status)

        private fun JSONArray.strings(): List<String> = (0 until length()).map { getString(it) }
    }
}

/**
 * What a report must not carry, taken out of every log line, frame and note
 * before the report is written. The log is the container's own, so it names
 * guest paths and calls; what a game or a user typed can still reach it:
 * account names, e-mail addresses, phone numbers, and paths into the user's
 * photos, downloads and other media.
 */
object CrashRedaction {
    private val EMAIL = Regex("""(?<![\p{L}\p{N}._%+-])[\p{L}\p{N}._%+-]+(?:@|%40)[\p{L}\p{N}.-]+\.\p{L}{2,}""")

    // Account {name=..., type=...} as Account.toString() prints it.
    private val ACCOUNT = Regex("""Account \{name=.*?(?=, type=|$)""")

    // key=value, key: value and "key": value (also inside a JSON string) for
    // the names an account or a user goes by, and for what signs one in.
    private val NAMED = Regex(
        """(?i)\b(account_?name|authAccount|account|user_?name|user|login|e-?mail|phone_?number|msisdn|\w*token|password)""" +
            """(\\?["']?\s*[=:]\s*)(\\".*?\\"|"(?:\\.|[^"\\])*"|'[^']*'|[^\s,;}\])&]+)""",
    )
    private val BEARER = Regex("""(?i)\b(Bearer)\s+[\w.~+/=-]{8,}""")

    // An international number (+ and 7..15 digits with separators), a
    // North American one written 555-123-4567, and tel: URIs. Timestamps,
    // pids and hex addresses do not fit either shape.
    private val PHONE_INTL = Regex("""(?<![\w.+/-])\+\d[\d\s().-]{5,17}\d(?!\w|\.\d)""")
    private val PHONE_NANP = Regex("""(?<![\w./-]|\d:)\(?\d{3}\)?[\s.-]\d{3}[\s.-]\d{4}(?!\w|[.:-]\d)""")
    private val TEL = Regex("""tel:(?:\+?[\d\s().-]*\d|[^\s"']+)""")

    // An IMEI-shaped number.
    private val IMEI = Regex("""(?<![\w.])\d{15}(?!\w|\.\d)""")

    private val MAC = Regex("""(?<!\w|\b[0-9A-Fa-f]{2}:)(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}(?!\w|:\w)""")

    // The roots of the user's shared storage, the SD card and its FUSE views.
    private const val ROOT =
        """(/storage/emulated/\d+|/storage/self/primary|/sdcard|/mnt/sdcard|(?:/storage|/mnt/media_rw)/[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}|/data/media/\d+|/mnt/user/\d+/[^/\s]+)"""

    // A name with spaces goes on to its next '/' or its extension; between
    // quotes it ends where they do.
    private val STORAGE = Regex(
        ROOT + """(/[^\s'",;)\]}]*(?:(?<!\.[A-Za-z0-9]{2,4})(?: +[^\s/'",;:\]}=]+){1,6}?(?:/[^\s'",;)\]}]*|\.[A-Za-z][A-Za-z0-9]{1,4}(?!\w)))*)?""",
    )
    private val STORAGE_QUOTED = Regex("""(["'])((?:file://)?)$ROOT(/(?:(?!\1).)*)\1""")

    // A content URI's path names the user's own file (a photo, a document).
    private val CONTENT = Regex("""content://([^/\s'"]+)/[^\s'",;)\]}]+""")

    /**
     * Raw guest memory around a fatal signal (`signal stack +000: ...`, a host
     * crash's `guest stack +0x20: ...`, a fault's `fault words:` and `fault
     * data:`): words that can hold anything the game had in memory, so the
     * report leaves them out entirely.
     */
    private val RAW_MEMORY = Regex("""\b(?:(?:signal|guest) stack \+(?:0x)?[0-9a-f]+:|fault (?:words|data): )""")

    fun line(text: String): String {
        var out = text
        out = ACCOUNT.replace(out, "Account {name=<redacted>")
        out = EMAIL.replace(out, "<email>")
        // Before the names: a number has spaces, which end a value.
        out = TEL.replace(out, "tel:<phone>")
        out = PHONE_INTL.replace(out, "<phone>")
        out = PHONE_NANP.replace(out, "<phone>")
        out = BEARER.replace(out) { it.groupValues[1] + " <redacted>" }
        out = NAMED.replace(out) { it.groupValues[1] + it.groupValues[2] + "<redacted>" }
        out = IMEI.replace(out, "<number>")
        out = MAC.replace(out, "<mac>")
        out = STORAGE_QUOTED.replace(out) { match ->
            val (quote, scheme, root, rest) = match.destructured
            quote + scheme + storagePath(root, rest) + quote
        }
        out = STORAGE.replace(out) { match -> storagePath(match.groupValues[1], match.groupValues[2]) }
        out = CONTENT.replace(out) { "content://${it.groupValues[1]}/<redacted>" }
        return out
    }

    /** The lines a report may carry: raw memory dropped, the rest redacted. */
    fun lines(lines: List<String>): List<String> = lines.filterNot { RAW_MEMORY.containsMatchIn(it) }
        // A file cut off by a power loss ends in zero bytes, which PostgreSQL's jsonb refuses.
        .map { line(it.replace("\u0000", "")) }

    /**
     * A shared-storage path keeps its root and, inside Android/ (an app's own
     * data and expansion files) or the container's armbat tree, the rest; any
     * other folder is the user's own (DCIM, Download, Documents, ...).
     */
    private fun storagePath(root: String, rest: String): String {
        if (rest.isEmpty() || rest == "/") {
            return root + rest
        }
        val top = rest.removePrefix("/").substringBefore('/')
        return if (top == "Android" || top == "armbat" || top.startsWith("armbat-")) {
            root + rest
        } else {
            "$root/<media>"
        }
    }
}

/**
 * Turns how the game's process ended into a report, or into nothing when it
 * did not crash: a native crash leaves a [CrashRecord]; the container's log
 * says what else happened (it writes a line for every fatal guest signal, JNI
 * FatalError and uncaught exception), and the platform's exit record covers
 * what neither can see: a "not responding" kill, a kill for memory, and a crash
 * in the container itself before anything was logged.
 */
object CrashReportBuilder {
    /** How many log lines a report keeps, from the end of the run. */
    const val LOG_LINES = 500

    /**
     * How many bytes those lines may take in the report's JSON. The server
     * refuses a report over 64 KiB (supabase/migrations), and 500 lines of a
     * real run come to 64-69 KB alone; this leaves room for the rest (frames,
     * a 500-character note).
     */
    const val LOG_BYTES = 40_000

    /** How many bytes the frames may take: a stack line can be as long as a log line. */
    private const val FRAME_BYTES = 16_000

    /** How many frames a Java crash keeps. */
    private const val JAVA_FRAMES = 40

    /** How many lines of the main thread's stack a "not responding" report keeps. */
    private const val ANR_LINES = 60

    /** The head of the main thread in ART's list of threads; a game can name another one "main". */
    private val MAIN_THREAD = Regex("""^"main" .*\btid=1\b""")

    /** The platform's exit record, reduced to what the report uses. */
    data class Exit(
        val reason: String,
        val status: Int,
        val description: String,
        /** Whether the process was on screen: a game in the background is closed for memory every day. */
        val onScreen: Boolean = false,
        /** The memory it held at the platform's last look, in KB; 0 when unknown. */
        val memoryKb: Long = 0,
        /** The main thread's stack of a "not responding" end ([mainThread]). */
        val mainThread: List<String> = emptyList(),
    )

    data class Session(
        val game: CrashReport.Game,
        val startTime: Long,
        /** The game's name for the service process this was (see [CrashReport.Crash.process]); empty for its main one. */
        val process: String = "",
    )

    // logcat trims the line, so an empty frame list ends in ", frames:". The
    // root module (0.2.1) also ends a guest crash with abort() and this text as
    // the abort message, which its tombstone quotes: "Abort message: '...'".
    // The symbol after an address is a demangled C++ name, so it can hold
    // spaces, commas and parentheses of its own: "(Shape::draw(int, char)+0x4)".
    private val NATIVE = Regex(
        """guest killed by signal (\d{1,3}) \(([^,)]*)[^)]*\) on tid \d+, sender (?:tid|timer) \d+(?: \(kill\))?, pc (.+?)(?:, frames:\s*(.*?))?'?\s*$""",
    )
    private val JNI_FATAL = Regex("""jni: FatalError called by the guest at (0x[0-9a-fA-F]+): (.*)$""")
    private val UNCAUGHT = Regex("""uncaught in (.+)$""")

    /** The time a log line starts with, in the container's log and in logcat's. */
    private val TIME = Regex("""^[\d-]+ [\d:.]+ """)

    // The root module's reports carry the process's logcat (threadtime) instead
    // of the container's log: ART's uncaught-exception record and bionic's
    // line for a fatal signal in 64-bit code (the guest's own signals are the
    // runtime's NATIVE line above, in either log), and for a native crash the
    // head of its tombstone, each line marked TOMBSTONE (RootCrashes).
    private val FATAL_EXCEPTION = Regex("""AndroidRuntime\s*: FATAL EXCEPTION: """)
    private val FATAL_SIGNAL = Regex("""Fatal signal (\d{1,3}) \(([A-Z0-9]+)\)(.*)$""")
    private val BACKTRACE = Regex("""^${RootCrashes.TOMBSTONE}\s*#\d+ pc (.*?)(?:\s*\(BuildId: [0-9a-f]+\))?\s*$""")

    /** How many frames of a tombstone's backtrace a report keeps. */
    private const val NATIVE_FRAMES = 40

    /** The signals of a crash, for an exit that only the platform saw. */
    private val FATAL_SIGNALS = setOf(4, 5, 6, 7, 8, 11, 16, 31)

    /** SIGKILL and SIGTERM: a game that ends itself with one did not crash. */
    private val CLOSING_SIGNALS = setOf(9, 15)

    /**
     * The report for a process that ended, or null when it did not crash
     * (a normal close, a swipe from recents, a low-memory kill in the
     * background). [record] is what the process wrote of a native crash.
     */
    fun build(
        id: String,
        time: Long,
        session: Session,
        exit: Exit?,
        logLines: List<String>,
        app: CrashReport.AppBuild,
        phone: CrashReport.Phone,
        record: CrashRecord? = null,
    ): CrashReport? {
        val logged = fromLog(logLines)
        val crash = record?.let { fromRecord(it, logged, logLines) } ?: logged ?: fromExit(exit) ?: return null
        return CrashReport(
            id = id,
            time = time,
            playMillis = if (session.startTime in 1..time) time - session.startTime else 0,
            game = session.game,
            app = app,
            phone = phone,
            crash = crash.first.copy(exitReason = exit?.reason ?: "unknown", process = session.process),
            // The innermost frames say the most.
            frames = tail(CrashRedaction.lines(crash.second).reversed(), FRAME_BYTES).reversed(),
            log = log(allLines(logLines, record)),
        )
    }

    /**
     * The main thread's block in the trace Android keeps of a "not responding"
     * process (ART's answer to SIGQUIT): its head, its state and its stack,
     * innermost first, up to the empty line that ends it.
     */
    fun mainThread(trace: Sequence<String>): List<String> =
        trace.dropWhile { !MAIN_THREAD.containsMatchIn(it) }.takeWhile { it.isNotBlank() }.take(ANR_LINES).toList()

    /** What may leave the phone of a run's log: redacted, then cut ([cutLog]). */
    fun log(lines: List<String>): List<String> = cutLog(CrashRedaction.lines(lines))

    /** The newest of these redacted lines: [LOG_LINES] at most, in [LOG_BYTES]. */
    fun cutLog(lines: List<String>): List<String> = tail(lines.takeLast(LOG_LINES), LOG_BYTES)

    /**
     * The log file's lines and the newest ones only the record has: the thread
     * that writes the file dies with the process, usually with lines to go.
     */
    private fun allLines(file: List<String>, record: CrashRecord?): List<String> {
        val newest = record?.log.orEmpty()
        val written = file.toHashSet()
        return file + newest.drop(newest.indexOfLast { it in written } + 1)
    }

    /**
     * A native crash as the process recorded it. The record names a frame by
     * library and offset only; the log line of the same crash, when it was
     * still written, has the symbols.
     */
    private fun fromRecord(
        record: CrashRecord,
        logged: Pair<CrashReport.Crash, List<String>>?,
        logLines: List<String>,
    ): Pair<CrashReport.Crash, List<String>> {
        val symbols = logLines.lastOrNull { NATIVE.containsMatchIn(it) }?.let(NATIVE::find)
            ?.let { frames(it.groupValues[3]) + frames(it.groupValues[4]) }.orEmpty()
            .filter { " (" in it }.associateBy { it.substringBefore(" (") }
        val frames = record.frames.map { symbols[it] ?: it }
        // Every abort ends in libc: the code that gave up is above it.
        val guest = frames.firstOrNull { record.cause != 6 || !it.startsWith("libc.so+") } ?: frames.firstOrNull()
        val point = when {
            !record.host -> guest ?: "unknown"
            // JNI FatalError: the log has the guest's own message.
            record.signal == 6 && logged?.first?.kind == CrashKind.ABORT -> logged.first.point
            record.hostPc.startsWith("lib") -> record.hostPc
            else -> "outside the guest's code" + guest?.let { ", last at $it" }.orEmpty()
        }
        val kind = if (record.cause == 6) CrashKind.ABORT else CrashKind.NATIVE
        return CrashReport.Crash(kind, record.cause, CrashRedaction.line(point).take(300), "") to
            record.summary() + frames.mapIndexed { index, frame -> "#%02d %s".format(Locale.US, index, frame) }
    }

    /**
     * The addresses of a "guest killed" line, split at the spaces outside a
     * symbol's parentheses. A part that starts with one belongs to the address
     * before it: `libc.so+0x18 (strlen+0x8)`, `memfd:heap (deleted)+0x20`.
     */
    private fun frames(text: String): List<String> {
        val out = ArrayList<String>()
        var depth = 0
        var start = 0
        for (index in 0..text.length) {
            when (text.getOrNull(index)) {
                '(' -> depth++
                ')' -> depth--
                ' ', null -> if (depth <= 0 || index == text.length) {
                    val part = text.substring(start, index)
                    if (part.startsWith('(') && out.isNotEmpty()) {
                        out[out.size - 1] += " $part"
                    } else if (part.isNotEmpty()) {
                        out += part
                    }
                    start = index + 1
                }
            }
        }
        return out
    }

    /** The newest lines whose JSON strings, with their separators, fit in `bytes`. */
    private fun tail(lines: List<String>, bytes: Int): List<String> {
        var used = 2
        var first = lines.size
        while (first > 0) {
            val size = JSONObject.quote(lines[first - 1]).toByteArray(Charsets.UTF_8).size + 1
            if (used + size > bytes) break
            used += size
            first--
        }
        return lines.subList(first, lines.size)
    }

    /**
     * The last fatal event the log recorded, with its frames. Bionic's "Fatal
     * signal" line is taken only when nothing else is there: a guest crash
     * logs it too, after the guest line (the root module ends the process
     * with abort(), so it is a SIGABRT there).
     */
    private fun fromLog(lines: List<String>): Pair<CrashReport.Crash, List<String>>? {
        var fatalSignal: MatchResult? = null
        for (index in lines.indices.reversed()) {
            val line = lines[index]
            NATIVE.find(line)?.let { match ->
                val signal = match.groupValues[1].toInt()
                if (signal in CLOSING_SIGNALS) {
                    return null
                }
                val kind = if (signal == 6) CrashKind.ABORT else CrashKind.NATIVE
                return CrashReport.Crash(kind, signal, CrashRedaction.line(match.groupValues[3]), "") to
                    frames(match.groupValues[4])
            }
            JNI_FATAL.find(line)?.let { match ->
                val point = CrashRedaction.line("JNI FatalError at ${match.groupValues[1]}: ${match.groupValues[2]}")
                return CrashReport.Crash(CrashKind.ABORT, 6, point.take(300), "") to emptyList()
            }
            UNCAUGHT.find(line)?.let { match -> return javaCrash(lines, index, match.range.first) }
            FATAL_EXCEPTION.find(line)?.let { match ->
                // The marker's prefix ends after "AndroidRuntime: "; the record's
                // first line names the process, which the report has already.
                return javaCrash(lines, index, match.range.last + 1 - "FATAL EXCEPTION: ".length)
            }
            if (fatalSignal == null) {
                fatalSignal = FATAL_SIGNAL.find(line)
            }
        }
        val match = fatalSignal ?: return null
        val signal = match.groupValues[1].toInt()
        val kind = if (signal == 6) CrashKind.ABORT else CrashKind.NATIVE
        val point = CrashRedaction.line("${match.groupValues[2]}${match.groupValues[3]}").take(300)
        // The tombstone's backtrace of the thread that died, when there is one.
        val frames = lines.mapNotNull { BACKTRACE.find(it)?.groupValues?.get(1) }.take(NATIVE_FRAMES)
        return CrashReport.Crash(kind, signal, point, "") to frames
    }

    /**
     * An uncaught exception: the container logs it as one record, the
     * exception and its stack trace on the lines after the marker, each with
     * the marker line's prefix (level, tag, thread) and a time of its own;
     * other threads can write in between. ART's own record in
     * logcat has a "Process: <name>, PID: <pid>" line first, which is dropped.
     */
    private fun javaCrash(lines: List<String>, index: Int, messageAt: Int): Pair<CrashReport.Crash, List<String>> {
        val prefix = lines[index].take(messageAt).replace(TIME, "")
        val record = lines.drop(index + 1)
            .map { it.replace(TIME, "") }
            .filter { it.startsWith(prefix) }
            .map { it.substring(prefix.length) }
            .filterNot { it.startsWith("Process: ") }
        val exception = record.firstOrNull()?.trim().orEmpty()
        val frames = record.drop(1).map { it.trim() }.filter { it.startsWith("at ") || it.startsWith("Caused by") }
            .take(JAVA_FRAMES)
        val top = frames.firstOrNull { it.startsWith("at ") }?.removePrefix("at ")
        // The exception's class and its top frame; the message stays in the
        // frames' context only, where redaction already ran over it.
        val type = exception.substringBefore(':').ifEmpty { "uncaught exception" }
        val point = if (top != null) "$type at $top" else type
        return CrashReport.Crash(CrashKind.JAVA, null, CrashRedaction.line(point).take(300), "") to
            listOf(exception) + frames
    }

    /** A crash only the platform saw: an ANR, a kill for memory, or a death before the log had it. */
    private fun fromExit(exit: Exit?): Pair<CrashReport.Crash, List<String>>? {
        exit ?: return null
        val description = CrashRedaction.line(exit.description).take(300)
        val crash = when (exit.reason) {
            "anr" -> CrashReport.Crash(CrashKind.ANR, null, description.ifEmpty { "input dispatch timed out" }, "")
            "crash" -> CrashReport.Crash(CrashKind.JAVA, null, description.ifEmpty { "uncaught exception" }, "")
            "crash-native" -> CrashReport.Crash(CrashKind.NATIVE, null, description.ifEmpty { "native crash" }, "")
            "low-memory" -> if (exit.onScreen) {
                val held = if (exit.memoryKb > 0) "; the game held ${exit.memoryKb / 1024} MB" else ""
                CrashReport.Crash(CrashKind.MEMORY, null, "closed by Android to free memory$held", "")
            } else {
                null
            }
            "signaled" -> if (exit.status in FATAL_SIGNALS) {
                val kind = if (exit.status == 6) CrashKind.ABORT else CrashKind.NATIVE
                CrashReport.Crash(kind, exit.status, description.ifEmpty { "signal ${exit.status}" }, "")
            } else {
                null
            }
            else -> null
        } ?: return null
        return crash to exit.mainThread
    }
}

/**
 * The "Open GitHub issue" link: the new-issue page of the project with a title
 * and a body filled in. Browsers and GitHub refuse very long URLs, so the body
 * keeps as many of the last log lines (then frames) as fit under [MAX_URL] and
 * says so; the whole log goes to the issue as the file Share attaches.
 */
object GitHubIssue {
    const val NEW_ISSUE = "https://github.com/Khang5687/throwback32/issues/new"

    /** GitHub answers 414 a little above 8 KB of URL; this leaves headroom. */
    const val MAX_URL = 8000

    fun title(report: CrashReport): String =
        "Crash: ${report.game.label} ${report.game.version}: ${report.crash.kind.label} at ${report.crash.point}".cut(200)

    fun url(report: CrashReport): String {
        val title = title(report)
        var logLines = report.log.size
        var frameLines = report.frames.size
        fun build(note: String = report.note) = NEW_ISSUE + "?title=" + encode(title) +
            "&body=" + encode(body(report, logLines, frameLines, note))

        if (build().length <= MAX_URL) {
            return build()
        }
        logLines = largestFitting(report.log.size) { logLines = it; build().length <= MAX_URL }
        if (build().length <= MAX_URL) {
            return build()
        }
        frameLines = largestFitting(report.frames.size) { frameLines = it; build().length <= MAX_URL }
        if (build().length <= MAX_URL) {
            return build()
        }
        // Only a very long note is left: cut it, never the facts above it.
        val length = largestFitting(report.note.length) { build(report.note.cut(it) + "…").length <= MAX_URL }
        build(report.note.cut(length) + "…").let { if (it.length <= MAX_URL) return it }
        // The facts alone are too long (a name of the game's own making): as many as fit.
        val facts = body(report, 0, 0, "")
        fun link(length: Int) = NEW_ISSUE + "?title=" + encode(title) + "&body=" + encode(facts.cut(length))
        return link(largestFitting(facts.length) { link(it).length <= MAX_URL })
    }

    /** The first [length] characters, never half of one (an emoji is two chars). */
    private fun String.cut(length: Int): String = take(length).let { if (it.lastOrNull()?.isHighSurrogate() == true) it.dropLast(1) else it }

    /** The largest n in 0..max for which [fits] holds, given that it holds for 0 (or for nothing). */
    private fun largestFitting(max: Int, fits: (Int) -> Boolean): Int {
        var low = 0
        var high = max
        while (low < high) {
            val middle = (low + high + 1) / 2
            if (fits(middle)) low = middle else high = middle - 1
        }
        fits(low)
        return low
    }

    fun body(report: CrashReport, logLines: Int, frameLines: Int, note: String = report.note): String = buildString {
        for (item in report.contents()) {
            if (item.key == "note" || item.key == "frames" || item.key == "log") continue
            append("**").append(item.label).append(":** ").append(item.value).append('\n')
        }
        append("**Report ID:** #").append(report.id).append('\n')
        append("\n**What I was doing:** ").append(note.ifEmpty { "(not filled in)" }).append('\n')
        if (frameLines > 0) {
            append("\n<details><summary>Guest frames</summary>\n\n```\n")
            report.frames.take(frameLines).forEach { append(it).append('\n') }
            append("```\n</details>\n")
        }
        if (logLines > 0) {
            append("\n<details><summary>Last ").append(logLines).append(" log lines</summary>\n\n```\n")
            report.log.takeLast(logLines).forEach { append(it).append('\n') }
            append("```\n</details>\n")
        }
        if (logLines < report.log.size || frameLines < report.frames.size) {
            append("\nThe link had room for ").append(logLines).append(" of ").append(report.log.size)
                .append(" log lines. Please attach the full report file (Share in the app).\n")
        }
    }

    /** Percent-encoding for a query value; a space is %20, which every browser keeps. */
    private fun encode(value: String): String = URLEncoder.encode(value, "UTF-8").replace("+", "%20")
}
