// Throwback32 file, GPL-3; see COPYING.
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
 * [GuestDex] redirects the archive's call sites here; the static ones keep their
 * prototype, the instance ones (Runtime, ActivityManager) take the receiver
 * first.
 */
object GuestProcess {

    private const val TAG = "Armbat"
    private const val FRAMES = 10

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
        android.os.Process.killProcess(pid)
    }

    @JvmStatic
    fun sendSignal(pid: Int, signal: Int) {
        record("Process.sendSignal($pid, $signal)", pid)
        android.os.Process.sendSignal(pid, signal)
    }

    @JvmStatic
    fun exit(status: Int) {
        record("System.exit($status)", android.os.Process.myPid())
        System.exit(status)
    }

    @JvmStatic
    fun exit(runtime: Runtime, status: Int) {
        record("Runtime.exit($status)", android.os.Process.myPid())
        runtime.exit(status)
    }

    @JvmStatic
    fun halt(runtime: Runtime, status: Int) {
        record("Runtime.halt($status)", android.os.Process.myPid())
        runtime.halt(status)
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
