// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.graphics.Bitmap
import android.os.Build
import android.os.Process
import androidx.core.graphics.drawable.toBitmap
import java.io.File
import java.io.RandomAccessFile
import java.util.concurrent.TimeUnit

/**
 * Root mode: the Throwback32 root module (module/ in the repo; KernelSU,
 * Magisk or APatch, [RootTool]) runs 32-bit apps as normal installs, and this
 * app is its manager. Everything the module owns is root's (/data/adb), so
 * every read and change goes through `su`; a phone without the module never
 * reaches `su` at all ([likely]).
 */
object RootModule {
    const val ID = "throwback32"
    private const val MODULE_DIR = "/data/adb/modules/$ID"
    const val STATE_DIR = "/data/adb/$ID"
    const val CRASH_DIR = "$STATE_DIR/crashes"

    /** The module's version, set by its post-fs-data.sh (resetprop -n) in every boot it is on. */
    const val PROP = "ro.throwback32.module"

    /** The module's library in the system overlay, where an app can see it. */
    private const val BRIDGE = "/system/lib64/libtb32nb.so"

    private const val PREFS = "armbat"
    private const val SEEN = "root_module_seen"
    private const val TOOL = "root_tool"

    /** What the status card shows. */
    data class State(
        val version: String,
        val versionCode: Int,
        /** Our zygote runs with the module's bridge in this boot. */
        val running: Boolean,
        /** The module's switch: on for the next boot (no disable or remove mark). */
        val onNextBoot: Boolean,
        /** tango32 is on: the module stays idle while it is (same OnePlus service). */
        val tango32On: Boolean,
        /** The root tool that runs the module, or null when none was found. */
        val tool: RootTool?,
        /** The packages that play offline ([setOffline]). */
        val offline: Set<String> = emptySet(),
        /** Asphalt 8's 60 fps switch is on ([setSixtyFps]). */
        val sixtyFps: Boolean = false,
    )

    /** A root manager to open: the tool it belongs to and its start intent. */
    data class Manager(val tool: RootTool, val intent: Intent)

    /** What the shell learned about the module, which picks its home. */
    sealed interface Probe {
        /** No module: the shell's own home. */
        data object None : Probe

        /** The module is there, but `su` is refused or missing: the shell's home with the "allow root" banner. */
        data object NoRoot : Probe

        /** The module, read through `su`: the root mode home. */
        data class Found(val state: State) : Probe
    }

    /**
     * Without root: the module said it is there. Its prop (this boot, module
     * on), its library in the system overlay, or an earlier answer through
     * `su` (a module switched off for this boot publishes nothing, and its
     * switch must stay reachable). Every other phone skips `su`, so a rooted
     * phone without the module never sees a root request from this app.
     */
    fun likely(context: Context): Boolean =
        published().isNotEmpty() || File(BRIDGE).exists() || preferences(context).getBoolean(SEEN, false)

    /** The version in [PROP], or "" when the module did not run its post-fs-data this boot. */
    fun published(): String = runCatching {
        Class.forName("android.os.SystemProperties").getMethod("get", String::class.java).invoke(null, PROP) as String
    }.getOrDefault("")

    /** The module's state through `su`. Blocking. */
    fun probe(context: Context): Probe {
        if (!likely(context)) {
            return Probe.None
        }
        val out = RootShell.run(
            """
            if [ ! -f $MODULE_DIR/module.prop ] || [ -e $MODULE_DIR/remove ]; then
              echo "tb32.absent=1"
              exit 0
            fi
            cat $MODULE_DIR/module.prop
            [ -e $MODULE_DIR/disable ] && echo "tb32.disable=1"
            z=${'$'}(getprop init.svc_debug_pid.zygote_tango)
            [ "${'$'}(getprop init.svc.zygote_tango)" = running ] || z=${'$'}(cat $STATE_DIR/slot.pid 2>/dev/null)
            if [ -n "${'$'}z" ] && grep -q libtb32nb.so /proc/${'$'}z/maps; then
              echo "tb32.running=1"
            fi
            if [ -d /data/adb/modules/tango32 ] && [ ! -e /data/adb/modules/tango32/disable ] && [ ! -e /data/adb/modules/tango32/remove ]; then
              echo "tb32.tango32=1"
            fi
            ${RootTool.PROBE}
            echo "tb32.offline=${'$'}(cat $STATE_DIR/offline 2>/dev/null | tr '\n' ',')"
            echo "tb32.fps=${'$'}(cat '${dataDir(FpsLimit.PACKAGE)}/$FPS_FILE' 2>/dev/null)"
            true
            """.trimIndent(),
        ) ?: return Probe.NoRoot
        val state = parseState(out)
        preferences(context).edit()
            .putBoolean(SEEN, state != null)
            .putString(TOOL, state?.tool?.id)
            .apply()
        return if (state != null) Probe.Found(state) else Probe.None
    }

