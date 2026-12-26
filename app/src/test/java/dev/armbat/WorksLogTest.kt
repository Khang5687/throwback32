// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** The log a works answer may carry: that game's last run and no other's, redacted, cut to the table's size. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class WorksLogTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val path get() = File(folder.root, "current.log").path

    private fun line(text: String, tag: String = "Armbat") = "2026-12-26 10:00:00.001 I/${tag.padEnd(10)} tid=100   main       $text"
    private fun start(game: String) = line("launch: start $game from /sdcard/armbat/$game.apk")
    private fun head(pid: Int) = "======== armbat 0.1.8 pid=$pid 2026-12-26 10:00:00 ========"
    private val moved = "-- log rotated at 1763540000123 ms; previous file is current.1.log"

    /** The log files, newest first, as log.cpp names them. */
    private fun files(vararg logs: List<String>) = logs.forEachIndexed { index, lines ->
        File(folder.root, if (index == 0) "current.log" else "current.$index.log").writeText(lines.joinToString("\n", postfix = "\n"))
    }

    @Test
    fun theLastRunOfThatGameAndNothingOfAnother() {
        files(
            listOf(head(3), line("library: 2 apk")),
            listOf(head(2), start("com.b"), line("b ran")),
            // The first game did not start, so the process went on to the next one, and back.
            listOf(head(1), line("import linked: com.b"), start("com.a"), line("a, old"), start("com.b"), line("b, old"), start("com.a"), line("a ran")),
            listOf(head(9), start("com.a"), line("a, older")),
        )
        assertEquals(listOf(start("com.a"), line("a ran")), WorksLog.lastRun(path, "com.a"))
        assertEquals(listOf(start("com.b"), line("b ran")), WorksLog.lastRun(path, "com.b"))
        // A name that begins like another is another game.
        assertEquals(emptyList<String>(), WorksLog.lastRun(path, "com"))
        assertEquals(emptyList<String>(), WorksLog.lastRun(path, "com.a.free"))
        assertEquals(emptyList<String>(), WorksLog.lastRun("", "com.a"))
    }

    @Test
    fun aGameThatWritesAStartLineDoesNotEndItsRun() {
        files(listOf(head(1), start("com.a"), line("launch: start com.b from /x", tag = "Guest"), line("a ran")))
        assertEquals(3, WorksLog.lastRun(path, "com.a").size)
        assertEquals(emptyList<String>(), WorksLog.lastRun(path, "com.b"))
    }

    @Test
    fun aFullLogGoesOnInTheNextFile() {
        files(listOf(moved, line("a, end")), listOf(moved, line("a, middle")), listOf(head(1), start("com.a")), listOf(head(9), start("com.b")))
        assertEquals(listOf(start("com.a"), moved, line("a, middle"), moved, line("a, end")), WorksLog.lastRun(path, "com.a"))
        // Its first file is gone: whose it is cannot be told.
        files(listOf(moved, line("a, end")), listOf(moved), listOf(moved), listOf(moved), listOf(moved))
        assertEquals(emptyList<String>(), WorksLog.lastRun(path, "com.a"))
        assertEquals(emptyList<String>(), WorksLog.lastRun(path, "com.b"))
    }

    @Test
    fun whatIsSentIsRedacted() {
        files(listOf(head(1), start("com.a"), line("login a.b@example.com"), line("signal stack +000: 6d61696c"), line("open /sdcard/DCIM/me.jpg")))
        val log = CrashReportBuilder.log(WorksLog.lastRun(path, "com.a"))
        assertEquals(listOf(start("com.a"), line("login <email>"), line("open /sdcard/<media>")), log)
    }

    /** The check of supabase/migrations/20261227090000_works_log.sql, counted as PostgreSQL prints jsonb. */
    @Test
    fun theTableTakesAnyLog() = forAll(cases = 100) { random ->
        val lines = List(random.nextInt(1200)) { index -> line("$index " + random.text(if (random.nextInt(9) == 0) 896 else 120)) }
        val log = CrashReportBuilder.log(lines)
        assertTrue(log.size <= 500)
        assertEquals("the newest are kept", CrashRedaction.lines(lines).takeLast(log.size), log)
        val printed = JSONArray(log).toString().toByteArray().size + log.size
        assertTrue("$printed", printed <= 49_152)
    }

    private fun report(log: List<String>) = CrashReport(
        id = "0A1B2C3D", time = 2, playMillis = 1,
        game = CrashReport.Game("com.a", "A", "1"),
        app = CrashReport.AppBuild("0.1.8", 1, "", "", ""),
        phone = CrashReport.Phone("", "", "", "", 31, 4096, ""),
        crash = CrashReport.Crash(CrashKind.NATIVE, 11, "", ""),
        frames = emptyList(), log = log,
    )

    @Test
    fun aCrashReportOfTheSameRunGivesTheLinesTheFileMissed() {
        val log = listOf(line("one"), line("two"))
        val killed = line("signal: guest killed by signal 11")
        assertEquals(log + killed, WorksLog.withCrash(log, listOf(report(listOf(line("other run"))), report(log + killed))))
        assertEquals(log, WorksLog.withCrash(log, listOf(report(listOf(line("other run"), killed)))))
        // No log of a run: a kept report is of one nobody can date.
        assertEquals(emptyList<String>(), WorksLog.withCrash(emptyList(), listOf(report(log))))
        val full = List(CrashReportBuilder.LOG_LINES) { line("$it") }
        val both = WorksLog.withCrash(full, listOf(report(full.takeLast(9) + killed)))
        assertEquals(CrashReportBuilder.LOG_LINES, both.size)
        assertEquals(killed, both.last())
    }

    @Test
    fun theProcessOfTheGamesLastRunInRootMode() {
        fun started(pid: Int, uid: Int, process: String, type: String) =
            "12-26 10:00:00.123  1500  1623 I am_proc_start: [0,$pid,$uid,$process,$type,{com.a/com.a.Main}]\n"
        val events = "--------- beginning of events\n" +
            started(100, 10234, "com.a", "next-top-activity") +
            started(200, 10234, "com.a", "pre-top-activity") +
            started(201, 10234, "com.a:push", "service") +
            started(202, 10235, "com.b", "next-top-activity") +
            started(300, 10234, "com.a", "broadcast")
        assertEquals(200, WorksLog.lastPid(events, 10234, "com.a"))
        assertEquals(202, WorksLog.lastPid(events, 10235, "com.b"))
        assertNull(WorksLog.lastPid(events, 10234, "com.b"))
        assertNull(WorksLog.lastPid("", 10234, "com.a"))
        // The pid went to another game since: its lines are not ours to send.
        assertNull(WorksLog.lastPid(events + started(200, 10235, "com.b", "service"), 10234, "com.a"))
        // Only ever started in the background: that is all there is.
        assertEquals(300, WorksLog.lastPid(started(300, 10234, "com.a", "broadcast"), 10234, "com.a"))
        assertFalse(WorksLog.lastPid(events, 10234, "com.a:push") == 200)
    }
}
