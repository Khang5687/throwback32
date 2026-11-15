// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

/**
 * Where a guest's request to end a process lands.
 *
 * An archive ends its own process with Process.killProcess(myPid()),
 * System.exit or Runtime.exit/halt. On a device that leaves the platform's
 * "signal 9" and nothing else; here it would also lose the log records still
 * queued, so the last lines a reader sees stop short of the reason. Each call
 * writes what was asked and the guest frames that asked it, waits for the log
 * to reach the disk, then does exactly what the archive asked.
 *
 * [GuestDex] redirects the archive's call sites here; the static ones keep their
 * prototype, Runtime's take the receiver first.
 */
object GuestProcess {

    private const val TAG = "Armbat"
    private const val FRAMES = 10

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
