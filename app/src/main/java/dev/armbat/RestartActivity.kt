// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.os.Binder
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Parcel
import android.os.Process
import android.os.RemoteException
import androidx.core.content.IntentCompat

/**
 * Starts the container again in a new process: a guest world ends only with
 * the process it lives in, and only an application with an activity on screen
 * may start one. So this empty screen, in the process of the crash watcher,
 * takes over: the container sees that it is covered, ends its archive the
 * normal way and dies, and [NEXT] is started then. The archive's last callbacks
 * may take long and may be writing a save, so only a container that is still
 * there after [WAIT_MS] is taken for hung. It is then asked to write what its
 * preferences still hold and to end ([EndBinder]), and killed from here only
 * when that brings nothing either.
 */
class RestartActivity : Activity() {
    private val main = Handler(Looper.getMainLooper())

    // Kept: a death is only reported while someone holds the binder.
    private var old: IBinder? = null
    private var gone = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val next = IntentCompat.getParcelableExtra(intent, NEXT, Intent::class.java)
        val token = intent.extras?.getBinder(TOKEN)
        if (savedInstanceState != null || next == null || token == null) {
            finish()
            return
        }
        old = token
        val pid = intent.getIntExtra(PID, 0)
        try {
            token.linkToDeath({ main.post { go(next) } }, 0)
            main.postDelayed({ askToEnd(token, pid) }, WAIT_MS)
        } catch (_: RemoteException) {
            go(next)
        }
    }

    // The old process may still be on its way out: leaving now would show a
    // library whose taps do nothing.
    @Deprecated("The manifest keeps this activity on the old back callback")
    @Suppress("MissingSuperCall")
    override fun onBackPressed() = Unit

    private fun askToEnd(token: IBinder, pid: Int) {
        if (gone) {
            return
        }
        val asked = Parcel.obtain()
        try {
            token.transact(EndBinder.END, asked, null, IBinder.FLAG_ONEWAY)
        } catch (_: RemoteException) {
            // Dead: its death is on its way here.
        } finally {
            asked.recycle()
        }
        main.postDelayed({ if (!gone) Process.killProcess(pid) }, END_WAIT_MS)
    }

    private fun go(next: Intent) {
        if (gone) {
            return
        }
        gone = true
        // A service of the old game in a slot process must not outlive it.
        SavedTranslations.stopGameProcesses(this)
        startActivity(next.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK))
        finish()
    }

    /** Works while the main thread hangs: a binder thread flushes and ends the process. */
    private class EndBinder : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            if (code != END) {
                return super.onTransact(code, data, reply, flags)
            }
            ArmbatLog.w("Armbat", "restart: the game's last callbacks hang, the process ends")
            GuestLauncher.flushPreferences()
            ArmbatLog.flush()
            Process.killProcess(Process.myPid())
            return true
        }

        companion object {
            const val END = FIRST_CALL_TRANSACTION
        }
    }

    companion object {
        private const val NEXT = "next"
        private const val TOKEN = "token"
        private const val PID = "pid"
        private const val WAIT_MS = 20_000L

        // More than GuestLauncher.flushPreferences may take.
        private const val END_WAIT_MS = 10_000L

        // Lives exactly as long as this process.
        private val token by lazy { EndBinder() }

        /** The start of this screen that ends the calling process and then starts [next]. */
        fun intent(context: Context, next: Intent): Intent =
            Intent(context, RestartActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_NO_ANIMATION)
                .putExtras(
                    Bundle().apply {
                        putParcelable(NEXT, next)
                        putBinder(TOKEN, token)
                        putInt(PID, Process.myPid())
                    },
                )
    }
}
