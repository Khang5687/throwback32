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
 * by its session ([CrashReports.Session.id]): the platform calls it back when
 * one dies, it reads what the process recorded of its crash, the platform's
 * exit record and the end of that process's log, and keeps a report when any
 * of them says it crashed.
 *
 * A session nobody watched to its end (the process died before its binder got
 * here, or the platform killed this service along with the game) is still a
 * file; [recover] makes its report the next time this service runs.
 */
class CrashWatchService : Service() {
    private val main = Handler(Looper.getMainLooper())

    // Main thread only.
    private val watched = HashMap<String, Pair<IBinder, IBinder.DeathRecipient>>()
    private val working = HashSet<String>()
    private val recovery = Runnable(::recover)

    private val messenger = Messenger(
        Handler(Looper.getMainLooper()) { message ->
            val id = message.data?.getString(KEY_SESSION).orEmpty()
            when (message.what) {
                MSG_WATCH -> watch(id, message.replyTo?.binder)
                MSG_UNWATCH -> {
                    unwatch(id)
                    stopIfIdle()
                }
            }
            true
        },
    )

    override fun onBind(intent: Intent?): IBinder = messenger.binder

    override fun onCreate() {
        super.onCreate()
        recoverSoon()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        recoverSoon()
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        main.removeCallbacks(recovery)
        watched.keys.toList().forEach(::unwatch)
        super.onDestroy()
    }

    private fun recoverSoon() {
        main.removeCallbacks(recovery)
        main.postDelayed(recovery, RECOVER_MS)
    }

    private fun recover() {
        val (ended, running) = CrashReports.sessions(this).filter { it.id !in watched }
            .partition { CrashReports.ended(this, it) }
        ended.forEach { onDied(it.id) }
        // A game's process sends its binder from its main thread, which the
        // game's start can hold for many seconds: a crash in that time is only
        // seen by looking again.
        if (running.isNotEmpty()) recoverSoon() else stopIfIdle()
    }

    private fun watch(id: String, binder: IBinder?) {
        unwatch(id)
        binder ?: return
        val death = IBinder.DeathRecipient { main.post { onDied(id) } }
        try {
            binder.linkToDeath(death, 0)
        } catch (_: RemoteException) {
            // Already gone: the process died between its call and this one.
            onDied(id)
            return
        }
        watched[id] = binder to death
    }

    private fun unwatch(id: String) {
        val (binder, death) = watched.remove(id) ?: return
        runCatching { binder.unlinkToDeath(death, 0) }
    }

    /** Main thread: the report is made on a thread of its own, as the exit record can take a moment to appear. */
    private fun onDied(id: String) {
        watched.remove(id)
        if (!working.add(id)) {
            return
        }
        Thread({
            try {
                report(id)
            } finally {
                main.post {
                    working.remove(id)
                    stopIfIdle()
                }
            }
        }, "crash-report").start()
    }

    private fun report(id: String) {
        val session = CrashReports.readSession(this, id) ?: return
        var exit = CrashReports.exitOf(this, session)
        var tries = 0
        while (exit == null && tries++ < EXIT_TRIES) {
            Thread.sleep(EXIT_WAIT_MS)
            exit = CrashReports.exitOf(this, session)
        }
        val report = if (CrashReports.mode(this) == CrashReports.Mode.OFF) null else CrashReports.build(this, session, exit)
        CrashReports.clearSession(this, id)
        CrashReports.deliver(this, report ?: return)
    }

    /** Main thread: nothing left to watch and no report being made. */
    private fun stopIfIdle() {
        if (watched.isEmpty() && working.isEmpty() && !main.hasCallbacks(recovery)) {
            stopSelf()
        }
    }

    companion object {
        internal const val MSG_WATCH = 1
        internal const val MSG_UNWATCH = 2
        internal const val KEY_SESSION = "session"
        private const val EXIT_TRIES = 10
        private const val EXIT_WAIT_MS = 300L

        private const val RECOVER_MS = 3_000L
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
        val shell = CrashReports.sessions(context)
            .filter { it.key == CrashReports.MAIN && it.game.packageName == packageName }
            .maxByOrNull { it.startTime }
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
        record(CrashReports.recordFile(context, session.id).path)
        val intent = Intent(context, CrashWatchService::class.java)
        lateinit var link: Link
        val connection = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                val messenger = Messenger(service)
                link.service = messenger
                runCatching { messenger.send(message(CrashWatchService.MSG_WATCH, session.id)) }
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
        val id = "$key-${Process.myPid()}"
        record(null)
        CrashReports.clearSession(context, id)
        val link = links.remove(key) ?: return
        link.service?.let { service -> runCatching { service.send(message(CrashWatchService.MSG_UNWATCH, id)) } }
        runCatching { context.unbindService(link.connection) }
    }

    /**
     * Makes the reports of games that crashed when nobody was left to see it.
     * The next game start does it too; the shell calls this when it opens, so
     * the notice does not wait for that.
     */
    fun recover(context: Context) {
        if (CrashReports.sessions(context).any { it.pid != Process.myPid() }) {
            runCatching { context.startService(Intent(context, CrashWatchService::class.java)) }
        }
    }

    /** Where the runtime writes this process's native crash from now on ([CrashRecord]); null turns it off. */
    private fun record(path: String?) {
        // The runtime failed to load: the game does not start either.
        runCatching { nativeRecord(path) }
    }

    private external fun nativeRecord(path: String?)

    private fun message(what: Int, id: String): Message =
        Message.obtain(null, what).apply {
            replyTo = token
            data = Bundle().apply { putString(CrashWatchService.KEY_SESSION, id) }
        }
}
