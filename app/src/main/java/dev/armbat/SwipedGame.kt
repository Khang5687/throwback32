// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Ends a game that the player swiped out of the recent apps while it holds the
 * main thread.
 *
 * Android ends a swiped app by itself, except one with a foreground service
 * (ActivityTaskSupervisor.killTaskProcessesIfPossible), which a game here has
 * ([GuestService]). Such an app hears of the swipe in calls on its main thread:
 * the activity's end, and the service's onTaskRemoved (ActiveServices
 * .cleanUpServices). With that thread held by the game nothing ends, and after
 * 20 s the platform says that our service does not respond (FIFA Mobile). So a
 * thread of its own looks: no answer from the main thread, and the task gone.
 *
 * A game that does answer ends the normal way, with all its callbacks; one that
 * is slow over them has [grace] ms for it, minus the up to [every] ms it was
 * silent before anybody asked.
 */
internal class SwipedGame(
    private val looper: Looper = Looper.getMainLooper(),
    /** How often the main thread is asked whether it answers. */
    private val every: Long = 5_000,
    /** How long an answer may take before the task is looked for, and how often it is looked for then. */
    private val patience: Long = 1_000,
    /** The longest the main thread may be silent before the game may be ended; below the platform's 20 s. */
    private val grace: Long = 14_000,
    /** Whether the task the game runs in still exists. Any thread. */
    private val inRecents: () -> Boolean,
    private val end: () -> Unit,
) {
    private var watching = false

    /** From the first game on, for as long as the process lives. Main thread only. */
    fun watch() {
        if (!watching) {
            watching = true
            Thread(::run, "tb32-swiped").apply { isDaemon = true }.start()
        }
    }

    private fun run() {
        val main = Handler(looper)
        while (true) {
            Thread.sleep(every)
            val asked = SystemClock.uptimeMillis()
            val answered = CountDownLatch(1)
            if (!main.post(answered::countDown)) {
                return
            }
            while (!answered.await(patience, TimeUnit.MILLISECONDS)) {
                if (SystemClock.uptimeMillis() - asked >= grace - every && !inRecents()) {
                    end()
                    return
                }
            }
        }
    }
}
