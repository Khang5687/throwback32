// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.Process
import android.os.RemoteException

/**
 * Watches the processes a game runs in from the ":report" process, and turns
 * the death of one into a crash report.
 *
 * A guest runs inside the shell's own process, and a service its manifest puts
 * in a process of its own runs in a slot process (GuestSlotService); when
 * either crashes, nothing in it is left to write the report. This service
 * lives in another process and holds a binder of each watched process, keyed
 * by its session ([CrashReports.Session.key]): the platform calls it back when
 * one dies, it reads the platform's exit record and the end of that process's
 * log, and keeps a report when either says it crashed.
 */
class CrashWatchService : Service() {
    private val main = Handler(Looper.getMainLooper())

    // Main thread only.
    private val watched = HashMap<String, Pair<IBinder, IBinder.DeathRecipient>>()
    private var working = 0

    private val messenger = Messenger(
        Handler(Looper.getMainLooper()) { message ->
            val key = message.data?.getString(KEY_SESSION) ?: CrashReports.MAIN
            when (message.what) {
                MSG_WATCH -> watch(key, message.replyTo?.binder)
                MSG_UNWATCH -> {
                    unwatch(key)
                    stopIfIdle()
                }
            }
            true
        },
    )

    override fun onBind(intent: Intent?): IBinder = messenger.binder

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int = START_NOT_STICKY

    override fun onDestroy() {
        watched.keys.toList().forEach(::unwatch)
        super.onDestroy()
    }

    private fun watch(key: String, binder: IBinder?) {
        unwatch(key)
        binder ?: return
        val death = IBinder.DeathRecipient { main.post { onDied(key) } }
        try {
            binder.linkToDeath(death, 0)
        } catch (_: RemoteException) {
            // Already gone: the process died between its call and this one.
            onDied(key)
            return
        }
        watched[key] = binder to death
    }

    private fun unwatch(key: String) {
        val (binder, death) = watched.remove(key) ?: return
        runCatching { binder.unlinkToDeath(death, 0) }
    }

    /** Main thread: the report is made on a thread of its own, as the exit record can take a moment to appear. */
    private fun onDied(key: String) {
        watched.remove(key)
        working++
        Thread({
            try {
                report(key)
            } finally {
                main.post {
                    working--
                    stopIfIdle()
                }
            }
        }, "crash-report").start()
    }

    private fun report(key: String) {
        val session = CrashReports.readSession(this, key) ?: return
        var exit = CrashReports.exitOf(this, session.pid)
        var tries = 0
        while (exit == null && tries++ < EXIT_TRIES) {
            Thread.sleep(EXIT_WAIT_MS)
            exit = CrashReports.exitOf(this, session.pid)
        }
        CrashReports.clearSession(this, key)
        val mode = CrashReports.mode(this)
        if (mode == CrashReports.Mode.OFF) {
            return
        }
        val report = CrashReports.build(this, session, exit) ?: return
        CrashReports.save(this, report)
        val shown = if (mode == CrashReports.Mode.AUTO) {
            CrashReports.send(this, report).getOrElse { report }
        } else {
            report
        }
        // Without notifications the user would never hear of the report;
        // the shell asks for them the next time it is on screen.
        if (!CrashReports.notificationsAllowed(this)) {
            CrashReports.markPending(this, report.id)
        }
        CrashReports.notify(this, shown)
    }

    /** Main thread: nothing left to watch and no report being made. */
    private fun stopIfIdle() {
        if (watched.isEmpty() && working == 0) {
            stopSelf()
        }
    }

    companion object {
        internal const val MSG_WATCH = 1
        internal const val MSG_UNWATCH = 2
        internal const val KEY_SESSION = "session"
        private const val EXIT_TRIES = 10
        private const val EXIT_WAIT_MS = 300L
    }
}

/**
 * A watched process's side of [CrashWatchService]: [begin] when a game
 * starts in the shell, [beginSlot] when a slot process boots one of its
 * services, [end] when that process ends on purpose (a close is no crash).
 * Main thread only.
 */
object CrashWatch {
    private class Link(val connection: ServiceConnection) {
        var service: Messenger? = null
    }

    private val links = HashMap<String, Link>()

    // The binder the watcher links to: it lives exactly as long as this process.
    private val token by lazy { Messenger(Handler(Looper.getMainLooper())) }

    fun begin(context: Context, app: ApkInfo) {
        watch(
            context,
            CrashReports.Session(
                key = CrashReports.MAIN,
                pid = Process.myPid(),
                game = CrashReport.Game(app.packageName, app.label, app.version),
                iconPath = app.iconPath,
                startTime = System.currentTimeMillis(),
                logPath = ArmbatLog.path(),
            ),
        )
    }

    /**
     * This slot process ([key], e.g. "slot3") boots [packageName]'s process
     * [process]. The game's name and icon come from the shell's session: a
     * slot only ever runs a part of the game the shell started.
     */
    fun beginSlot(context: Context, key: String, packageName: String, process: String) {
        val shell = CrashReports.readSession(context, CrashReports.MAIN)?.takeIf { it.game.packageName == packageName }
        watch(
            context,
            CrashReports.Session(
                key = key,
                pid = Process.myPid(),
                game = shell?.game ?: CrashReport.Game(packageName, packageName, ""),
                iconPath = shell?.iconPath,
                startTime = System.currentTimeMillis(),
                logPath = ArmbatLog.path(),
                process = process,
            ),
        )
    }

    private fun watch(context: Context, session: CrashReports.Session) {
        end(context, session.key)
        if (CrashReports.mode(context) == CrashReports.Mode.OFF) {
            return
        }
        CrashReports.writeSession(context, session)
        val intent = Intent(context, CrashWatchService::class.java)
        lateinit var link: Link
        val connection = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                val messenger = Messenger(service)
                link.service = messenger
                runCatching { messenger.send(message(CrashWatchService.MSG_WATCH, session.key)) }
            }

            override fun onServiceDisconnected(name: ComponentName?) {
                link.service = null
            }
        }
        link = Link(connection)
        runCatching {
            context.bindService(intent, connection, Context.BIND_AUTO_CREATE)
            links[session.key] = link
        }.onFailure { ArmbatLog.w("CrashReport", "watch of ${session.key} not started: $it") }
        // Started as well as bound: when this process dies its binding goes
        // with it, and the watcher has to outlive that to write the report.
        // A start from the background is refused; the binding still watches.
        runCatching { context.startService(intent) }
            .onFailure { ArmbatLog.w("CrashReport", "watcher not started for ${session.key}: $it") }
    }

    fun end(context: Context, key: String = CrashReports.MAIN) {
        CrashReports.clearSession(context, key)
        val link = links.remove(key) ?: return
        link.service?.let { service -> runCatching { service.send(message(CrashWatchService.MSG_UNWATCH, key)) } }
        runCatching { context.unbindService(link.connection) }
    }

    private fun message(what: Int, key: String): Message =
        Message.obtain(null, what).apply {
            replyTo = token
            data = Bundle().apply { putString(CrashWatchService.KEY_SESSION, key) }
        }
}
