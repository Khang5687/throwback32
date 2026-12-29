// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * Root mode: the module's watcher keeps a dead process's logcat and its
 * `dumpsys activity exit-info` block (module/ksu/crashwatch.sh); the app reads
 * them back through `su` and builds the same report the container makes.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class RootCrashesTest {
    private val app = CrashReport.AppBuild("0.1.3", 4, "7e4e3f41b411", "release", "")
    private val phone = CrashReport.Phone("OnePlus", "OnePlus", "CPH2653", "16", 36, 4096, "Qualcomm SM8750")

    private fun build(record: RootCrashes.Record) = CrashReportBuilder.build(
        "0A1B2C3D",
        record.time,
        CrashReportBuilder.Session(CrashReport.Game(record.packageName, "NB test", "0.1"), record.startTime),
        record.exit,
        record.log,
        app,
        phone,
    )

    @Test
    fun guestSignalInLogcatIsANativeCrash() {
        val record = RootCrashes.parseDump(dump(log = GUEST_SIGNAL_LOG, exit = exitInfo(pid = 23105, reason = 2, status = 9))).single()
        assertEquals("dev.throwback32.nbtest", record.packageName)
        assertEquals(23105, record.pid)
        assertEquals("/data/adb/throwback32/crashes/1763560000123-23105", record.dir)
        assertEquals(CrashReportBuilder.Exit("signaled", 9, ""), record.exit)
        val report = build(record)!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertEquals("libtb32hello.so+0x5c8 (Java_dev_throwback32_nbtest_MainActivity_crash+0x4)", report.crash.point)
        assertEquals("signaled", report.crash.exitReason)
        assertEquals(listOf("libtb32hello.so+0x5c8", "0x0a03ac58"), report.frames)
        assertEquals(2L, report.playMinutes())
        // Raw guest stack memory never travels.
        assertFalse(report.log.any { it.contains("signal stack") })
    }

    @Test
    fun artFatalExceptionIsAJavaCrash() {
        val record = RootCrashes.parseDump(dump(log = JAVA_LOG, exit = exitInfo(pid = 23105, reason = 4, status = 0))).single()
        val report = build(record)!!
        assertEquals(CrashKind.JAVA, report.crash.kind)
        assertEquals(
            "java.lang.IllegalStateException at dev.throwback32.nbtest.MainActivity.onCreate(MainActivity.java:39)",
            report.crash.point,
        )
        assertEquals("java.lang.IllegalStateException: tb32 crash test", report.frames.first())
        assertEquals("crash", report.crash.exitReason)
    }

    @Test
    fun bionicFatalSignalIsANativeCrash() {
        val log = listOf(
            "11-19 18:01:02.000 23105 23105 F libc    : Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0 in tid 23105 (rowback32.nbtest), pid 23105 (rowback32.nbtest)",
        )
        val record = RootCrashes.parseDump(dump(log = log, exit = exitInfo(pid = 23105, reason = 5, status = 0))).single()
        val report = build(record)!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertTrue(report.crash.point.startsWith("SIGSEGV, code 1 (SEGV_MAPERR), fault addr 0x0"))
        assertEquals("crash-native", report.crash.exitReason)
    }

    @Test
    fun guestLineWinsOverTheGuestLibcLine() {
        // As the phone logged it: the guest's own libc reports first, then the
        // runtime names the guest pc; logcat trims the empty frame list.
        val log = listOf(
            "11-19 19:25:43.901  9176  9176 E libc    : Fatal signal 11 (SIGSEGV), code 1, fault addr 0x0 in tid 9990 (owback32.nbtest)",
            "11-19 19:25:43.902  9176  9176 E Armbat  : signal: guest killed by signal 11 (Segmentation fault, SIG_DFL) on tid 9176, " +
                "sender tid 9176, pc libtb32hello.so+0x1518 (Java_dev_throwback32_nbtest_MainActivity_crash+0x8), frames:",
        )
        val record = RootCrashes.parseDump(dump(log = log, exit = exitInfo(pid = 23105, reason = 2, status = 9))).single()
        val report = build(record)!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals("libtb32hello.so+0x1518 (Java_dev_throwback32_nbtest_MainActivity_crash+0x8)", report.crash.point)
        assertTrue(report.frames.isEmpty())
    }

    @Test
    fun exitRecordOfAnotherPidIsNotTaken() {
        val text = exitInfo(pid = 999, reason = 4, status = 0) + "\n" + exitInfo(pid = 23105, reason = 6, status = 0, description = "user request after error: Input dispatching timed out")
        val exit = RootCrashes.exitOf(text, 23105)!!
        assertEquals("anr", exit.reason)
        assertEquals("user request after error: Input dispatching timed out", exit.description)
        assertNull(RootCrashes.exitOf(text, 4242))
    }

    @Test
    fun serviceProcessIsNamed() {
        val text = dump(log = GUEST_SIGNAL_LOG, exit = "", process = "dev.throwback32.nbtest:remote")
        val record = RootCrashes.parseDump(text).single()
        assertEquals("dev.throwback32.nbtest:remote", record.process)
        assertNull(record.exit)
    }

    @Test
    fun recordsWithoutPidOrPackageAreSkipped() {
        val text = "@@record /x/1-1\npackage=\npid=1\n@@exit\n@@log\n" + dump(log = GUEST_SIGNAL_LOG, exit = "")
        assertEquals(1, RootCrashes.parseDump(text).size)
    }

    @Test
    fun moduleStateFromItsScript() {
        val state = RootModule.parseState(
            "id=throwback32\nname=Throwback32\nversion=0.3.0\nversionCode=3\nauthor=Throwback32\ntb32.running=1\n",
        )!!
        assertEquals(RootModule.State("0.3.0", 3, running = true, onNextBoot = true, tango32On = false, tool = null), state)
        val off = RootModule.parseState("id=throwback32\nversion=0.3.0\nversionCode=3\ntb32.disable=1\ntb32.tango32=1\n")!!
        assertFalse(off.running)
        assertFalse(off.onNextBoot)
        assertTrue(off.tango32On)
        assertEquals(true, RootModule.parseState("id=throwback32\ntb32.choice.fpslimit.${FpsLimit.PACKAGE}=60\n")!!.sixtyFps)
        assertEquals(false, RootModule.parseState("id=throwback32\ntb32.choice.fpslimit.${FpsLimit.PACKAGE}=30\n")!!.sixtyFps)
        assertNull(state.sixtyFps)
        val offline = RootModule.parseState("id=throwback32\ntb32.offline=com.one,com.two,\n")!!.offline
        assertEquals(setOf("com.one", "com.two"), offline)
        assertNull(RootModule.parseState("id=tango32\nversion=0.2.10\n"))
    }

    @Test
    fun abortedGuestCrashTakesTheGuestLineNotTheAbort() {
        // Module 0.2.1: the runtime logs the guest line, then abort() adds bionic's SIGABRT line and a tombstone
        // that quotes the same line as its abort message.
        val log = GUEST_SIGNAL_LOG + listOf(
            "11-30 02:00:00.120 23105 23105 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 23105 (owback32.nbtest), pid 23105 (owback32.nbtest)",
        )
        val record = RootCrashes.parseDump(dump(log = log, exit = exitInfo(pid = 23105, reason = 5, status = 6), tombstone = ABORT_TOMBSTONE)).single()
        val report = build(record)!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertEquals("libtb32hello.so+0x5c8 (Java_dev_throwback32_nbtest_MainActivity_crash+0x4)", report.crash.point)
        assertEquals(listOf("libtb32hello.so+0x5c8", "0x0a03ac58"), report.frames)
        assertEquals("crash-native", report.crash.exitReason)
        // The tombstone's facts end the log; its registers, memory and build line stay on the phone.
        assertEquals(
            listOf(
                "tombstone: pid: 23105, tid: 23105, name: owback32.nbtest  >>> dev.throwback32.nbtest <<<",
                "tombstone: signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------",
            ),
            report.log.filter { it.startsWith("tombstone: ") }.take(2),
        )
        assertTrue(report.log.last().startsWith("tombstone: #01 pc 0000000000123456"))
        assertFalse(report.log.any { it.contains("x0  ") || it.contains("memory near") || it.contains("Build fingerprint") })
    }

    @Test
    fun abortMessageStandsInForAMissingGuestLine() {
        val log = listOf(
            "11-30 02:00:00.120 23105 23105 F libc    : Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 23105 (owback32.nbtest), pid 23105 (owback32.nbtest)",
        )
        val record = RootCrashes.parseDump(dump(log = log, exit = exitInfo(pid = 23105, reason = 5, status = 6), tombstone = ABORT_TOMBSTONE)).single()
        val report = build(record)!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertEquals("libtb32hello.so+0x5c8 (Java_dev_throwback32_nbtest_MainActivity_crash+0x4)", report.crash.point)
        assertEquals(listOf("libtb32hello.so+0x5c8", "0x0a03ac58"), report.frames)
    }

    @Test
    fun crashIn64BitCodeTakesTheTombstoneBacktrace() {
        val log = listOf(
            "11-30 02:00:00.120 23105 23110 F libc    : Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x8 in tid 23110 (RenderThread), pid 23105 (owback32.nbtest)",
        )
        val tombstone = listOf(
            "pid: 23105, tid: 23110, name: RenderThread  >>> dev.throwback32.nbtest <<<",
            "signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0000000000000008",
            "Cause: null pointer dereference",
            "    x0  0000000000000000  x1  0000007fe1b2c3d0",
            "backtrace:",
            "      #00 pc 00000000000a1b2c  /system/lib64/libtb32_runtime.so (armbat::GuestSurfaces::Post+44) (BuildId: 0a1b2c3d)",
            "      #01 pc 0000000000012340  /system/lib64/libtb32nb.so (BuildId: 4e5f6071)",
            "",
            "memory near x1:",
        )
        val record = RootCrashes.parseDump(dump(log = log, exit = exitInfo(pid = 23105, reason = 5, status = 11), tombstone = tombstone)).single()
        val report = build(record)!!
        assertEquals(CrashKind.NATIVE, report.crash.kind)
        assertEquals(11, report.crash.signal)
        assertTrue(report.crash.point.startsWith("SIGSEGV, code 1 (SEGV_MAPERR), fault addr 0x8"))
        assertEquals(
            listOf(
                "00000000000a1b2c  /system/lib64/libtb32_runtime.so (armbat::GuestSurfaces::Post+44)",
                "0000000000012340  /system/lib64/libtb32nb.so",
            ),
            report.frames,
        )
        assertTrue(report.log.contains("tombstone: Cause: null pointer dereference"))
    }

    @Test
    fun timerAndKillSendersParse() {
        for (sender in listOf("sender timer 3", "sender tid 4242 (kill)")) {
            val log = listOf(
                "11-30 02:00:00.100 23105 23105 E Armbat  : signal: guest killed by signal 14 (Alarm clock, SIG_DFL) on tid 23105, " +
                    "$sender, pc libgame.so+0x10 (tick+0x4), frames: libgame.so+0x10",
            )
            val record = RootCrashes.parseDump(dump(log = log, exit = exitInfo(pid = 23105, reason = 2, status = 9))).single()
            val report = build(record)!!
            assertEquals(sender, 14, report.crash.signal)
            assertEquals(sender, "libgame.so+0x10 (tick+0x4)", report.crash.point)
        }
    }

    @Test
    fun probeScriptSaysWhenTheModuleIsGone() {
        assertNull(RootModule.parseState("tb32.absent=1\n"))
    }

    private fun dump(
        log: List<String>,
        exit: String,
        process: String = "dev.throwback32.nbtest",
        tombstone: List<String>? = null,
    ) = buildString {
        append("@@record /data/adb/throwback32/crashes/1763560000123-23105\n")
        fun kept(text: String) = append(text.prependIndent(" ")).append('\n')
        kept("package=dev.throwback32.nbtest\nprocess=$process\npid=23105\nstart=1763559880000\ntime=1763560000123")
        append("@@exit\n")
        kept(exit)
        append("@@log\n")
        kept(log.joinToString("\n"))
        append("@@tombstone\n")
        tombstone?.let { kept(it.joinToString("\n")) }
    }

    // As `dumpsys activity exit-info <package>` prints one record (ApplicationExitInfo.dump).
    private fun exitInfo(pid: Int, reason: Int, status: Int, description: String = "null") = """
        |      ApplicationExitInfo #0:
        |        timestamp=2026-11-19 18:01:02.345 pid=$pid realUid=10345 packageUid=10345 definingUid=10345 user=0
        |        process=dev.throwback32.nbtest reason=$reason (X) subreason=0 (UNKNOWN) status=$status
        |        importance=100 pss=0.00 rss=0.00 description=$description state=empty trace=null
    """.trimMargin()

    private companion object {
        val GUEST_SIGNAL_LOG = listOf(
            "11-19 17:59:00.010 23105 23105 I tb32nb  : runtime initialize: data=/data/user/0/dev.throwback32.nbtest package=dev.throwback32.nbtest",
            "11-19 18:01:02.100 23105 23105 W Armbat  : signal stack +000: 257478bc 257478f4 00000000 26b0c611",
            "11-19 18:01:02.100 23105 23105 E Armbat  : signal: guest killed by signal 11 (Segmentation fault, SIG_DFL) on tid 23105, sender tid 23105, " +
                "pc libtb32hello.so+0x5c8 (Java_dev_throwback32_nbtest_MainActivity_crash+0x4), frames: libtb32hello.so+0x5c8 0x0a03ac58",
        )

        val JAVA_LOG = listOf(
            "11-19 18:01:02.000 23105 23105 I tb32test: crash test: java",
            "11-19 18:01:02.010 23105 23105 E AndroidRuntime: FATAL EXCEPTION: main",
            "11-19 18:01:02.010 23105 23105 E AndroidRuntime: Process: dev.throwback32.nbtest, PID: 23105",
            "11-19 18:01:02.010 23105 23105 E AndroidRuntime: java.lang.IllegalStateException: tb32 crash test",
            "11-19 18:01:02.010 23105 23105 E AndroidRuntime: \tat dev.throwback32.nbtest.MainActivity.onCreate(MainActivity.java:39)",
            "11-19 18:01:02.010 23105 23105 E AndroidRuntime: \tat android.app.Activity.performCreate(Activity.java:9002)",
        )

        // The head of a tombstone as crashwatch.sh keeps it (up to the memory dumps).
        val ABORT_TOMBSTONE = listOf(
            "*** *** *** *** *** *** *** *** *** *** *** *** *** *** *** ***",
            "Build fingerprint: 'OnePlus/CPH2653/OP5D0DL1:16/BP2A.250605.015/x:user/release-keys'",
            "ABI: 'arm64'",
            "Cmdline: dev.throwback32.nbtest",
            "pid: 23105, tid: 23105, name: owback32.nbtest  >>> dev.throwback32.nbtest <<<",
            "uid: 10345",
            "signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------",
            "Abort message: 'guest killed by signal 11 (Segmentation fault, SIG_DFL) on tid 23105, sender tid 23105, " +
                "pc libtb32hello.so+0x5c8 (Java_dev_throwback32_nbtest_MainActivity_crash+0x4), frames: libtb32hello.so+0x5c8 0x0a03ac58'",
            "    x0  0000000000000000  x1  0000000000005a41  x2  0000000000000006  x3  0000007fe1b2c3d0",
            "backtrace:",
            "      #00 pc 000000000005c3f4  /apex/com.android.runtime/lib64/bionic/libc.so (abort+164) (BuildId: 6e3a0e8f)",
            "      #01 pc 0000000000123456  /system/lib64/libtb32_runtime.so (armbat::KillGuestProcess+500) (BuildId: 9d8c7b6a)",
            "",
        )
    }
}
