// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.net.URLDecoder
import java.net.URLEncoder
import kotlin.random.Random
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** What the log, the crash record and the platform say of a crash is what the report, its file and its links say. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class CrashReportPropertyTest {
    private val app = CrashReport.AppBuild("0.1.3", 20103, "e689b8a", "stable", "")
    private val phone = CrashReport.Phone("OnePlus", "OnePlus", "CPH2653", "16", 36, 4096, "SM8750")
    private val game = CrashReport.Game("com.x.game", "Real Football", "1.8.0")

    private fun <T> Random.pick(vararg from: T): T = from[nextInt(from.size)]

    private fun Random.word(): String = String(CharArray(3 + nextInt(6)) { ('a'..'z').random(this) })

    private fun Random.hex(): String = "0x" + Integer.toHexString(1 + nextInt(0xffffff))

    private fun build(lines: List<String>, exit: CrashReportBuilder.Exit? = null, record: CrashRecord? = null) =
        CrashReportBuilder.build("0A1B2C3D", 1763560000000, CrashReportBuilder.Session(game, 1763559000000), exit, lines, app, phone, record)

    /** The container's log prefix, or logcat's (threadtime) as the root module reads it; [ms] is the line's own time. */
    private fun prefix(logcat: Boolean, ms: Int, tag: String = "Armbat", thread: String = "main", tid: Int = 10808): String =
        if (logcat) {
            "11-19 18:01:%02d.%03d 10808 %5d E %-8s: ".format(ms / 1000, ms % 1000, tid, tag)
        } else {
            "2026-11-19 18:01:%02d.%03d E/%-10s tid=%-5d %-10s ".format(ms / 1000, ms % 1000, tag, tid, thread)
        }

    /** A demangled C++ name: it holds spaces, commas and balanced parentheses of its own. */
    private fun Random.symbol(): String {
        val name = word()
        return pick(
            name,
            "$name::${word()}(int, char const*)",
            "$name::operator()(${word()}&, int)",
            "std::vector<$name, std::allocator<$name> >::push_back($name const&)",
            "(anonymous namespace)::$name(void (*)(int), long)",
            "$name::operator<(${word()} const&) const",
        )
    }

    private fun Random.address(): String {
        val at = pick("lib${word()}.so+", "memfd:heap (deleted)+", "base.odex+", "") + hex()
        return if (nextInt(3) == 0) at else "$at (${symbol()}+${hex()})"
    }

    private fun Random.killed(signal: Int, point: String, frames: List<String>): String =
        "guest killed by signal $signal (SIG${word().uppercase()}${pick("", ", code 1")}) on tid ${nextInt(32768)}, sender " +
            pick("tid 0", "tid 512", "timer 7") + pick("", " (kill)") + ", pc $point, frames:" + frames.joinToString("") { " $it" }

    private fun Random.chatter(logcat: Boolean): String =
        prefix(logcat, nextInt(60_000)) + pick("audio: opened", "signal 11 inside guest code", "sync: 300 calls", "jni: found method", "")

    /** The line of a fatal guest signal reads back, whatever C++ names are in it and however few frames. */
    @Test
    fun aKilledLineReadsBack() = forAll { random ->
        val logcat = random.nextBoolean()
        val signal = random.pick(4, 5, 6, 7, 8, 11, 14, 16, 31)
        val point = random.address()
        val frames = List(random.nextInt(8)) { random.address() }
        val line = random.killed(signal, point, frames)
        val written = prefix(logcat, 5) + if (random.nextBoolean()) line else "Abort message: '$line'"
        // The root module ends the process with abort(), which logs its own signal next to ours.
        val abort = prefix(logcat, 6, "libc") + "Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 10808 (main), pid 10808 (com.x.game)"
        val lines = List(random.nextInt(4)) { random.chatter(logcat) } + written + List(random.nextInt(3)) { random.chatter(logcat) } +
            random.pick(emptyList(), listOf(abort))
        val report = build(lines)
        assertNotNull(written, report)
        assertEquals(point, report!!.crash.point)
        assertEquals(frames, report.frames)
        assertEquals(signal, report.crash.signal)
        assertEquals(if (signal == 6) CrashKind.ABORT else CrashKind.NATIVE, report.crash.kind)
    }

    /** Every signal that ends a game is a crash, but for the two a game closes itself with. */
    @Test
    fun onlyKillAndTermAreAClose() = forAll { random ->
        val signal = 1 + random.nextInt(64)
        val exit = random.pick(null, CrashReportBuilder.Exit("signaled", signal, ""), CrashReportBuilder.Exit("exit-self", 0, ""))
        val report = build(listOf(random.chatter(false), prefix(false, 1) + random.killed(signal, random.address(), emptyList())), exit)
        if (signal == 9 || signal == 15) assertNull("signal $signal", report) else assertEquals(signal, report?.crash?.signal)
    }

    /**
     * An exception and its stack trace are one crash. Each line has its own time (the log stamps them one by
     * one), and other threads write in between.
     */
    @Test
    fun aStackTraceReadsBack() = forAll(cases = 200) { random ->
        val logcat = random.nextBoolean()
        val tag = if (logcat) "AndroidRuntime" else "Java"
        val secret = "secret${random.nextInt(1_000_000)}"
        val type = "java.lang.${random.word()}Exception"
        val trace = List(1 + random.nextInt(60)) { "at com.${random.word()}.${random.word()}(${random.word()}.java:${1 + random.nextInt(900)})" }.toMutableList()
        if (random.nextBoolean()) trace.add(1 + random.nextInt(trace.size), "Caused by: java.io.${random.word()}")
        var ms = random.nextInt(50_000)
        val body = listOf(if (logcat) "FATAL EXCEPTION: main" else "uncaught in main") +
            (if (logcat) listOf("Process: com.x.game, PID: 10808") else emptyList()) +
            "$type: $secret" + trace.map { "\t$it" }
        val lines = body.flatMap { text ->
            if (random.nextInt(20) == 0) ms++
            val other = prefix(logcat, ms, thread = "worker", tid = 777) + "loading"
            listOfNotNull(prefix(logcat, ms, tag) + text, other.takeIf { random.nextInt(30) == 0 })
        }
        val report = build(List(random.nextInt(3)) { random.chatter(logcat) } + lines)!!
        assertEquals(CrashKind.JAVA, report.crash.kind)
        assertEquals("$type at ${trace.first().removePrefix("at ")}".take(300), report.crash.point)
        assertEquals(listOf("$type: $secret") + trace.take(40), report.frames)
    }

    private class Written(val record: CrashRecord, val text: String)

    /** A record as runtime/src/runtime/crash_handler.cpp writes it (the format is in crash_handler.h). */
    private fun Random.record(log: List<String> = List(nextInt(5)) { "2026-11-19 18:01:02.%03d I/Armbat main ${word()}".format(it) }): Written {
        val signal = pick(4, 6, 7, 8, 11, 16)
        val host = nextInt(3) == 0
        val fault = if (nextInt(3) == 0) CrashRecord.Fault(pick(7, 11, 8), 1 + nextInt(6), "0x" + java.lang.Long.toHexString(nextLong(0xffffffffL))) else null
        val registers = List(17) { "%08x".format(nextInt()) }.let { if (host && nextBoolean()) emptyList() else it }
        val frames = List(nextInt(9)) { "lib${word()}.so+${hex()}" }
        val record = CrashRecord(
            pid = 1000 + nextInt(30_000), time = 1763500000000 + nextInt(), thread = word() + pick("", "-12", ":a#b"),
            host = host, signal = signal, fault = fault, stackOverflow = !host && nextInt(4) == 0,
            hostPc = if (host) "libarmbat_jni.so+${hex()}" else "",
            registers = registers, frames = frames, log = log,
        )
        val text = buildString {
            append("throwback32-crash 1\npid ${record.pid}\ntid 10808\ntime ${record.time}\nthread ${record.thread}\n")
            append("kind ${if (host) "host" else "guest"}\nsignal $signal\n")
            fault?.let { append("fault ${it.signal} ${it.code} ${it.address}\n") }
            if (record.stackOverflow) append("stack-overflow\n")
            if (host) append("host ${record.hostPc} 0x1c0\n")
            if (registers.isNotEmpty()) append("regs ${registers.joinToString(" ")}\n")
            frames.forEach { append("frame $it\n") }
            append("log\n")
            log.forEach { append(it).append('\n') }
            append("end\n")
        }
        return Written(record, text)
    }

    @Test
    fun aRecordReadsBack() = forAll { random ->
        val written = random.record()
        assertEquals(written.record, CrashRecord.parse(written.text))
    }

    /** A record cut short by a full disk or a second death says less, never something else. */
    @Test
    fun aRecordCutAnywhereSaysNothingWrong() = forAll(cases = 40) { random ->
        val written = random.record()
        val full = written.record
        for (at in written.text.indices) {
            val cut = CrashRecord.parse(written.text.take(at)) ?: continue
            val where = "cut after <${written.text.take(at).takeLast(40)}>"
            assertEquals(where, full.pid, cut.pid)
            assertEquals(where, full.signal, cut.signal)
            assertTrue(where, cut.time == full.time || cut.time == 0L)
            assertTrue(where, cut.thread == full.thread || cut.thread.isEmpty())
            assertTrue(where, cut.fault == full.fault || cut.fault == null)
            assertTrue(where, cut.hostPc == full.hostPc || cut.hostPc.isEmpty())
            assertTrue(where, cut.registers == full.registers || cut.registers.isEmpty())
            assertEquals(where, full.frames.take(cut.frames.size), cut.frames)
            // The log is free text: its last line may be a part of one.
            assertEquals(where, (full.log + "end").take(cut.log.size).dropLast(1), cut.log.dropLast(1))
        }
    }

    /** What a dying process left is read without a second crash, however damaged it is. */
    @Test
    fun damageNeverThrows() = forAll { random ->
        fun damage(text: String): String {
            val out = StringBuilder(text)
            repeat(1 + random.nextInt(4)) {
                val at = random.nextInt(out.length)
                when (random.nextInt(4)) {
                    0 -> out.setLength(at + 1)
                    1 -> out.setCharAt(at, "\u0000\n (),:0x9".random(random))
                    2 -> out.insert(at, "9".repeat(1 + random.nextInt(24)))
                    else -> out.delete(at, minOf(out.length, at + 1 + random.nextInt(9))).append('.')
                }
            }
            return out.toString()
        }
        val signal = random.pick("11", "6", "9".repeat(1 + random.nextInt(24)))
        val line = random.pick(
            random.killed(11, random.address(), List(3) { random.address() }).replaceFirst("signal 11", "signal $signal"),
            "Fatal signal $signal (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0 in tid 1 (a), pid 1 (b)",
            "uncaught in main\n${prefix(false, 1)}java.lang.Error: x\n${prefix(false, 1)}\tat a.b(c.java:1)",
            "jni: FatalError called by the guest at 0x0a03ac58: x",
        )
        val lines = (prefix(false, 1) + if (random.nextBoolean()) line else damage(line)).split('\n')
        val exit = random.pick(null, CrashReportBuilder.Exit("signaled", random.nextInt(), damage("x")))
        build(lines, exit, CrashRecord.parse(damage(random.record().text)))
        build(lines, exit)
    }

    /** A native crash that left its record is reported with the record's cause, whatever the log ends with. */
    @Test
    fun aRecordAlwaysMakesAReport() = forAll { random ->
        val record = random.record().record
        val last = random.pick(
            random.killed(random.pick(9, 15, 11), random.address(), List(2) { random.address() }),
            "uncaught in worker",
            "Fatal signal 6 (SIGABRT), code -1",
            "main() returned",
        )
        val exit = random.pick(null, CrashReportBuilder.Exit("exit-self", 0, ""), CrashReportBuilder.Exit("user-requested", 0, "stop"))
        val report = build(listOf(prefix(false, 1) + last), exit, record)!!
        val cause = record.fault?.signal ?: record.signal
        assertEquals(cause, report.crash.signal)
        assertEquals(if (cause == 6) CrashKind.ABORT else CrashKind.NATIVE, report.crash.kind)
        for (frame in record.frames) assertTrue(frame, report.frames.any { it.endsWith(" $frame") })
        assertEquals(record.registers.isNotEmpty(), report.frames.any { record.registers.isNotEmpty() && record.registers[16] in it })
    }

    /** The writer of the log dies with lines to go; the record has the newest, so none is missing and none is twice. */
    @Test
    fun theLogEndsWithTheLastLineWritten() = forAll(cases = 60) { random ->
        val all = List(1 + random.nextInt(400)) { prefix(false, it) + random.word() }
        val written = random.nextInt(all.size + 1)
        val kept = random.nextInt(minOf(300, all.size) + 1).coerceAtLeast(all.size - written).coerceAtMost(300)
        if (all.size - written > kept) return@forAll
        val half = if (written < all.size && random.nextBoolean()) all[written].take(1 + random.nextInt(all[written].length - 1)) else null
        val report = build(all.take(written) + listOfNotNull(half), record = random.record(all.takeLast(kept)).record)!!
        val log = report.log.filter { it != half }
        assertEquals(all.takeLast(log.size), log)
        assertTrue("${log.size} of ${all.size}", log.size == all.size || JSONArray(log).toString().length > CrashReportBuilder.LOG_BYTES - 200)
    }

    /** The length of [value] as PostgreSQL prints a jsonb value, which is what the server measures. */
    private fun jsonbBytes(value: Any?): Int = when (value) {
        is JSONObject -> 2 + value.keys().asSequence().sumOf { jsonbBytes(it) + 2 + jsonbBytes(value.get(it)) } + 2 * maxOf(0, value.length() - 1)
        is JSONArray -> 2 + (0 until value.length()).sumOf { jsonbBytes(value.get(it)) } + 2 * maxOf(0, value.length() - 1)
        is String -> 2 + value.toByteArray(Charsets.UTF_8).size + value.sumOf { c -> (if (c == '"' || c == '\\' || c in "\n\r\t\b\u000c") 1 else if (c < ' ') 5 else 0).toInt() }
        else -> value.toString().length
    }

    /** The checks of supabase/migrations: a report that fails one is refused, every time it is sent. */
    private fun assertServerTakes(report: CrashReport) {
        val sent = JSONObject(String(report.toJson().toString().toByteArray(Charsets.UTF_8), Charsets.UTF_8))
        assertTrue(Regex("^[0-9A-F]{8}$").matches(sent.getString("id")))
        val note = sent.getString("note")
        assertTrue("a note of ${note.length} characters", note.codePointCount(0, note.length) <= 500)
        assertTrue("${jsonbBytes(sent)} bytes", jsonbBytes(sent) <= 65536)
        assertTrue("jsonb holds no \\u0000", "\\u0000" !in sent.toString())
    }

    private fun Random.long(most: Int): String {
        val odd = pick("aé漢🎮", "a\"\\", "ab c", "漢字", "a\u0001")
        val out = StringBuilder()
        val length = nextInt(most + 1)
        while (out.length < length) out.appendCodePoint(odd.codePoints().toArray().let { it[nextInt(it.size)] })
        return out.toString()
    }

    /** The log's own lines are at most 895 bytes of text (kRecordText), so that is the longest a stack line gets. */
    private fun Random.logged(): String {
        val text = long(895)
        return if (text.toByteArray(Charsets.UTF_8).size <= 895) text else text.take(220)
    }

    private fun Random.log() = List(nextInt(500)) { prefix(false, it) + if (nextInt(4) == 0) logged() else word() }

    /** A long log is cut to what the server's 64 KiB leave for it. */
    @Test
    fun theServerTakesAnyLog() = forAll(cases = 25) { random ->
        assertServerTakes(build(random.log() + (prefix(false, 1) + random.killed(11, random.address(), List(random.nextInt(12)) { random.address() })))!!)
    }

    /** So are long stack lines; and a log cut off by a power loss ends in zero bytes, which jsonb has no place for. */
    @Test
    fun theServerTakesLongStackLinesAndZeroBytes() = forAll(cases = 15) { random ->
        val crash = listOf("uncaught in main", "java.lang.Error: " + random.logged().take(870)) + List(random.nextInt(60)) { "\tat " + random.logged().take(880) }
        val zeros = if (random.nextInt(4) == 0) listOf("\u0000".repeat(1 + random.nextInt(64))) else emptyList()
        assertServerTakes(build(random.log() + zeros + crash.map { prefix(false, 59_999, "Java") + it })!!)
    }

    /** The note as the review screen makes it: cut to 500 while typed, redacted when sent. */
    @Test
    fun theServerTakesAnyNote() = forAll(cases = 200) { random ->
        val note = List(80) { random.pick("I was at ", "login: a ", "a@b.co ", "user=me ", "level 3 ", "漢字 ") }.joinToString("").take(random.nextInt(501))
        assertServerTakes(build(listOf(random.killed(11, "0x1", emptyList())))!!.copy(note = CrashRedaction.line(note.trim())))
    }

    private fun Random.report(): CrashReport = CrashReport(
        id = "%08X".format(nextInt()),
        time = 1763560000000 + nextInt(),
        playMillis = pick(0L, 1L + nextInt(999), 1L + nextInt(10_000_000)),
        game = CrashReport.Game("com.${word()}", long(pick(20, 20, 400)), long(pick(8, 8, 200))),
        app = CrashReport.AppBuild(word(), nextInt(100_000), word(), pick("stable", "nightly", "dev"), pick("", "candidate-1")),
        phone = CrashReport.Phone(word(), word(), word(), "16", 36, pick(4096L, 16384L), word()),
        crash = CrashReport.Crash(CrashKind.entries.random(this), pick(null, 6, 11), long(300), pick("anr", "unknown"), pick("", "", ":push", long(200))),
        frames = List(nextInt(40)) { "#$it " + long(120) },
        log = List(nextInt(200)) { "$it " + long(120) },
        note = long(500),
        sent = if (nextBoolean()) null else CrashReport.Sent(1 + nextLong(9_000_000_000_000), pick(null, 0, nextInt(1000)), if (nextBoolean()) null else KnownIssue(nextInt(9999), long(60), "https://github.com/x/${word()}", word())),
        iconPath = pick(null, "/data/user/0/icons/${word()}.png"),
    )

    /** The kept file gives back the report that was written: the list the user reviews is the one of the first look. */
    @Test
    fun aKeptReportReadsBack() = forAll(cases = 80) { random ->
        val report = random.report()
        val back = CrashReport.fromJson(JSONObject(report.toStored().toString()))
        assertEquals(report.toJson().toString(), back.toJson().toString())
        assertEquals(report.sent, back.sent)
        assertEquals(report.iconPath, back.iconPath)
        assertEquals(report.toText(), back.toText())
    }

    private fun parts(url: String): Pair<String, String> {
        assertTrue(url.startsWith(GitHubIssue.NEW_ISSUE + "?title="))
        assertTrue("only a URL's own characters", url.all { it.code in 33..126 })
        val query = url.substringAfter("?title=").split("&body=")
        assertEquals(2, query.size)
        return URLDecoder.decode(query[0], "UTF-8") to URLDecoder.decode(query[1], "UTF-8")
    }

    /** GitHub refuses a longer link with an error page, so no report may make one; what is in it is the report's. */
    @Test
    fun anIssueLinkIsShortEnoughAndReadsBack() = forAll(cases = 50) { random ->
        val report = random.report()
        val url = GitHubIssue.url(report)
        assertTrue("a link of ${url.length} characters", url.length <= GitHubIssue.MAX_URL)
        val (title, body) = parts(url)
        val whole = "Crash: ${report.game.label} ${report.game.version}: ${report.crash.kind.label} at ${report.crash.point}"
        assertTrue("<$title> starts <$whole>", whole.startsWith(title) && title.length >= minOf(whole.length, 199))
        assertTrue("no half character", '\uFFFD' !in body && '?' !in body)
        val log = body.substringAfter(" log lines</summary>\n\n```\n", "").substringBefore("```\n").removeSuffix("\n")
        val shown = if (log.isEmpty()) emptyList() else log.split('\n')
        assertEquals("the newest lines", report.log.takeLast(shown.size), shown)
        if (shown.size < report.log.size && shown.isNotEmpty()) {
            assertTrue("says how many it left out", " ${shown.size} of ${report.log.size} log lines" in body)
            val next = URLEncoder.encode(report.log[report.log.size - shown.size - 1], "UTF-8").replace("+", "%20").length
            assertTrue("one more line had room", url.length + next + 40 > GitHubIssue.MAX_URL)
        }
    }

    /** The user's own words are what a reader needs first: a note too long for the link is cut, not dropped. */
    @Test
    fun aLongNoteIsCutNotDropped() = forAll(cases = 40) { random ->
        val small = random.report().let {
            it.copy(game = game, crash = it.crash.copy(point = "libgame.so+0x1", process = ""), note = List(500) { random.pick("漢", "字", "a") }.joinToString("") + "漢".repeat(random.nextInt(700)))
        }
        val body = parts(GitHubIssue.url(small)).second
        val said = body.substringAfter("**What I was doing:** ").substringBefore('\n').removeSuffix("…")
        assertTrue("<$said>", said.length > 100 && small.note.startsWith(said))
    }
}