    /** The tool the last answer through `su` named: what an "allow root" banner talks about. */
    fun lastTool(context: Context): RootTool? = RootTool.of(preferences(context).getString(TOOL, null))

    /** The output of [probe]'s script: module.prop lines and the tb32.* marks; null when the module is gone. */
    fun parseState(text: String): State? {
        val values = text.lineSequence()
            .mapNotNull { line -> line.indexOf('=').takeIf { it > 0 }?.let { line.substring(0, it).trim() to line.substring(it + 1).trim() } }
            .toMap()
        if (values["id"] != ID) {
            return null
        }
        return State(
            version = values["version"].orEmpty(),
            versionCode = values["versionCode"]?.toIntOrNull() ?: 0,
            running = values["tb32.running"] == "1",
            onNextBoot = values["tb32.disable"] != "1",
            tango32On = values["tb32.tango32"] == "1",
            tool = RootTool.of(values["tb32.tool"]),
            offline = values["tb32.offline"].orEmpty().split(',').filterTo(mutableSetOf()) { it.isNotEmpty() },
            sixtyFps = values["tb32.fps"] == FpsLimit.HIGH.toString(),
        )
    }

    /**
     * The module's switch, as module/phone/toggle.sh and the root manager set
     * it: on or off from the next boot. False without a known tool. Blocking.
     */
    fun setOn(tool: RootTool?, on: Boolean): Boolean {
        tool ?: return false
        return RootShell.run("${tool.switchScript(ID, on)} >/dev/null 2>&1") != null
    }

    /** The rate the module gives [packageName]'s windows from its next start; 0 when none was picked. Blocking. */
    fun frameRate(packageName: String): Float =
        RootShell.run("cat '${dataDir(packageName)}/$RATE_FILE' 2>/dev/null")?.trim()?.toFloatOrNull() ?: 0f

    /** Keeps [rate] for [packageName]'s next start; the default needs no file. Blocking. */
    fun setFrameRate(packageName: String, rate: Float): Boolean =
        RootShell.run(frameRateScript(dataDir(packageName), rate)) != null

    /**
     * The choice is a file in the game's own folder, because the game itself
     * reads it (tb32_runtime.cpp) and goes with it when it is removed. It
     * needs the game's user id and its SELinux label, which root's own new
     * files do not get there.
     */
    internal fun frameRateScript(data: String, rate: Float): String =
        if (rate == FrameRates.RATE) "rm -f '$data/$RATE_FILE'" else switchScript(data, RATE_FILE, rate.toInt())

    /**
     * Asphalt 8's 60 fps switch, from the game's next start (FpsLimit.java).
     * Off is written too: that start puts the game's own limit back. Blocking.
     */
    fun setSixtyFps(on: Boolean): Boolean = RootShell.run(sixtyFpsScript(dataDir(FpsLimit.PACKAGE), on)) != null

    internal fun sixtyFpsScript(data: String, on: Boolean): String =
        switchScript(data, FPS_FILE, if (on) FpsLimit.HIGH else FpsLimit.OWN)

    private fun switchScript(data: String, file: String, value: Int): String = """
        cd '$data' || exit 1
        mkdir -p '${file.substringBeforeLast('/')}' && echo $value > '$file' || exit 1
        p='$file'
        while [ "${'$'}p" != . ]; do
          chown "${'$'}(stat -c %u:%g .)" "${'$'}p" && chcon "${'$'}(stat -c %C .)" "${'$'}p" || exit 1
          p=${'$'}(dirname "${'$'}p")
        done
    """.trimIndent()

    private fun dataDir(packageName: String) = "/data/user/${Process.myUid() / 100_000}/$packageName"

    /** Read as a switch (LogSwitch, runtime/src/runtime/log.cpp). */
    private const val RATE_FILE = "files/throwback32/switches/debug.armbat.framerate"
    private const val FPS_FILE = "files/throwback32/switches/debug.armbat.fpslimit"

