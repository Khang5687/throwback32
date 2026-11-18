// Modified for Throwback32: GuestStorage.init runs first, so the log can use the debug-only tree; getAssets() answers with the guest's assets once a guest runs; a guest service slot process logs to its own file; the dex store's process and the crash report process start nothing.
package dev.armbat

import android.app.Application
import android.content.res.AssetManager

/**
 * Starts the log before anything else in the process.
 *
 * An activity cannot do it: the container's native library is loaded from a
 * worker thread during a launch, and a record written before the file exists
 * only reaches logcat. Starting here means the file begins with the process, so
 * the first thing a reader sees is the header rather than a launch halfway
 * through.
 *
 * A Java crash is also a crash of the whole run, and ART's default handler
 * prints it to stderr, which a zygote child does not keep. It goes through the
 * same file, right after the native records that led to it.
 */
class ArmbatApp : Application() {

    override fun onCreate() {
        super.onCreate()
        // The dex store's process (GuestDexStoreProvider) only serves files
        // to another build, and the crash report process (CrashWatchService)
        // reads the log of the run that just ended. Starting the log in either
        // would begin "current.log" again over that run.
        val process = Application.getProcessName()
        if (process.endsWith(DEX_STORE_PROCESS) || process.endsWith(REPORT_PROCESS)) {
            return
        }
        GuestStorage.init(this)
        ArmbatLog.init(this, GuestSlotService.logStem(Application.getProcessName()) ?: "current")
		GuestDexRuntime.initialize(this)
        installCrashHandler()
        GuestPendingIntents.host = this
    }

    /**
     * Once a guest runs, the process's assets are the guest's (see
     * [ApkResources.processAssets]); before that, the container's own.
     */
    override fun getAssets(): AssetManager = guestAssets ?: super.getAssets()

    companion object {
        private const val DEX_STORE_PROCESS = ":dexstore"
        private const val REPORT_PROCESS = ":report"

        @Volatile
        var guestAssets: AssetManager? = null
    }

    private fun installCrashHandler() {
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, error ->
            ArmbatLog.e("Java", "uncaught in ${thread.name}", error)
            ArmbatLog.flush()
            if (previous != null) {
                previous.uncaughtException(thread, error)
            } else {
                android.os.Process.killProcess(android.os.Process.myPid())
            }
        }
    }
}
