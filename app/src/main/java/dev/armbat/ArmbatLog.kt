// Modified for Throwback32: debug builds log to the app's external files dir and also keep this process's logcat there, with the captures of the last earlier processes; each start records how the previous process ended; a slot process logs to its own <slotN>.log and skips the previous-exit line; switch() reads the same switch files as the native LogSwitch (Java calls it switchValue, `switch` being a Java keyword).
package dev.armbat

import android.content.Context
import android.util.Log
import java.io.File

/**
 * The application's one log.
 *
 * Everything goes through the native logger: it timestamps a record, keeps the
 * thread name, writes it to a file and mirrors it to logcat. The Java side has
 * no writer of its own because two clocks and two formats in one session are
 * exactly what makes a log hard to read.
 *
 * The file lives in the shared tree (`/sdcard/armbat/logs/current.log`) so it
 * can be pulled with adb or a file manager without root, and falls back to the
 * private directory while all-files access is missing. Records older than the
 * rotation window are dropped by the native side.
 *
 * The levels mirror [armbat::LogLevel] in `runtime/include/armbat/log.h`.
 */
object ArmbatLog {

    const val TRACE = 0
    const val DEBUG = 1
    const val INFO = 2
    const val WARN = 3
    const val ERROR = 4
    const val OFF = 5

    /** The levels the settings screen offers, loudest first: the useful default is near the top. */
    val LEVELS = listOf(OFF, ERROR, WARN, INFO, DEBUG, TRACE)

    private const val PREFS = "armbat.log"
    private const val KEY_LEVEL = "level"

    private var context: Context? = null

    /** Set once [init] has run; a second call is a no-op. */
    private var installed = false

    /** Whether the native writer accepted the directory and owns the file. */
    private var native = false

    /** The directory the log is written to, once [init] has run. */
    private var logDirectory: File? = null

    /**
     * Starts the native logger. Called from [ArmbatApp] before any activity, so
     * a launch is in the file from its first line.
     *
     * [stem] names the file: `current` for the main process, the slot's name
     * (`slot3`) for a guest service slot, which runs beside the main process
     * and must not rotate its file.
     *
     * Logging keeps working when this fails: records then go straight to logcat
     * through the platform, which is what the application did before.
     */
    fun init(context: Context, stem: String = MAIN_STEM) {
        if (installed) {
            return
        }
        installed = true
        this.context = context.applicationContext
        val directory = directory(context)
        logDirectory = directory
        if (BuildConfig.DEBUG) {
            captureLogcat(directory)
        }
        native = runCatching {
            System.loadLibrary("armbat_jni")
            nativeStart(directory.absolutePath, stem)
        }.getOrDefault(false)
        if (!native) {
            Log.w("Armbat", "log: file logging unavailable, logcat only")
            return
        }
        // The stored choice wins over the built-in default. `debug.armbat.log`
        // stays the developer override when nothing was ever chosen here.
        val stored = preferences()?.getInt(KEY_LEVEL, -1) ?: -1
        if (stored in LEVELS) {
            nativeSetLevel(stored)
        }
        // The platform's last exit is the package's, which a slot would report
        // a second time next to the main process's own line.
        if (stem == MAIN_STEM) {
            logPreviousExit(context)
        }
    }

    /**
     * How the last process of this package ended, as the platform recorded it.
     *
     * A guest that ends its own process, or one the system kills, takes its
     * queued records with it; the platform keeps the reason, so the next start
     * writes it at the top of its own log. A death [GuestProcess] already
     * logged shows up here a second time, from the platform's side.
     */
    private fun logPreviousExit(context: Context) {
        val manager = context.getSystemService(android.app.ActivityManager::class.java) ?: return
        val last = runCatching {
            manager.getHistoricalProcessExitReasons(context.packageName, 0, 1).firstOrNull()
        }.getOrNull() ?: return
        val reason = when (last.reason) {
            android.app.ApplicationExitInfo.REASON_EXIT_SELF -> "exit-self"
            android.app.ApplicationExitInfo.REASON_SIGNALED -> "signaled"
            android.app.ApplicationExitInfo.REASON_LOW_MEMORY -> "low-memory"
            android.app.ApplicationExitInfo.REASON_CRASH -> "crash"
            android.app.ApplicationExitInfo.REASON_CRASH_NATIVE -> "crash-native"
            android.app.ApplicationExitInfo.REASON_ANR -> "anr"
            android.app.ApplicationExitInfo.REASON_INITIALIZATION_FAILURE -> "init-failure"
            android.app.ApplicationExitInfo.REASON_PERMISSION_CHANGE -> "permission-change"
            android.app.ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE -> "excessive-resource"
            android.app.ApplicationExitInfo.REASON_USER_REQUESTED -> "user-requested"
            android.app.ApplicationExitInfo.REASON_USER_STOPPED -> "user-stopped"
            android.app.ApplicationExitInfo.REASON_DEPENDENCY_DIED -> "dependency-died"
            android.app.ApplicationExitInfo.REASON_OTHER -> "other"
            else -> "unknown(${last.reason})"
        }
        val time = java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", java.util.Locale.US)
            .format(java.util.Date(last.timestamp))
        i(
            "Armbat",
            "process: previous pid ${last.pid} ended at $time: $reason status=${last.status} " +
                "importance=${last.importance} description=${last.description}",
        )
    }

    /** The level in force, for the settings screen and for the summary line. */
    fun level(): Int {
        if (native) {
            val value = runCatching { nativeLevel() }.getOrDefault(INFO)
            return if (value in LEVELS) value else INFO
        }
        return preferences()?.getInt(KEY_LEVEL, INFO) ?: INFO
    }

