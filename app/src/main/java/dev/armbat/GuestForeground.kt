// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationManager
import android.app.Service
import android.content.ComponentName
import android.os.Handler
import android.os.Looper
import android.os.SystemClock

/**
 * Which of the archive's services are in the foreground.
 *
 * startForeground and stopForeground are calls on the activity manager a
 * service was given (see [GuestServices]); the platform has no record of the
 * archive's service, so what they mean is kept here: the service's
 * notification is shown and taken away as on a phone, and [any] tells the
 * launcher that the archive still works without a screen
 * ([GuestBackground]).
 *
 * The process itself is kept in the foreground by the container's own
 * [GuestService], so the notification is an ordinary ongoing one.
 */
internal class GuestForeground(
    private val manager: () -> NotificationManager? = {
        GuestPendingIntents.host?.getSystemService(NotificationManager::class.java)
    },
) {
    private class State(var id: Int, var foreground: Boolean)

    private val states = HashMap<ComponentName, State>()

    // startForegroundService promises a startForeground: when each was made.
    private val promised = HashMap<ComponentName, Long>()

    /** Runs, on whatever thread made the call, when a service came or left. */
    @Volatile
    var changed: () -> Unit = {}

    /** Whether a service of the archive is in the foreground, or has just been started to be. */
    fun any(): Boolean = synchronized(states) {
        states.values.any { it.foreground } ||
            promised.values.any { SystemClock.uptimeMillis() - it < PROMISE_MS }
    }

    /** Context.startForegroundService for [component]. */
    fun promise(component: ComponentName) {
        synchronized(states) {
            if (states[component]?.foreground != true) {
                promised[component] = SystemClock.uptimeMillis()
            }
        }
    }

    /**
     * IActivityManager.setServiceForeground, which both calls end in: a
     * notification with an id puts [component] in the foreground; id 0 takes
     * it out, and [flags] say what becomes of the notification.
     */
    fun set(component: ComponentName, id: Int, notification: Notification?, flags: Int) {
        val manager = manager()
        if (id != 0) {
            // What Service.startForeground throws from the platform.
            requireNotNull(notification) { "null notification" }
            val old = synchronized(states) {
                promised.remove(component)
                val old = states[component]?.id ?: 0
                states[component] = State(id, true)
                old
            }
            if (old != 0 && old != id) {
                manager?.let { GuestNotifications.cancel(it, old) }
            }
            notification.flags = notification.flags or Notification.FLAG_ONGOING_EVENT
            manager?.let { GuestNotifications.notify(it, id, notification) }
            ArmbatLog.i(TAG, "service: ${component.className} in the foreground, notification $id")
        } else {
            val state = synchronized(states) {
                promised.remove(component)
                states[component]?.also {
                    it.foreground = false
                    if (flags != 0) states.remove(component)
                }
            } ?: return
            // Without a flag (stopForeground(false)) the notification stays
            // until the service ends; detached, it is the archive's own.
            if ((flags and Service.STOP_FOREGROUND_REMOVE) != 0) {
                manager?.let { GuestNotifications.cancel(it, state.id) }
            }
            ArmbatLog.i(TAG, "service: ${component.className} left the foreground")
        }
        changed()
    }

    /** The service was destroyed: its notification goes with it. */
    fun ended(component: ComponentName) {
        val state = synchronized(states) {
            promised.remove(component)
            states.remove(component)
        } ?: return
        manager()?.let { GuestNotifications.cancel(it, state.id) }
        changed()
    }

    private companion object {
        const val TAG = "Armbat"

        // How long the platform waits for the promised startForeground.
        const val PROMISE_MS = 10_000L
    }
}

/**
 * An archive that goes on without a screen.
 *
 * On a phone a player closes its last activity and its foreground service
 * plays on; the container ended the process half a second after that activity
 * (VLC opening a sound file: StartActivity finishes, its services start, and
 * "guest world ends with the process"). While a service of the archive is in
 * the foreground the session is kept and the container's task goes to the
 * back, which is what the player sees on a phone.
 *
 * Once no service is in the foreground the platform leaves an application in
 * the background a minute before it stops its services
 * (ActivityManagerConstants.BACKGROUND_SETTLE_TIME): a paused player that is
 * resumed from its notification in that time goes on. After it the session
 * ends as it always did.
 *
 * Main thread only, except [changed].
 */
internal class GuestBackground(
    private val foreground: GuestForeground,
    /** Whether the archive still has no activity. */
    private val screenless: () -> Boolean,
    /** Puts the container's task behind the others; false when it cannot. */
    private val hide: () -> Boolean,
) {
    private val main = Handler(Looper.getMainLooper())
    private var end: (() -> Unit)? = null

    private val ending = Runnable {
        val finish = end ?: return@Runnable
        if (!screenless()) {
            // An activity came back; the next last one asks again.
            end = null
        } else if (foreground.any()) {
            watch()
        } else {
            ArmbatLog.i(TAG, "guest background: no foreground service for ${SETTLE_MS / 1000} s, the session ends")
            end = null
            finish()
        }
    }

    init {
        foreground.changed = { main.post { if (end != null) watch() } }
    }

    /**
     * The archive's last activity is gone. True when the archive goes on
     * without one; [finish] then runs once it no longer does.
     */
    fun keep(finish: () -> Unit): Boolean {
        if (!foreground.any() || !hide()) {
            return false
        }
        ArmbatLog.i(TAG, "guest background: a foreground service runs on, the archive keeps its session")
        end = finish
        watch()
        return true
    }

    /**
     * The player came back to the container. True when the archive ran on
     * without a screen and has to be given one: its launcher activity, as a
     * tap on its icon does on a phone.
     */
    fun returned(): Boolean {
        if (end == null) {
            return false
        }
        forget()
        return screenless()
    }

    /** The session ended some other way: nothing is left to end or to open. */
    fun forget() {
        end = null
        main.removeCallbacks(ending)
    }

    // Counts the minute from the last change, also while a service is in the
    // foreground: the runnable looks again then, so a promise that is never
    // kept ends too.
    private fun watch() {
        main.removeCallbacks(ending)
        main.postDelayed(ending, SETTLE_MS)
    }

    internal companion object {
        private const val TAG = "Armbat"
        internal const val SETTLE_MS = 60_000L
    }
}
