// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.app.Application
import android.app.ApplicationExitInfo
import androidx.annotation.RequiresApi

/**
 * Where a guest's request to end a process lands, and where it asks what its
 * process is.
 *
 * An archive ends its own process with Process.killProcess(myPid()),
 * System.exit or Runtime.exit/halt. On a device that leaves the platform's
 * "signal 9" and nothing else; here it would also lose the log records still
 * queued, so the last lines a reader sees stop short of the reason. Each call
 * writes what was asked and the guest frames that asked it, waits for the log
 * to reach the disk, then does exactly what the archive asked.
 *
 * The guest's context answers with the archive's package, but the process is
 * the container's. ActivityManager.getHistoricalProcessExitReasons for the
 * archive's package is a question about another app, which the platform
 * refuses without DUMP (Unity asks every frame and SF3 never got past its
 * loading screen); the archive has no recorded exits here, so it gets an empty
 * list. getRunningAppProcesses, Application.getProcessName and
 * Process.myProcessName name this process after the archive's package, so a
 * library that runs its setup only "in the main process" finds it.
 *
 * The process is 64-bit, the guest it runs is not: Process.is64Bit and the
 * LD_LIBRARY_PATH a guest reads describe the 32-bit process the guest is.
 *
 * [GuestDex] redirects the archive's call sites here; the static ones keep their
 * prototype, the instance ones (Runtime, ActivityManager) take the receiver
 * first.
 */
object GuestProcess {

    private const val TAG = "Armbat"
    private const val FRAMES = 10
    private const val LD_LIBRARY_PATH = "LD_LIBRARY_PATH"

    /** The archive's package, set at launch; empty before that. */
    @Volatile
    var guestPackage: String = ""

    /**
     * In a slot process ([GuestSlotService]): the process the archive's manifest
     * names for the service the slot runs (`org.mozilla.fennec_fdroid:tab0`).
     * A library that sets itself up only in the main process (Fenix's
     * Application does) then skips that work there, as on a device. Null in
     * the main process.
     */
    @Volatile
    var guestProcess: String? = null

    /**
     * The guest's 32-bit system library folder: the runtime's sysroot
     * (`<codeCacheDir>/sysroot`, GuestSysroot in runtime/src/bionic), the
     * libc, liblog and platform shims the guest's linker serves for
     * /system/lib. Set with the guest's ABI at launch; null before that.
     */
    @Volatile
    var systemLibraries: String? = null

    /**
     * Process.is64Bit: false. The guest runs on the 32-bit ARM CPU the JIT
     * emulates and Build.SUPPORTED_ABIS already names only that CPU
     * ([GuestLauncher.presentGuestAbi]); the container's own answer, true,
     * contradicts it. SoLoader picks its ABIs as SUPPORTED_ABIS minus those of
     * the other bitness, so the two answers together left none: Facebook
     * unpacked nothing from its armeabi-v7a superpack, and its start died on
     * "couldn't find DSO to load: libbreakpad.so".
     */
    @JvmStatic
    fun is64Bit(): Boolean = false

    /**
     * System.getenv(name). LD_LIBRARY_PATH names [systemLibraries]: once
     * is64Bit is false, SoLoader looks for the system libraries a packed
     * library needs (libc.so, liblog.so) in LD_LIBRARY_PATH, else in
     * /vendor/lib:/system/lib, and a phone without a 32-bit userland has no
     * /system/lib, so each of them would be "not found". The sysroot holds
     * exactly the libraries the guest's linker hands out under those names.
     * Every other name is answered from the process's own environment.
     */
    @JvmStatic
    fun getenv(name: String?): String? {
        if (name == LD_LIBRARY_PATH) {
            systemLibraries?.let { return it }
        }
        return System.getenv(name)
    }

    @JvmStatic
    fun getHistoricalProcessExitReasons(
        manager: ActivityManager,
        packageName: String?,
        pid: Int,
        maxNum: Int,
    ): List<ApplicationExitInfo> {
        if (packageName == null || packageName == guestPackage || packageName == BuildConfig.APPLICATION_ID) {
            return ArrayList()
        }
        return manager.getHistoricalProcessExitReasons(packageName, pid, maxNum)
    }

    @JvmStatic
    fun getRunningAppProcesses(manager: ActivityManager): List<ActivityManager.RunningAppProcessInfo>? {
        val processes = manager.runningAppProcesses ?: return null
        val own = android.os.Process.myPid()
        // Each call unparcels fresh objects, so they are renamed in place.
        for (info in processes) {
            if (info.pid == own) {
                info.processName = guestProcess ?: guestName(info.processName)
                info.pkgList = info.pkgList?.map { guestName(it) }?.toTypedArray()
            }
        }
        return processes
    }

    @JvmStatic
    fun getProcessName(): String? = guestProcess ?: guestName(Application.getProcessName())

    @RequiresApi(33)
    @JvmStatic
    fun myProcessName(): String? = guestProcess ?: guestName(android.os.Process.myProcessName())

    /** [name] with the container's package replaced by the archive's. */
    private fun guestName(name: String?): String? {
        val guest = guestPackage
        val host = BuildConfig.APPLICATION_ID
        return when {
            name == null || guest.isEmpty() -> name
            name == host -> guest
            name.startsWith("$host:") -> guest + name.substring(host.length)
            else -> name
        }
    }

    @JvmStatic
    fun killProcess(pid: Int) {
        record("Process.killProcess($pid)", pid)
        if (pid == android.os.Process.myPid()) {
            native { finishTranslations() }
        }
        android.os.Process.killProcess(pid)
    }

    @JvmStatic
    fun sendSignal(pid: Int, signal: Int) {
        record("Process.sendSignal($pid, $signal)", pid)
        if (pid == android.os.Process.myPid() && signal == android.os.Process.SIGNAL_KILL) {
            native { finishTranslations() }
        }
        android.os.Process.sendSignal(pid, signal)
    }

    @JvmStatic
    fun exit(status: Int) {
        record("System.exit($status)", android.os.Process.myPid())
        native { exiting(status) }
        System.exit(status)
    }

    @JvmStatic
    fun exit(runtime: Runtime, status: Int) {
        record("Runtime.exit($status)", android.os.Process.myPid())
        native { exiting(status) }
        runtime.exit(status)
    }

    @JvmStatic
    fun halt(runtime: Runtime, status: Int) {
        record("Runtime.halt($status)", android.os.Process.myPid())
        native { exiting(status) }
        runtime.halt(status)
    }

    /** Whatever [last] meets, the guest's process ends as it asked. */
    private fun native(last: GuestNatives.() -> Unit) {
        runCatching { GuestNatives.last() }
    }

    private fun record(call: String, pid: Int) {
        val own = pid == android.os.Process.myPid()
        // Frame 0 is record, 1 the helper; the guest's caller starts at 2.
        val frames = Throwable().stackTrace.drop(2).take(FRAMES)
            .joinToString("\n") { "    at $it" }
        val target = if (own) "the guest ends this process" else "the guest signals pid $pid"
        ArmbatLog.w(TAG, "process: $call: $target, from\n$frames")
        ArmbatLog.flush()
    }
}
