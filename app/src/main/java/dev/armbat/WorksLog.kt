// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import java.io.File

/**
 * The log a player may add to a works answer: the last run of that same game,
 * redacted and cut like a crash report's. The sheet shows these lines and
 * sends these lines.
 *
 * In the container it is the game's part of the container's own log files. In
 * root mode the game's process has only logcat, which is read through `su`.
 */
object WorksLog {
    /** Kept of a run while its files are read: more than is sent, as the redaction drops whole lines. */
    private const val RUN_LINES = 4 * CrashReportBuilder.LOG_LINES

    /** What crashwatch.sh takes of a process, too. */
    private const val LOGCAT_LINES = 1500

    /** Empty when no log of the game is there. Blocking (files, `su`). */
    fun read(context: Context, target: WorksTarget): List<String> {
        val game = target.app.packageName
        val lines = when (target.mode) {
            WorksReport.Mode.APP -> {
                ArmbatLog.flush()
                lastRun(ArmbatLog.path(), game)
            }
            WorksReport.Mode.MODULE -> moduleRun(context, game)
        }
        return withCrash(CrashReportBuilder.log(lines), CrashReports.all(context).filter { it.game.packageName == game })
    }

    /** MainActivity.startGuest's line. */
    private const val START = "launch: start "
    private val START_LINE = Regex("""^\S+ \S+ I/Armbat +tid=\d+ .*?$START(\S+) from """)

    /**
     * [packageName]'s last run in the container's log files at [path]. A
     * process holds one game, but it can start a second when the first did not
     * get that far, so a run goes from its start line to the next one.
     */
    fun lastRun(path: String, packageName: String): List<String> {
        val process = ArrayList<File>()
        for (file in CrashReports.logFiles(path)) {
            process.add(0, file)
            // No owner: it continues the next older file.
            if (CrashReports.logOwner(file) != null) {
                runIn(process, packageName).let { if (it.isNotEmpty()) return it }
                process.clear()
            }
        }
        return runIn(process, packageName)
    }

    private fun runIn(files: List<File>, packageName: String): List<String> {
        val run = ArrayDeque<String>()
        var inRun = false
        for (file in files) {
            // The running process can move its file on while it is read.
            runCatching {
                file.forEachLine { line ->
                    if (START in line) {
                        START_LINE.find(line)?.let {
                            inRun = it.groupValues[1] == packageName
                            if (inRun) run.clear()
                        }
                    }
                    if (inRun) {
                        if (run.size == RUN_LINES) run.removeFirst()
                        run.addLast(line)
                    }
                }
            }
        }
        return run
    }

    /**
     * [log] with the lines only a crash report has: the thread that writes the
     * file dies with the process, and what killed the game is in the lines it
     * did not get to. The report of another run has none of this one's lines.
     */
    fun withCrash(log: List<String>, reports: List<CrashReport>): List<String> {
        val last = log.lastOrNull() ?: return log
        val crash = reports.firstOrNull { last in it.log } ?: return log
        return CrashReportBuilder.cutLog(log + crash.log.drop(crash.log.lastIndexOf(last) + 1))
    }

    private fun moduleRun(context: Context, packageName: String): List<String> {
        val info = runCatching { context.packageManager.getApplicationInfo(packageName, 0) }.getOrNull() ?: return emptyList()
        val starts = RootShell.run("logcat -d -b events -s am_proc_start") ?: return emptyList()
        val pid = lastPid(starts, info.uid, info.processName ?: packageName) ?: return emptyList()
        return RootShell.run("logcat -d -b main,system,crash -v threadtime --pid=$pid -t $LOGCAT_LINES")
            ?.lines().orEmpty().filter { it.isNotEmpty() }
    }

    // [user, pid, uid, process, type, component]
    private val PROCESS_START = Regex("""am_proc_start\s*: \[\d+,(\d+),(\d+),([^,\]]*),([^,\]]*)""")

    /**
     * The process of the game's last run in the event log's am_proc_start
     * lines: the last one started to show a screen, else the last one (Android
     * also starts a game's process for a broadcast or a service). Null when
     * there is none, or when another process had the same pid.
     */
    fun lastPid(events: String, uid: Int, process: String): Int? {
        val starts = PROCESS_START.findAll(events).map { it.groupValues }.toList()
        val own = starts.filter { it[2] == uid.toString() && it[3] == process }
        val pid = (own.lastOrNull { "activity" in it[4] } ?: own.lastOrNull())?.get(1) ?: return null
        return pid.toIntOrNull()?.takeIf { starts.count { start -> start[1] == pid } == 1 }
    }
}