    /**
     * "Play offline" for the installed app [packageName]: the module takes its
     * network away or gives it back, now and in later boots. False when root is
     * refused, or the module or this Android cannot do it. Blocking.
     */
    fun setOffline(packageName: String, on: Boolean): Boolean =
        RootShell.run("sh $MODULE_DIR/offline.sh ${if (on) "on" else "off"} '$packageName'") != null

    /**
     * The root manager to open for [tool] (null: any tool's), where root is
     * allowed and modules are updated, or null when none is installed.
     * Blocking (labels).
     */
    fun manager(context: Context, tool: RootTool?): Manager? {
        val pm = context.packageManager
        val launchable = pm.getInstalledApplications(0).filter { pm.getLaunchIntentForPackage(it.packageName) != null }
        val (found, name) = RootTool.manager(launchable.map { it.packageName to it.loadLabel(pm) }, tool) ?: return null
        val intent = pm.getLaunchIntentForPackage(name)?.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK) ?: return null
        return Manager(found, intent)
    }

    private fun preferences(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
}

/** One `su` call: the script on stdin, its output back, or null when root is refused or missing. */
object RootShell {
    private const val TIMEOUT_SECONDS = 15L

    fun run(script: String, timeout: Long = TIMEOUT_SECONDS): String? = runCatching {
        val process = ProcessBuilder("su").redirectErrorStream(false).start()
        // stdout is read on its own thread while stderr is dropped, so a full
        // pipe on either side cannot stall the script.
        var output = ""
        val reader = Thread { output = process.inputStream.bufferedReader().readText() }.apply { start() }
        Thread { process.errorStream.copyTo(java.io.OutputStream.nullOutputStream()) }.apply { start() }
        process.outputStream.bufferedWriter().use { it.write(script); it.write("\nexit\n") }
        if (!process.waitFor(timeout, TimeUnit.SECONDS)) {
            process.destroyForcibly()
            return null
        }
        reader.join(TimeUnit.SECONDS.toMillis(TIMEOUT_SECONDS))
        if (process.exitValue() != 0) null else output
    }.getOrNull()
}

/**
 * The crashes the module's watcher kept (module/ksu/crashwatch.sh): one folder
 * per dead process of our zygote whose log or exit record says it crashed,
 * with `meta` (key=value), `exit.txt` (its `dumpsys activity exit-info`
 * record), `log.txt` (its logcat) and, for a native crash, `tombstone.txt`
 * (the head of the platform's tombstone). They become ordinary crash reports
 * here, under the user's crash-report choice, and the folder goes.
 */
object RootCrashes {
    /** Marks the tombstone's lines at the end of a record's log. */
    const val TOMBSTONE = "tombstone: "

    data class Record(
        val dir: String,
        val packageName: String,
        val process: String,
        val pid: Int,
        val startTime: Long,
        val time: Long,
        val exit: CrashReportBuilder.Exit?,
        /** Its logcat, then the tombstone lines that say why ([tombstoneLines]), marked [TOMBSTONE]. */
        val log: List<String>,
    )

    /** Reads the module's records and turns them into reports. Blocking; any process. */
    fun collect(context: Context) {
        val dir = CrashReports.dir(context)
        // The receiver (":report") and the home screen (main) can both collect;
        // a file lock makes the second one wait instead of reporting twice.
        RandomAccessFile(File(dir, "root.lock"), "rw").use { lockFile ->
            lockFile.channel.lock().use {
                val dump = RootShell.run(DUMP) ?: return
                val records = parseDump(dump)
                if (records.isEmpty()) {
                    return
                }
                val off = CrashReports.mode(context) == CrashReports.Mode.OFF
                ArmbatLog.i("CrashReport", "root mode: ${records.size} kept crash(es), reports ${if (off) "off" else "on"}")
                for (record in records) {
                    if (!off) {
                        report(context, record)?.let { CrashReports.deliver(context, it) }
                    }
                }
                RootShell.run(records.joinToString("\n") { "rm -rf '${it.dir}'" })
            }
        }
    }

    private val DUMP = """
        for r in ${RootModule.CRASH_DIR}/*/; do
          [ -f "${'$'}r/meta" ] || continue
          echo "@@record ${'$'}{r%/}"
          cat "${'$'}r/meta"
          echo "@@exit"
          cat "${'$'}r/exit.txt" 2>/dev/null
          # A line of its own, also after a file cut short.
          echo; echo "@@log"
          cat "${'$'}r/log.txt" 2>/dev/null
          echo; echo "@@tombstone"
          cat "${'$'}r/tombstone.txt" 2>/dev/null
          echo
        done
        true
    """.trimIndent()

