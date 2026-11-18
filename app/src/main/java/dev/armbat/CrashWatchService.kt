// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.Process
import android.os.RemoteException

/**
 * Watches the process a game runs in from the ":report" process, and turns
 * its death into a crash report.
 *
 * A guest runs inside the shell's own process, so when it crashes nothing in
 * that process is left to write the report. This service lives in another
 * process and holds a binder of the shell's: the platform calls it back when
 * the shell's process dies, it reads the platform's exit record and the end
 * of the run's log, and keeps a report when either says the game crashed.
 */
class CrashWatchService : Service() {
    private var watched: IBinder? = null
    private var recipient: IBinder.DeathRecipient? = null

    private val messenger = Messenger(
        Handler(Looper.getMainLooper()) { message ->
            if (message.what == MSG_WATCH) {
                watch(message.replyTo?.binder)
            }
            true
        },
    )

    override fun onBind(intent: Intent?): IBinder = messenger.binder

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int = START_NOT_STICKY

    override fun onDestroy() {
        unwatch()
        super.onDestroy()
    }

    private fun watch(binder: IBinder?) {
        unwatch()
        binder ?: return
        val death = IBinder.DeathRecipient { Thread({ onShellDied() }, "crash-report").start() }
        try {
            binder.linkToDeath(death, 0)
        } catch (_: RemoteException) {
            // Already gone: the shell died between its call and this one.
            Thread({ onShellDied() }, "crash-report").start()
            return
        }
        watched = binder
        recipient = death
    }

    private fun unwatch() {
        val binder = watched ?: return
        recipient?.let { runCatching { binder.unlinkToDeath(it, 0) } }
        watched = null
        recipient = null
    }

    /** Runs on its own thread: the exit record can take a moment to appear. */
    private fun onShellDied() {
        try {
            val session = CrashReports.readSession(this) ?: return
            var exit = CrashReports.exitOf(this, session.pid)
            var tries = 0
            while (exit == null && tries++ < EXIT_TRIES) {
                Thread.sleep(EXIT_WAIT_MS)
                exit = CrashReports.exitOf(this, session.pid)
            }
            CrashReports.clearSession(this)
            val mode = CrashReports.mode(this)
            if (mode == CrashReports.Mode.OFF) {
                return
            }
            val report = CrashReports.build(this, session, exit) ?: return
            CrashReports.save(this, report)
            // "Send automatically" without a server is "ask": the report
            // waits for the user instead of failing quietly.
            val shown = if (mode == CrashReports.Mode.AUTO && CrashReports.canSend) {
                CrashReports.send(this, report).getOrElse { report }
            } else {
                report
            }
            CrashReports.notify(this, shown)
        } finally {
            Handler(Looper.getMainLooper()).post { stopSelf() }
        }
    }

    companion object {
        internal const val MSG_WATCH = 1
        private const val EXIT_TRIES = 10
        private const val EXIT_WAIT_MS = 300L
    }
}

/**
 * The shell's side of [CrashWatchService]: [begin] when a game starts,
 * [end] when it closes on its own.
 */
object CrashWatch {
    private var connection: ServiceConnection? = null

    // The binder the watcher links to: it lives exactly as long as this process.
    private val token by lazy { Messenger(Handler(Looper.getMainLooper())) }

    fun begin(context: Context, app: ApkInfo) {
        end(context)
        if (CrashReports.mode(context) == CrashReports.Mode.OFF) {
            return
        }
        CrashReports.writeSession(
            context,
            CrashReports.Session(
                pid = Process.myPid(),
                game = CrashReport.Game(app.packageName, app.label, app.version),
                iconPath = app.iconPath,
                startTime = System.currentTimeMillis(),
                logPath = ArmbatLog.path(),
            ),
        )
        val intent = Intent(context, CrashWatchService::class.java)
        val bound = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                val message = Message.obtain(null, CrashWatchService.MSG_WATCH).apply { replyTo = token }
                runCatching { Messenger(service).send(message) }
            }

            override fun onServiceDisconnected(name: ComponentName?) = Unit
        }
        // Started as well as bound: when this process dies its binding goes
        // with it, and the watcher has to outlive that to write the report.
        runCatching {
            context.startService(intent)
            context.bindService(intent, bound, Context.BIND_AUTO_CREATE)
            connection = bound
        }.onFailure { ArmbatLog.w("CrashReport", "watch not started: $it") }
    }

    fun end(context: Context) {
        val bound = connection ?: return
        connection = null
        CrashReports.clearSession(context)
        runCatching {
            context.unbindService(bound)
            context.stopService(Intent(context, CrashWatchService::class.java))
        }
    }
}
