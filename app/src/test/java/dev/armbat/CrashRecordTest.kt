// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.os.Process
import java.io.File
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
 * What a dying game's process wrote of its native crash (the runtime's test
 * tb32-crash-record makes the real ones), and the report made of it.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class CrashRecordTest {
    private val context: Context = RuntimeEnvironment.getApplication()

    private val started = "2026-12-22 10:00:00.001 I/Armbat     tid=100   main launch: start com.example.game"
    private val last = "2026-12-22 10:05:00.900 W/Guest      tid=101   UnityMain about to draw"
    private val killed = "2026-12-22 10:05:01.000 E/Armbat     tid=101   UnityMain signal: guest killed by signal 11 " +
        "(Segmentation fault, SIG_DFL) on tid 101, sender tid 101, pc libgame.so+0x10 (Scene::draw(int, char)+0x4), " +
        "frames: libgame.so+0x21 (main+0x9)"

    private val head = """
        throwback32-crash 1
        pid 100
        tid 101
        time 361000
        thread UnityMain
        kind guest
        signal 11
        fault 11 1 0x00000010
        regs 00000000 00000001 00000002 00000003 00000004 00000005 00000006 00000007 00000008 00000009 0000000a 0000000b 0000000c d8001000 26b0c611 26b0c5f0 60000010
        frame libgame.so+0x10
        frame libgame.so+0x21
        frame 0x0a03ac58
    """.trimIndent()

    private val session = CrashReportBuilder.Session(CrashReport.Game("com.example.game", "Example", "1.2.3"), 1_000L)
    private val app = CrashReport.AppBuild("0.1.3", 4, "7e4e3f41b411", "release", "")
    private val phone = CrashReport.Phone("OnePlus", "OnePlus", "CPH2653", "15", 35, 16384, "Qualcomm SM8750")

    private fun build(record: String, log: List<String> = emptyList()) = CrashReportBuilder.build(
        "A7F3C21B", 361_000L, session, CrashReportBuilder.Exit("signaled", 9, ""), log, app, phone, CrashRecord.parse(record),
    )

    @Test
    fun recordBecomesAReportWithoutAnyLogFile() {
        val report = build("$head\nlog\n$started\n$last\nend\n")!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertEquals("libgame.so+0x10", report.crash.point)
        assertEquals("signaled", report.crash.exitReason)
        assertEquals(
            listOf(
                "signal 11 (SIGSEGV), code 1, fault address 0x00000010, thread UnityMain",
                "r0 00000000 r1 00000001 r2 00000002 r3 00000003",
                "r4 00000004 r5 00000005 r6 00000006 r7 00000007",
                "r8 00000008 r9 00000009 r10 0000000a r11 0000000b",
                "r12 0000000c sp d8001000 lr 26b0c611 pc 26b0c5f0",
                "cpsr 60000010",
                "#00 libgame.so+0x10",
                "#01 libgame.so+0x21",
                "#02 0x0a03ac58",
            ),
            report.frames,
        )
        assertEquals(listOf(started, last), report.log)
        // The review screen says that registers go along.
        assertEquals("9 lines, with CPU registers", report.contents().first { it.key == "frames" }.value)
    }

    @Test
    fun symbolsAndMissingLinesAreTakenFromWhereTheyAre() {
        val withLine = build("$head\nlog\n$started\n$last\nend\n", listOf(started, last, killed))!!
        assertEquals("libgame.so+0x10 (Scene::draw(int, char)+0x4)", withLine.crash.point)
        assertTrue("#01 libgame.so+0x21 (main+0x9)" in withLine.frames)
        assertEquals(listOf(started, last, killed), withLine.log)

        val cutShort = build("$head\nlog\n$started\n$last\nend\n", listOf("an older line", started))!!
        assertEquals(listOf("an older line", started, last), cutShort.log)
    }

    @Test
    fun aRecordCutShortIsStillAReport() {
        val lines = head.lines()
        val report = build(lines.take(lines.indexOfFirst { it.startsWith("fault") }).joinToString("\n") + "\nfaul")!!
        assertEquals(11, report.crash.signal)
        assertEquals("unknown", report.crash.point)
        assertEquals(listOf("signal 11 (SIGSEGV), thread UnityMain"), report.frames)

        assertNull(CrashRecord.parse(""))
        assertNull(CrashRecord.parse("throwback32-crash 1\npid 100\n"))
        assertNull(CrashRecord.parse("something else\npid 100\nsignal 11\n"))
    }

    @Test
    fun anAbortPointsAtTheCodeThatGaveUp() {
        val report = build(
            "throwback32-crash 1\npid 100\nkind guest\nsignal 6\n" +
                "frame libc.so+0x48b7c\nframe libc.so+0x1a2b1\nframe libgame.so+0x77\nlog\nend\n",
        )!!
        assertEquals(CrashKind.ABORT, report.crash.kind)
        assertEquals("libgame.so+0x77", report.crash.point)
    }

    /** The game's own crash handler wrote its file and called abort(): the bad access is what went wrong. */
    @Test
    fun aFaultBehindAnAbortIsTheCause() {
        val report = build(head.replace("signal 11", "signal 6"))!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertEquals("libgame.so+0x10", report.crash.point)
        assertTrue(report.frames.first().endsWith("ended by signal 6 from the game's own handler"))
    }

    @Test
    fun stackOverflowIsNamed() {
        val report = build(head.replace("0x00000010\n", "0xd7fffff8\nstack-overflow\n"))!!
        assertTrue(report.frames.first().contains("fault address 0xd7fffff8 (stack overflow)"))
    }

    @Test
    fun aCrashInOurOwnCodeSaysSo() {
        fun host(pc: String) = head.replace("kind guest", "kind host").replace("fault 11 1 0x00000010", "host $pc 0x7f12345678")
        val ours = build(host("libarmbat_jni.so+0x1c0"))!!
        assertEquals("libarmbat_jni.so+0x1c0", ours.crash.point)
        assertEquals("not a guest instruction: host pc libarmbat_jni.so+0x1c0", ours.frames[1])
        assertEquals("outside the guest's code, last at libgame.so+0x10", build(host("0x7d00001234"))!!.crash.point)
    }

    /** An uncaught exception on some thread, earlier in the run, did not end it; the record is what did. */
    @Test
    fun theRecordWinsOverAnOlderLogLine() {
        val older = "2026-12-22 10:01:00.000 E/Java       tid=100   main uncaught in main"
        assertEquals(CrashKind.NATIVE, build(head, listOf(started, older))!!.crash.kind)
    }

    @Test
    fun aLaterLaunchDoesNotTakeTheLogOfTheCrashedRun() {
        val folder = File(context.filesDir, "logs-test").apply { mkdirs() }
        val current = File(folder, "current.log")
        fun header(pid: Int) = "===== armbat 0.1.3 pid=$pid something =====\n"
        current.writeText(header(200))
        File(folder, "current.1.log").writeText(header(100) + "crashed run\n")
        File(folder, "current.2.log").writeText(header(100) + "same pid, long ago\n")
        assertEquals(File(folder, "current.1.log").path, CrashReports.logOf(current.path, 100))
        assertEquals(current.path, CrashReports.logOf(current.path, 200))
        assertEquals("", CrashReports.logOf(current.path, 300))
        // A file that continues a full one belongs to the run being looked for.
        current.writeText("-- log rotated --\nmore\n")
        assertEquals(current.path, CrashReports.logOf(current.path, 100))
    }

    @Test
    fun sessionsOfTwoRunsOfAGameLiveSideBySide() {
        val game = CrashReport.Game("com.example.game", "Example", "1.2.3")
        val dead = CrashReports.Session(CrashReports.MAIN, 999_999_999, game, null, 1_000L, "/nowhere.log")
        val alive = CrashReports.Session(CrashReports.MAIN, Process.myPid(), game, null, 2_000L, "/nowhere.log")
        CrashReports.writeSession(context, dead)
        CrashReports.writeSession(context, alive)
        CrashReports.recordFile(context, dead.id).writeText("$head\nlog\n$last\nend\n")
        assertEquals(setOf(dead, alive), CrashReports.sessions(context).toSet())
        assertTrue(CrashReports.ended(context, dead))

        // No exit record and no log: the record alone gives the report.
        val report = CrashReports.build(context, dead, null)!!
        assertEquals("libgame.so+0x10", report.crash.point)
        assertEquals(361_000L, report.time)
        assertNull(CrashReports.build(context, alive, null))

        CrashReports.clearSession(context, dead.id)
        assertFalse(CrashReports.recordFile(context, dead.id).exists())
        assertEquals(listOf(alive), CrashReports.sessions(context))
        CrashReports.clearSession(context, alive.id)
    }
}