    /** The records in [DUMP]'s output, oldest first. */
    fun parseDump(text: String): List<Record> {
        val records = ArrayList<Record>()
        var dir: String? = null
        val meta = HashMap<String, String>()
        val exit = ArrayList<String>()
        val log = ArrayList<String>()
        val tombstone = ArrayList<String>()
        var section = ""

        fun flush() {
            val folder = dir ?: return
            val pid = meta["pid"]?.toIntOrNull()
            val packageName = meta["package"].orEmpty()
            if (pid != null && packageName.isNotEmpty()) {
                records += Record(
                    dir = folder,
                    packageName = packageName,
                    process = meta["process"].orEmpty().ifEmpty { packageName },
                    pid = pid,
                    startTime = meta["start"]?.toLongOrNull() ?: 0,
                    time = meta["time"]?.toLongOrNull() ?: 0,
                    exit = exitOf(exit.joinToString("\n"), pid),
                    log = log.toList() + tombstoneLines(tombstone).map { TOMBSTONE + it },
                )
            }
            meta.clear()
            exit.clear()
            log.clear()
            tombstone.clear()
        }

        for (line in text.lineSequence()) {
            when {
                line.startsWith("@@record ") -> {
                    flush()
                    dir = line.removePrefix("@@record ").trim()
                    section = "meta"
                }
                line == "@@exit" -> section = "exit"
                line == "@@log" -> section = "log"
                line == "@@tombstone" -> section = "tombstone"
                section == "meta" -> line.indexOf('=').takeIf { it > 0 }?.let { meta[line.substring(0, it)] = line.substring(it + 1) }
                section == "exit" -> exit += line
                section == "log" -> if (line.isNotEmpty()) log += line
                section == "tombstone" -> tombstone += line
            }
        }
        flush()
        // The folder name starts with the time of death.
        return records.sortedBy { it.time }
    }

    private val TOMBSTONE_KEEP = Regex("""^(?:pid: |signal \d+|Abort message: |Cause: )""")

    /**
     * What a report keeps of a tombstone: the process line, the signal, the
     * abort message (a guest crash under module 0.2.1 puts the runtime's
     * "guest killed by signal ..." line there) and the backtrace of the thread
     * that died. Registers, memory and the other threads stay on the phone.
     */
    fun tombstoneLines(tombstone: List<String>): List<String> {
        val out = ArrayList<String>()
        var inBacktrace = false
        for (raw in tombstone) {
            val line = raw.trim()
            when {
                inBacktrace && line.startsWith("#") -> out += line
                inBacktrace -> break
                line == "backtrace:" -> {
                    out += line
                    inBacktrace = true
                }
                TOMBSTONE_KEEP.containsMatchIn(line) -> out += line
            }
        }
        return out
    }

    private val EXIT_PID = Regex("""\bpid=(\d+)\b""")
    private val EXIT_REASON = Regex("""\breason=(\d+)\b""")
    private val EXIT_STATUS = Regex("""\bstatus=(-?\d+)\b""")
    // ApplicationExitInfo.dump prints " state=<empty|N bytes> trace=<path|null>" after the description.
    private val EXIT_DESCRIPTION = Regex("""\bdescription=(.*?)(?: state=(?:empty|\d+ bytes) trace=\S*)?\s*$""")

    /**
     * The exit record of [pid] in `dumpsys activity exit-info` text (one
     * "ApplicationExitInfo #n:" block per process, its fields as key=value),
     * reduced to what the report uses.
     */
    fun exitOf(text: String, pid: Int): CrashReportBuilder.Exit? {
        val blocks = text.split(Regex("""(?m)^\s*ApplicationExitInfo #"""))
        val block = blocks.firstOrNull { EXIT_PID.find(it)?.groupValues?.get(1)?.toIntOrNull() == pid } ?: return null
        val reason = EXIT_REASON.find(block)?.groupValues?.get(1)?.toIntOrNull() ?: return null
        val status = EXIT_STATUS.find(block)?.groupValues?.get(1)?.toIntOrNull() ?: 0
        val description = block.lineSequence().firstNotNullOfOrNull { EXIT_DESCRIPTION.find(it)?.groupValues?.get(1) }
            ?.trim()?.takeIf { it != "null" }.orEmpty()
        return CrashReportBuilder.Exit(CrashReports.reasonName(reason), status, description)
    }

