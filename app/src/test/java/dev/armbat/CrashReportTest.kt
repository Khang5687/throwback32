// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * A report is built from how the game's process ended: the container's own
 * log lines (as a phone run writes them) and the platform's exit record. Only
 * a crash gives a report, and what the review screen lists is what is sent.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class CrashReportTest {
    private val prefix = "2026-11-17 16:53:59.923 E/Armbat     tid=6445  ev.armbat.debug "
    private val javaPrefix = "2026-11-17 16:17:40.624 E/Java       tid=10620 ev.armbat.debug "

    private val nativeLog = listOf(
        "2026-11-17 16:53:58.001 I/Armbat     tid=6400  main launch: start com.example.game from /data/x.apk",
        "2026-11-17 16:53:59.920 W/Armbat     tid=6445  ev.armbat.debug signal stack +000: 257478bc 257478f4 00000000 26b0c611",
        prefix + "signal: guest killed by signal 11 (Segmentation fault, SIG_DFL) on tid 6445, sender tid 6445, " +
            "pc libmortargame.so+0x37d9f8, frames: libc.so+0x3d521 (remove+0x18) libmortargame.so+0x3fe9e4 0x0a03ac58",
    )

    private val session = CrashReportBuilder.Session(CrashReport.Game("com.example.game", "Example", "1.2.3"), 1_000L)
    private val app = CrashReport.AppBuild("0.1.3", 4, "7e4e3f41b411", "release", "")
    private val phone = CrashReport.Phone("OnePlus", "OnePlus", "CPH2653", "15", 35, 16384, "Qualcomm SM8750")

    private fun build(log: List<String>, exit: CrashReportBuilder.Exit?) =
        CrashReportBuilder.build("A7F3C21B", 361_000L, session, exit, log, app, phone)

    @Test
    fun nativeCrashGivesPointFramesAndKind() {
        val report = build(nativeLog, CrashReportBuilder.Exit("crash-native", 11, ""))!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertEquals("libmortargame.so+0x37d9f8", report.crash.point)
        assertEquals(listOf("libc.so+0x3d521 (remove+0x18)", "libmortargame.so+0x3fe9e4", "0x0a03ac58"), report.frames)
        assertEquals("crash-native", report.crash.exitReason)
        assertEquals(6L, report.playMinutes())
        // Raw guest stack memory never travels.
        assertFalse(report.log.any { it.contains("signal stack") })
        assertEquals(2, report.log.size)
    }

    @Test
    fun sigabrtIsAnAbort() {
        val log = listOf(prefix + "signal: guest killed by signal 6 (Aborted, SIG_DFL) on tid 1, sender tid 1, pc libc.so+0x1234")
        val report = build(log, null)!!
        assertEquals(CrashKind.ABORT, report.crash.kind)
        assertEquals("libc.so+0x1234", report.crash.point)
        assertTrue(report.frames.isEmpty())
        assertEquals("unknown", report.crash.exitReason)
    }

    @Test
    fun uncaughtExceptionTakesItsRecordOnly() {
        val log = listOf(
            javaPrefix + "uncaught in main",
            javaPrefix + "android.content.res.Resources\$NotFoundException: String resource ID #0x7f112ba5",
            javaPrefix + "\tat android.content.res.Resources.getText(Resources.java:502)",
            javaPrefix + "\tat android.content.Context.getString(Context.java:1001)",
            "2026-11-17 16:17:40.700 I/Armbat     tid=10620 ev.armbat.debug something after",
        )
        val report = build(log, CrashReportBuilder.Exit("crash", 0, "crash"))!!
        assertEquals(CrashKind.JAVA, report.crash.kind)
        assertNull(report.crash.signal)
        assertEquals(
            "android.content.res.Resources\$NotFoundException at android.content.res.Resources.getText(Resources.java:502)",
            report.crash.point,
        )
        assertEquals(3, report.frames.size)
        assertFalse(report.frames.any { it.contains("something after") })
    }

    @Test
    fun exitRecordAloneCoversAnAnr() {
        val report = build(emptyList(), CrashReportBuilder.Exit("anr", 0, "Input dispatching timed out"))!!
        assertEquals(CrashKind.ANR, report.crash.kind)
        assertEquals("Input dispatching timed out", report.crash.point)
    }

    /** The trace as ART writes it: the process's head, then a block for each thread, an empty line after each. */
    @Test
    fun anAnrCarriesTheMainThreadOnly() {
        val stack = (0..80).map { "  native: #%02d pc 0000000000000%03x  /data/app/x/libarmbat_jni.so (Wait+4)".format(it, it) }
        val trace = listOf(
            "----- pid 12345 at 2027-01-01 10:17:10.705000000+0700 -----", "Cmd line: dev.throwback32", "", "DALVIK THREADS (150):",
            "\"main\" prio=5 tid=31 Waiting", "  at com.example.Loop.run(Loop.java:1)", "",
            "\"main\" prio=5 tid=1 Native", "  | state=S schedstat=( 1 2 3 ) utm=1 stm=2 core=3 HZ=100",
            "  at com.example.Login.show(account=somebody)",
        ) + stack + listOf("", "\"Thread-2\" prio=5 tid=2 Native", "  at com.example.Other.run(Other.java:1)")
        val main = CrashReportBuilder.mainThread(trace.asSequence())
        assertEquals(60, main.size)
        val report = build(emptyList(), CrashReportBuilder.Exit("anr", 0, "Input dispatching timed out", mainThread = main))!!
        assertEquals(CrashKind.ANR, report.crash.kind)
        assertEquals("\"main\" prio=5 tid=1 Native", report.frames.first())
        assertEquals("  at com.example.Login.show(account=<redacted>)", report.frames[2])
        assertEquals(stack.take(57), report.frames.drop(3))
        // A short one ends where its thread does.
        assertEquals(listOf("\"main\" prio=5 tid=1 Native", "  at a.B.c(B.java:1)"),
            CrashReportBuilder.mainThread(sequenceOf("\"main\" prio=5 tid=1 Native", "  at a.B.c(B.java:1)", "", "\"x\" prio=5 tid=2 Native")))
        assertEquals(emptyList<String>(), CrashReportBuilder.mainThread(sequenceOf("nothing of ART's")))
    }

    @Test
    fun normalEndsGiveNoReport() {
        val quiet = listOf("2026-11-17 16:53:58.001 I/Armbat     tid=1 main launch: start x")
        assertNull(build(quiet, CrashReportBuilder.Exit("signaled", 9, "")))
        assertNull(build(quiet, CrashReportBuilder.Exit("user-requested", 0, "")))
        assertNull(build(quiet, CrashReportBuilder.Exit("low-memory", 0, "")))
        assertNull(build(quiet, null))
    }

    /** The line of phone run S_native (2026-11-19), which gave no report then: no frame, so it ends in "frames:". */
    @Test
    fun emptyFrameListIsStillANativeCrash() {
        val log = listOf(
            prefix + "signal: guest killed by signal 11 (Segmentation fault, SIG_DFL) on tid 3070, sender tid 3070, " +
                "pc libt32selftest.so+0x30e0 (Java_club_tango32_selftest_Native_crashNative+0x20), frames:",
        )
        val report = build(log, CrashReportBuilder.Exit("signaled", 9, ""))!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals("libt32selftest.so+0x30e0 (Java_club_tango32_selftest_Native_crashNative+0x20)", report.crash.point)
        assertTrue(report.frames.isEmpty())
    }

    /** Symbols are demangled C++ names, with spaces and parentheses of their own. */
    @Test
    fun cppSymbolsAreReadWhole() {
        val log = listOf(
            prefix + "signal: guest killed by signal 11 (Segmentation fault, SIG_DFL) on tid 1, sender tid 1, " +
                "pc libgame.so+0x10 (Scene::draw(int, (anonymous namespace)::Mode) const+0x4), frames: " +
                "libgame.so+0x20 (operator new(unsigned int)+0x1c) memfd:heap (deleted)+0x30 0x0a03ac58",
        )
        val report = build(log, null)!!
        assertEquals("libgame.so+0x10 (Scene::draw(int, (anonymous namespace)::Mode) const+0x4)", report.crash.point)
        assertEquals(
            listOf("libgame.so+0x20 (operator new(unsigned int)+0x1c)", "memfd:heap (deleted)+0x30", "0x0a03ac58"),
            report.frames,
        )
    }

    /** A game may close itself with kill(getpid(), SIGKILL). */
    @Test
    fun aGameThatKillsItselfDidNotCrash() {
        val log = listOf(
            prefix + "signal: guest killed by signal 9 (Killed, SIG_DFL) on tid 2856, sender tid 2856 (kill), pc libc.so+0x635ce0c, frames:",
        )
        assertNull(build(log, CrashReportBuilder.Exit("signaled", 9, "")))
    }

    @Test
    fun aKillForMemoryIsReportedOnlyOnScreen() {
        val report = build(emptyList(), CrashReportBuilder.Exit("low-memory", 0, "", onScreen = true, memoryKb = 2_150_400))!!
        assertEquals(CrashKind.MEMORY, report.crash.kind)
        assertEquals("closed by Android to free memory; the game held 2100 MB", report.crash.point)
        assertNull(report.crash.signal)
        assertNull(build(emptyList(), CrashReportBuilder.Exit("low-memory", 0, "", onScreen = false, memoryKb = 2_150_400)))
    }

    @Test
    fun logKeepsTheLastLines() {
        val many = (1..900).map { "line $it" } + nativeLog
        val report = build(many, null)!!
        assertEquals(CrashReportBuilder.LOG_LINES, report.log.size)
        assertTrue(report.log.last().contains("guest killed"))
    }

    /** A real run's 500 lines are 64-69 KB; the server refuses a report over 64 KiB. */
    @Test
    fun longLogStillFitsTheServersLimitWithAFullNote() {
        val long = (1..900).map { "2026-11-18 16:38:11.%03d I/Armbat     tid=20810 main ".format(it % 1000) + "x".repeat(110) }
        val report = build(long + nativeLog, null)!!.copy(note = "日".repeat(500))
        val size = report.toJson().toString().toByteArray(Charsets.UTF_8).size
        assertTrue("report is $size bytes", size <= 64 * 1024)
        assertTrue(report.log.size in 100 until CrashReportBuilder.LOG_LINES)
        assertTrue(report.log.last().contains("guest killed"))
    }

    /**
     * "What is in this report" names every section the sent JSON has, and
     * shows every value of the game, build, phone and crash sections.
     */
    @Test
    fun reviewListMatchesWhatIsSent() {
        val report = build(nativeLog, CrashReportBuilder.Exit("crash-native", 11, ""))!!.copy(note = "opened the door")
        val json = report.toJson()
        val items = report.contents()
        val sections = json.keys().asSequence().toSet() - setOf("schema", "id")
        assertEquals(sections, items.map { it.section }.toSet())
        for (section in listOf("game", "app", "phone", "crash")) {
            val shown = items.filter { it.section == section }.joinToString(" ") { it.value }
            val values = json.getJSONObject(section)
            for (key in values.keys()) {
                if (section == "crash" && (key == "time" || key == "play_seconds")) continue
                val value = if (section == "crash" && key == "kind") CrashKind.of(values.getString(key)).label else values.get(key)
                if (value == JSONObject.NULL || value.toString().isEmpty()) continue
                assertTrue("$section.$key=$value is not shown in: $shown", shown.contains(value.toString()))
            }
        }
        assertTrue(items.first { it.key == "log" }.value.contains("${report.log.size}"))
        assertTrue(items.first { it.key == "frames" }.value.contains("${report.frames.size}"))
        assertFalse(items.first { it.key == "frames" }.value.contains("registers"))
        assertEquals("opened the door", items.first { it.key == "note" }.value)
    }

    @Test
    fun storedReportReadsBackAndKeepsItsBookkeepingLocal() {
        val sent = CrashReport.Sent(5L, 2, KnownIssue(142, "Closes at the door", "https://github.com/x/y/issues/142", "open"))
        val report = build(nativeLog, null)!!.copy(sent = sent, iconPath = "/data/icon.png")
        assertEquals(report, CrashReport.fromJson(JSONObject(report.toStored().toString())))
        val wire = report.toJson()
        assertFalse(wire.has("sent"))
        assertFalse(wire.has("icon"))
    }

    /**
     * A crash in a slot (one of the game's service processes) names that
     * process on screen and in what is sent, and reads back from the phone;
     * the game's own process is never named.
     */
    @Test
    fun serviceProcessCrashIsNamed() {
        val inService = CrashReportBuilder.build(
            "B1C2D3E4", 361_000L, session.copy(process = "com.example.game:push"),
            CrashReportBuilder.Exit("crash-native", 11, ""), nativeLog, app, phone,
        )!!
        assertTrue(inService.crash.inService)
        assertEquals("com.example.game:push", inService.toJson().getJSONObject("crash").getString("process"))
        assertTrue(inService.contents().first { it.key == "crash" }.value.contains("com.example.game:push"))
        assertEquals(inService, CrashReport.fromJson(JSONObject(inService.toStored().toString())))
        val inGame = build(nativeLog, null)!!
        assertFalse(inGame.crash.inService)
        assertFalse(inGame.toJson().getJSONObject("crash").has("process"))
    }

    /**
     * The review screen speaks the player's language; what is sent, shared and
     * filed as an issue under Spanish is the English one, byte for byte.
     */
    @Test
    fun onlyTheScreenChangesLanguage() {
        val crashed = CrashReportBuilder.build(
            "B1C2D3E4", 361_000L, session.copy(process = "com.example.game:push"),
            CrashReportBuilder.Exit("crash-native", 11, ""), nativeLog, app, phone,
        )!!
        val reports = CrashKind.entries.map { crashed.copy(crash = crashed.crash.copy(kind = it)) } +
            crashed.copy(frames = listOf("r0 00000000"), log = listOf("one line"), note = "opened the door")
        fun sent(report: CrashReport) =
            listOf(report.toJson().toString(), report.toText(), GitHubIssue.title(report), GitHubIssue.url(report))
        fun screen(report: CrashReport) = report.contents(ScreenWords(RuntimeEnvironment.getApplication().resources))

        RuntimeEnvironment.setQualifiers("en")
        val english = reports.map(::sent)
        // The English strings of the screen are the words that are sent.
        for (report in reports) assertEquals(report.contents(), screen(report))
        val single = screen(reports.last()).associate { it.key to it.value }
        assertEquals("1 line, with CPU registers", single["frames"])
        assertEquals("Last 1 line", single["log"])
        assertEquals("3 lines", screen(crashed).first { it.key == "frames" }.value)
        assertEquals("Last 2 lines", screen(crashed).first { it.key == "log" }.value)

        RuntimeEnvironment.setQualifiers("es")
        assertEquals(english, reports.map(::sent))
        val spanish = screen(crashed).associate { it.key to it.value }
        assertTrue(spanish["phone"]!!.endsWith("· páginas de 16384 bytes"))
        assertEquals("Fallo nativo · señal 11 · sistema: crash-native · proceso de servicio com.example.game:push", spanish["crash"])
        assertTrue(spanish["when"]!!.endsWith("· tras 6 min de juego"))
        assertEquals("3 líneas", spanish["frames"])
        assertEquals("Últimas 2 líneas", spanish["log"])
        assertEquals("Ninguna", spanish["note"])
        val oneLine = screen(reports.last()).associate { it.key to it.value }
        assertEquals("1 línea, con registros de la CPU", oneLine["frames"])
        assertEquals("Última 1 línea", oneLine["log"])
        for (report in reports.take(CrashKind.entries.size)) {
            val kind = screen(report).first { it.key == "crash" }.value.substringBefore(" · ")
            assertFalse("${report.crash.kind} reads $kind", kind == report.crash.kind.label)
        }
    }

    @Test
    fun serverAnswerIsOptional() {
        val answer = CrashReports.answerOf(
            """[{"others": 3, "known_issue": {"number": 142, "title": "T", "url": "https://github.com/a/b/issues/142", "status": "fixed"}}]""",
            now = 7L,
        )
        assertEquals(3, answer.others)
        assertEquals(142, answer.known?.number)
        val plain = CrashReports.answerOf("", now = 7L)
        assertNull(plain.others)
        assertNull(plain.known)
        // Only a GitHub link is followed from the sent screen.
        assertNull(CrashReports.answerOf("""{"known_issue": {"url": "https://evil.example/x"}}""").known)
    }
}