    /**
     * Applies a level to the file and to logcat, and remembers it for the next
     * start. It is a setting, not a debugging switch: a user who wants quiet
     * logs should not have to plug the device in to get them.
     */
    fun setLevel(level: Int) {
        if (level !in LEVELS) {
            return
        }
        preferences()?.edit()?.putInt(KEY_LEVEL, level)?.apply()
        if (native) {
            runCatching { nativeSetLevel(level) }
        }
        i("Armbat", "log level: ${nameOf(level)}")
    }

    private fun preferences(): android.content.SharedPreferences? =
        context?.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    /**
     * The directory a run is written to. The shared tree is the useful place:
     * `adb pull /sdcard/armbat/logs` needs no root and no `run-as`. The
     * all-files permission is not trusted as a flag -- it is checked by writing
     * a probe file, because the flag and the mount can disagree right after the
     * grant -- and the private directory is the fallback.
     *
     * Debug builds write to the container's own external files dir first
     * (/sdcard/Android/data/<container>/files/logs): the platform creates it for
     * the container, adb can pull it, and it needs no grant.
     */
    private fun directory(context: Context): File {
        val candidates = listOfNotNull(
            if (BuildConfig.DEBUG) runCatching { context.getExternalFilesDir("logs") }.getOrNull() else null,
            runCatching { File(GuestStorage.root(), "logs") }.getOrNull(),
            File(context.filesDir, "logs"),
        )
        for (candidate in candidates) {
            val usable = runCatching {
                candidate.mkdirs()
                File(candidate, ".probe").writeText("")
            }.isSuccess
            if (usable) {
                return candidate
            }
        }
        return candidates.last()
    }

    /**
     * A debugging switch, read like the native `LogSwitch`: the file
     * `<log directory>/switches/<name>` (adb can push it, no root, then
     * `chmod 666` it: a file adb makes there is shell:ext_data_rw 0660, which
     * the app cannot read), its first
     * word, or "1" when it is empty; null when there is no such file.
     */
    @JvmStatic
    @JvmName("switchValue")
    fun switch(name: String): String? {
        val file = File(logDirectory ?: return null, "switches/$name")
        val text = runCatching { file.readText() }.getOrNull() ?: return null
        return text.trim().split(Regex("\\s+")).first().ifEmpty { "1" }
    }

    /**
     * Debug only: copies this process's logcat into `logcat-<pid>.txt` next to
     * the log. A guest's Java half calls android.util.Log directly, so its lines
     * reach logcat but not the native writer; a phone whose logcat is busy or
     * filtered still leaves them in the file. The reader is a child process and
     * ends with this one. Only the captures of the last [KEPT_CAPTURES] earlier
     * processes are kept: as many as the log keeps rotated files, plus one per
     * slot process; every start used to add one for good.
     */
    private fun captureLogcat(directory: File) {
        val pid = android.os.Process.myPid()
        runCatching {
            directory.listFiles { file -> file.name.matches(CAPTURE) }.orEmpty()
                .groupBy { it.name.substringBeforeLast('.') }.values
                .sortedByDescending { files -> files.maxOf { it.lastModified() } }
                .drop(KEPT_CAPTURES)
                .flatten()
                .forEach { it.delete() }
        }
        runCatching {
            ProcessBuilder(
                "logcat", "-v", "threadtime", "--pid", pid.toString(),
                "-f", File(directory, "logcat-$pid.txt").absolutePath,
            ).redirectErrorStream(true).redirectOutput(File(directory, "logcat-$pid.err")).start()
        }.onFailure { Log.w("Armbat", "log: logcat capture failed: $it") }
    }

    private const val MAIN_STEM = "current"
    private const val KEPT_CAPTURES = 4 + GuestSlotService.SLOTS
    private val CAPTURE = Regex("logcat-\\d+\\.(txt|err)")

    /** Where the records are going, or an empty string while the file is off. */
    fun path(): String = runCatching { nativePath() }.getOrDefault("")

    /** Blocks until everything queued is on disk; used before a crash exits. */
    fun flush() {
        if (native) {
            runCatching { nativeFlush() }
        }
    }

    fun v(tag: String, message: String) = write(TRACE, tag, message)

    fun d(tag: String, message: String) = write(DEBUG, tag, message)

    fun i(tag: String, message: String) = write(INFO, tag, message)

    fun w(tag: String, message: String) = write(WARN, tag, message)

    fun w(tag: String, message: String, error: Throwable) = write(WARN, tag, describe(message, error))

    fun e(tag: String, message: String) = write(ERROR, tag, message)

    fun e(tag: String, message: String, error: Throwable) = write(ERROR, tag, describe(message, error))

    private fun describe(message: String, error: Throwable): String {
        val text = StringBuilder(message)
        text.append("\n").append(Log.getStackTraceString(error))
        return text.toString()
    }

    private fun write(level: Int, tag: String, message: String) {
        if (message.isEmpty()) {
            return
        }
        if (native) {
            runCatching { nativeWrite(level, tag, message) }
            return
        }
        Log.println(priority(level), tag, message)
    }

    private fun priority(level: Int): Int = when (level) {
        TRACE -> Log.VERBOSE
        DEBUG -> Log.DEBUG
        WARN -> Log.WARN
        ERROR -> Log.ASSERT
        else -> Log.INFO
    }

    /** The name that goes into the log itself; the screen shows localized text. */
    private fun nameOf(level: Int): String = when (level) {
        TRACE -> "trace"
        DEBUG -> "debug"
        WARN -> "warn"
        ERROR -> "error"
        OFF -> "off"
        else -> "info"
    }

    private external fun nativeStart(directory: String, stem: String): Boolean

    private external fun nativeWrite(level: Int, tag: String, message: String)

    private external fun nativeFlush()

    private external fun nativePath(): String

    private external fun nativeSetLevel(level: Int)

    private external fun nativeLevel(): Int
}