    /** The report for one record, or null when the builder finds no crash in it. */
    private fun report(context: Context, record: Record): CrashReport? {
        val info = runCatching { context.packageManager.getPackageInfo(record.packageName, 0) }.getOrNull()
        val label = info?.applicationInfo?.loadLabel(context.packageManager)?.toString() ?: record.packageName
        val game = CrashReport.Game(record.packageName, label, info?.versionName.orEmpty())
        return CrashReportBuilder.build(
            id = CrashReports.newId(),
            time = record.time.takeIf { it > 0 } ?: System.currentTimeMillis(),
            session = CrashReportBuilder.Session(
                game,
                record.startTime,
                if (record.process != record.packageName) record.process else "",
            ),
            exit = record.exit,
            logLines = record.log,
            app = CrashReports.appBuild(),
            phone = CrashReports.phone(),
        )?.copy(iconPath = RootApps.iconPath(context, record.packageName))
    }
}

/**
 * Wakes the app when the module's watcher kept a crash: it imports the record
 * at once, so the notification comes while the user still remembers the game.
 * Only a sender holding DUMP (root, the shell) can send it.
 */
class RootCrashReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val pending = goAsync()
        val app = context.applicationContext
        Thread({
            try {
                RootCrashes.collect(app)
            } catch (error: Exception) {
                ArmbatLog.w("CrashReport", "root crash import failed: $error")
            } finally {
                pending.finish()
            }
        }, "root-crashes").start()
    }

    companion object {
        const val ACTION = "dev.throwback32.action.ROOT_CRASH"
    }
}

/** The installed 32-bit apps the module runs, for the root home screen. */
object RootApps {
    data class App(val info: ApkInfo, val lastCrash: Long?)

    /** Every installed 32-bit app ([is32Bit]) with its newest kept crash. Blocking (icons). */
    fun installed(context: Context, reports: List<CrashReport>): List<App> {
        val pm = context.packageManager
        val crashes = reports.groupBy { it.game.packageName }.mapValues { (_, list) -> list.maxOf { it.time } }
        return pm.getInstalledPackages(0)
            .filter { info -> info.applicationInfo?.let(::is32Bit) == true }
            .map { info -> App(describe(context, info), crashes[info.packageName]) }
            .sortedBy { it.info.label.lowercase() }
    }

    /** An installed app as the rows show it. Blocking (icon). */
    fun describe(context: Context, info: PackageInfo): ApkInfo {
        val app = info.applicationInfo!!
        return ApkInfo(
            path = app.sourceDir,
            label = app.loadLabel(context.packageManager).toString(),
            packageName = info.packageName,
            version = info.versionName.orEmpty(),
            sizeBytes = File(app.sourceDir).length(),
            arm32 = emptyList(),
            arm64 = emptyList(),
            iconPath = iconPath(context, info.packageName),
        )
    }

    /**
     * Installed apps whose native libraries are 32-bit ARM only: the package
     * manager names their library folder lib/arm, which it does only for an
     * app whose primary ABI is armeabi-v7a (an app with no native code, or
     * with 64-bit libraries, gets lib/arm64).
     */
    fun is32Bit(app: ApplicationInfo): Boolean = app.nativeLibraryDir?.endsWith("/lib/arm") == true

    /** The app's icon as a PNG in the app's files (the review screen and the rows read a path), or null. */
    fun iconPath(context: Context, packageName: String): String? = runCatching {
        val file = File(File(context.filesDir, "root-icons").apply { mkdirs() }, "$packageName.png")
        val updated = context.packageManager.getPackageInfo(packageName, 0).lastUpdateTime
        if (!file.isFile || file.lastModified() < updated) {
            val bitmap = context.packageManager.getApplicationIcon(packageName).toBitmap(ICON_PX, ICON_PX)
            file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        }
        file.path
    }.getOrNull()

    /** Opens the app; false when it has no launcher activity. */
    fun open(context: Context, packageName: String): Boolean {
        val intent = context.packageManager.getLaunchIntentForPackage(packageName) ?: return false
        return runCatching { context.startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) }.isSuccess
    }

    private const val ICON_PX = 144
}
