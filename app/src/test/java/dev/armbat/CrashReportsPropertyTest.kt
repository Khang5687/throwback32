// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.app.NotificationManager
import android.content.res.Resources
import android.os.Binder
import android.os.Bundle
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.RemoteException
import java.io.File
import java.time.Duration
import kotlin.random.Random
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowActivityManager

/** Every game that crashes gives one report, from its own files, and the phone keeps it until the user saw it. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class CrashReportsPropertyTest {
    private val context = RuntimeEnvironment.getApplication()
    private val dir get() = CrashReports.dir(context)
    private var uncaught: Thread.UncaughtExceptionHandler? = null
    private var clock = 1_000_000L

    @Before
    fun quiet() {
        // The notification needs the app's texts, which a build of the classes alone has not; the report is kept by then.
        uncaught = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { _, error -> if (error !is Resources.NotFoundException) error.printStackTrace() }
    }

    @After
    fun loud() = Thread.setDefaultUncaughtExceptionHandler(uncaught)

    private fun <T> Random.pick(vararg from: T): T = from[nextInt(from.size)]

    private fun report(id: String) = CrashReport(
        id, 1763560000000, 1000, CrashReport.Game("com.x", "X", "1"), CrashReport.AppBuild("0.1.3", 1, "a", "dev", ""),
        CrashReport.Phone("a", "b", "c", "16", 36, 4096, "d"), CrashReport.Crash(CrashKind.NATIVE, 11, "x", "y"), emptyList(), listOf("line $id"),
    )

    private fun exit(pid: Int, time: Long, reason: Int, status: Int, trace: String? = null) =
        shadowOf(context.getSystemService(ActivityManager::class.java)).addApplicationExitInfo(
            ShadowActivityManager.ApplicationExitInfoBuilder.newBuilder().setPid(pid).setProcessName("dev.armbat")
                .setTimestamp(time).setReason(reason).setStatus(status).setImportance(100)
                .apply { if (trace != null) setTraceInputStream(trace.byteInputStream()) }.build() as Any,
        )

    /** Only a "not responding" end has a trace that is text; a native crash's is a protobuf. */
    @Test
    fun theMainThreadOfAnAnrIsInTheReport() {
        val trace = "----- pid 1 -----\n\n\"main\" prio=5 tid=1 Native\n  at a.B.c(B.java:1)\n\n\"x\" prio=5 tid=2 Native\n"
        fun framesOf(pid: Int, reason: Int, trace: String?): List<String> {
            exit(pid, 2_000, reason, 0, trace)
            val session = CrashReports.Session("main", pid, CrashReport.Game("a", "b", "c"), null, 1_000, "")
            return CrashReports.build(context, session, CrashReports.exitOf(context, session))!!.frames
        }
        val main = listOf("\"main\" prio=5 tid=1 Native", "  at a.B.c(B.java:1)")
        assertEquals(main, framesOf(6_000_001, ApplicationExitInfo.REASON_ANR, trace))
        assertEquals(emptyList<String>(), framesOf(6_000_002, ApplicationExitInfo.REASON_ANR, null))
        assertEquals(emptyList<String>(), framesOf(6_000_003, ApplicationExitInfo.REASON_CRASH_NATIVE, trace))
    }

    /** Processes that crash together, or a run started right after a crash, never write over each other's session. */
    @Test
    fun sessionsLiveSideBySide() = forAll(cases = 100) { random ->
        dir.deleteRecursively()
        val all = List(1 + random.nextInt(8)) {
            CrashReports.Session(
                random.pick("main", "main", "slot0", "slot3"), 100 + random.nextInt(4),
                CrashReport.Game(random.text(20), random.text(20), random.text(8)),
                random.pick(null, "/x/${random.nextInt()}.png"), random.nextLong(1L shl 40), "/logs/" + random.text(9), random.pick("", ":push"),
            )
        }.distinctBy { it.key to it.pid }
        for (session in all) {
            CrashReports.writeSession(context, session)
            CrashReports.recordFile(context, session.id).writeText("record of ${session.key} ${session.pid}")
        }
        val gone = all.filter { random.nextInt(3) == 0 }
        gone.forEach { CrashReports.clearSession(context, it.id) }
        val left = all - gone.toSet()
        assertEquals(left.toSet(), CrashReports.sessions(context).toSet())
        for (session in left) {
            assertEquals(session, CrashReports.readSession(context, session.id))
            assertEquals("record of ${session.key} ${session.pid}", CrashReports.recordFile(context, session.id).readText())
        }
        for (session in gone) assertNull(CrashReports.readSession(context, session.id))
    }

    /** The platform gives a dead process's number to a new one: only an exit since the session began is this one's. */
    @Test
    fun anExitBelongsToTheRunItEnded() = forAll(cases = 200) { random ->
        val pid = 5_000_000 + random.nextInt(1_000_000_000)
        val start = 1_000_000L + random.nextInt(1000)
        val end = start + random.nextInt(-1000, 1000)
        exit(pid, end, ApplicationExitInfo.REASON_CRASH_NATIVE, 11)
        val session = CrashReports.Session("main", pid, CrashReport.Game("a", "b", "c"), null, start, "")
        assertEquals(end >= start, CrashReports.exitOf(context, session) != null)
    }

    /** A report is there for the notification that names it, whatever the phone's clock did, and the newest others stay. */
    @Test
    fun aNewReportIsKeptWithTheNewestOthers() = forAll(cases = 40) { random ->
        dir.deleteRecursively()
        val session = CrashReports.Session("main", 7, CrashReport.Game("a", "b", "c"), null, 5, "")
        CrashReports.writeSession(context, session)
        // Saved in 2001 or, by a clock that ran ahead, in 2096: the save below is in between.
        val ahead = random.nextInt(3) == 0
        val times = List(random.nextInt(30)) { (if (ahead && random.nextInt(5) != 0) 4_000_000_000_000 else 1_000_000_000_000) + it * 10_000L }
        val old = times.shuffled(random).mapIndexed { index, time -> "%08X".format(index) to time }
        for ((id, time) in old) {
            File(dir, "$id.json").writeText(report(id).toStored().toString())
            File(dir, "$id.txt").writeText(report(id).toText())
            File(dir, "$id.json").setLastModified(time)
        }
        CrashReports.save(context, report("FFFFFFFF"))
        assertNotNull("the new report", CrashReports.load(context, "FFFFFFFF"))
        val kept = (old.sortedByDescending { it.second }.take(19).map { it.first } + "FFFFFFFF").toSet()
        assertEquals(kept, CrashReports.all(context).map { it.id }.toSet())
        val texts = dir.listFiles { file -> file.name.endsWith(".txt") }.orEmpty().map { it.name.removeSuffix(".txt") }.toSet()
        assertEquals("a text goes with its report", kept, texts)
        assertEquals(session, CrashReports.readSession(context, session.id))
    }

    /** A kept file cut short or damaged hides that report only. */
    @Test
    fun aDamagedFileHidesOnlyItself() = forAll(cases = 100) { random ->
        dir.deleteRecursively()
        val ids = List(4) { "%08X".format(it) }
        ids.forEach { File(dir, "$it.json").writeText(report(it).toStored().toString()) }
        val file = File(dir, "${ids[0]}.json")
        val text = file.readText()
        val at = random.nextInt(text.length)
        file.writeText(if (random.nextBoolean()) text.take(at) else text.replaceRange(at, at + 1, random.pick("", "\"", "{", "9", "]")))
        CrashReports.load(context, ids[0])
        assertTrue(CrashReports.all(context).map { it.id }.containsAll(ids.drop(1)))
    }

    /** "Send automatically" is only a choice where there is a server; any other text in the file asks. */
    @Test
    fun theChoiceReadsBack() = forAll(cases = 100) { random ->
        val mode = CrashReports.Mode.entries.random(random)
        CrashReports.setMode(context, mode)
        val expected = if (mode == CrashReports.Mode.AUTO && !CrashReports.canSend) CrashReports.Mode.ASK else mode
        assertEquals(expected, CrashReports.mode(context))
        File(dir, "mode").writeText("x" + random.text(6))
        assertEquals(CrashReports.Mode.ASK, CrashReports.mode(context))
    }

    private class Log(val pid: Int, val first: String)

    /** The log of the run that crashed, not of one started since: each start moves <stem>.log to <stem>.1.log. */
    @Test
    fun theLogIsTheOneOfTheRunThatDied() = ownLog(full = false)

    /** log.cpp moves a file on at 8 MB too, and the new one names no owner: it is the run's of the file before. */
    @Test
    fun aFullLogStaysWithItsRun() = ownLog(full = true)

    private fun ownLog(full: Boolean) = forAll(cases = 200) { random ->
        val logs = ArrayList<Log>()
        repeat(1 + random.nextInt(8)) {
            val last = logs.firstOrNull()
            if (full && last != null && random.nextBoolean()) {
                logs.add(0, Log(last.pid, "2026-11-19 18:01:02.010 I/Armbat     tid=1 main       -- log rotated at 8388608 bytes"))
            } else {
                val pid = random.pick(10, 101, 1010).let { if (it == last?.pid) it + 1 else it }
                logs.add(0, Log(pid, "======== armbat 0.1.3 pid=$pid sdk=36 x"))
            }
            if (logs.size > 5) logs.removeAt(5)
        }
        val folder = File(context.cacheDir, "logs").apply { deleteRecursively(); mkdirs() }
        val files = logs.mapIndexed { index, log ->
            File(folder, if (index == 0) "current.log" else "current.$index.log").apply { writeText(log.first + "\nof ${log.pid}\n") }
        }
        // Files older than the oldest first line that names an owner could be anyone's.
        val known = logs.indexOfLast { it.first.startsWith("=") } + 1
        val pid = random.pick(10, 101, 1010, logs.first().pid)
        val found = (0 until known).firstOrNull { logs[it].pid == pid }
        if (found == null && known < logs.size) return@forAll
        assertEquals(found?.let { files[it].path }.orEmpty(), CrashReports.logOf(files[0].path, pid))
    }

    /** What the watcher holds of a game's process. */
    private class Life : Binder() {
        private var death: IBinder.DeathRecipient? = null
        private var alive = true

        override fun linkToDeath(recipient: IBinder.DeathRecipient, flags: Int) {
            if (!alive) throw RemoteException()
            death = recipient
        }

        override fun unlinkToDeath(recipient: IBinder.DeathRecipient, flags: Int): Boolean {
            death = null
            return true
        }

        fun end() {
            alive = false
            death?.binderDied()
        }
    }

    private fun settle(ms: Long) {
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(ms))
        Thread.getAllStackTraces().keys.filter { it.name == "crash-report" }.forEach { it.join() }
        shadowOf(Looper.getMainLooper()).idle()
    }

    private fun Messenger.tell(what: Int, id: String, life: Life?) {
        val message = Message.obtain(null, what)
        message.replyTo = life?.let { Messenger(it as IBinder) }
        message.data = Bundle().apply { putString(CrashWatchService.KEY_SESSION, id) }
        send(message)
    }

    /**
     * One crash, one report, in whatever order the watcher hears of it: from the binder, late, or only when it looks
     * again; a close and a game that still runs give none.
     */
    @Test
    fun everyCrashGivesOneReport() = forAll(cases = 60) { random ->
        dir.deleteRecursively()
        val off = random.nextInt(8) == 0
        CrashReports.setMode(context, if (off) CrashReports.Mode.OFF else CrashReports.Mode.ASK)
        val quiet = random.nextBoolean()
        shadowOf(context.getSystemService(NotificationManager::class.java)).setNotificationsEnabled(!quiet)
        val service = Robolectric.buildService(CrashWatchService::class.java).create()
        val watcher = Messenger(service.get().onBind(null))
        clock += 100_000
        // Processes that run for as long as the test does.
        val self = ProcessHandle.current()
        val running = listOf(self.pid(), self.parent().map { it.pid() }.orElse(1), 1L).distinct()
        val crashed = ArrayList<String>()
        val open = ArrayList<String>()
        val lives = running.take(1 + random.nextInt(running.size)).mapIndexed { index, pid ->
            val start = clock + random.nextInt(1000)
            val session = CrashReports.Session(random.pick("main", "slot$index"), pid.toInt(), CrashReport.Game("com.g$index", "G", "1"), null, start, "")
            val life = Life()
            val steps = ArrayList<() -> Unit>()
            steps.add {
                CrashReports.writeSession(context, session)
                service.get().onStartCommand(null, 0, 0)
            }
            if (random.nextInt(3) != 0) steps.add { watcher.tell(CrashWatchService.MSG_WATCH, session.id, life) }
            val endsAfterClose = random.nextBoolean()
            when (random.nextInt(5)) {
                0 -> open.add(session.id)
                1 -> steps.add {
                    CrashReports.clearSession(context, session.id)
                    watcher.tell(CrashWatchService.MSG_UNWATCH, session.id, null)
                    if (endsAfterClose) life.end()
                }
                2 -> steps.add {
                    exit(session.pid, start + 2000, ApplicationExitInfo.REASON_USER_REQUESTED, 0)
                    life.end()
                }
                else -> {
                    crashed.add(session.game.packageName)
                    steps.add {
                        CrashReports.recordFile(context, session.id).writeText("throwback32-crash 1\npid $pid\nsignal 11\nlog\nend\n")
                        exit(session.pid, start + 2000, ApplicationExitInfo.REASON_SIGNALED, 11)
                        life.end()
                    }
                }
            }
            steps
        }
        while (lives.any { it.isNotEmpty() }) {
            lives.filter { it.isNotEmpty() }.random(random).removeAt(0)()
            settle(random.pick(0L, 0L, 100L, 3_100L))
        }
        repeat(3) { settle(3_100) }
        val kept = CrashReports.all(context)
        assertEquals(if (off) emptyList<String>() else crashed.sorted(), kept.map { it.game.packageName }.sorted())
        assertEquals("only what still runs has a session", open.toSet(), CrashReports.sessions(context).map { it.id }.toSet())
        // Told nothing, the user is asked about it when the app is next on screen.
        val waiting = CrashReports.takePending(context)
        if (quiet && kept.isNotEmpty()) assertTrue("$waiting", kept.any { it.id == waiting }) else assertNull(waiting)
        assertNull(CrashReports.takePending(context))
        service.destroy()
    }
}
