// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Handler
import android.os.Looper
import android.view.View
import android.view.WindowManager
import android.view.WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
import android.view.inspector.WindowInspector
import java.util.IdentityHashMap
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * The keys of the windows a game opened on a thread of its own, while the
 * player is away from the game.
 *
 * Android gives the keys, the Back gesture and the say over the system bars to
 * the topmost window that takes keys. Whether it is hidden or takes keys it
 * hears from the window's own thread only, and that thread may have stopped by
 * the time the library comes: with the surface gone, The Blockheads' waits for
 * the next one. Its window then kept the keys from the library above it, and
 * Android ended the app at the first Back.
 *
 * So such a window gives its keys up when the activity pauses ([leaving]), with
 * its surface still there, and gets them back with the game ([back]). Nobody
 * sees a difference: a paused activity has no keys to give.
 *
 * Called on the main thread.
 */
internal class WindowKeys(private val manager: () -> WindowManager) {
    private inner class Keys(private val root: View, private val handler: Handler) {
        // All under the lock.
        var away = false
        private var given = false
        private var ours = false
        private var changes = 0
        private var heard = 0
        private var watched = false
        private var focused = false

        /**
         * The window takes no keys, Android knows, and the thread has taken
         * note that they are gone. Android sends that note a moment after the
         * change, and ends an app that leaves it unread for 5 s.
         */
        val gone: Boolean get() = given && heard == changes && !focused

        fun ask() {
            handler.post(::apply)
        }

        private fun apply() = lock.withLock {
            // Without a parent the window is closed.
            if (settled || given == away || root.parent == null) {
                return@withLock
            }
            watch()
            given = away
            val params = root.layoutParams as WindowManager.LayoutParams
            if (given) {
                ours = params.flags and FLAG_NOT_FOCUSABLE == 0
            }
            if (ours) {
                params.flags = if (given) params.flags or FLAG_NOT_FOCUSABLE else params.flags and FLAG_NOT_FOCUSABLE.inv()
                manager().updateViewLayout(root, params)
            }
            // Android hears it when the window is laid out next. The queue
            // holds what is posted now until that is done (its sync barrier).
            val change = ++changes
            handler.post {
                lock.withLock {
                    heard = change
                    answers.signalAll()
                }
            }
        }

        private fun watch() {
            if (watched) {
                return
            }
            watched = true
            focused = root.hasWindowFocus()
            root.viewTreeObserver.addOnWindowFocusChangeListener { now ->
                lock.withLock {
                    focused = now
                    answers.signalAll()
                }
            }
        }
    }

    private val lock = ReentrantLock()
    private val answers = lock.newCondition()
    private val windows = IdentityHashMap<View, Keys>()

    // Nothing changes from the stop to the return: a change puts the window's
    // own entry back into the platform's list, which ThreadWindows has replaced.
    var settled = false
        private set

    /** The activity pauses. Its game is told after this, so the threads hear of the keys first. */
    fun leaving() = lock.withLock {
        settled = false
        for (keys in windows.values) {
            keys.away = true
        }
        ask()
    }

    private fun ask() {
        val open = WindowInspector.getGlobalWindowViews()
        windows.keys.retainAll { root -> open.any { it === root } }
        for (root in open) {
            // None before the window was laid out for the first time.
            val handler = root.handler ?: continue
            if (handler.looper != Looper.myLooper() && root.visibility == View.VISIBLE) {
                windows.getOrPut(root) { Keys(root, handler).apply { away = true } }
            }
        }
        windows.values.filterNot { it.gone }.forEach { it.ask() }
    }

    /**
     * The surfaces go next. Waits a moment for a thread that has not answered
     * yet; false when a window still has its keys, which then keeps them until
     * the game is back.
     */
    fun settle(): Boolean = lock.withLock {
        if (!settled) {
            // Again, for one the game opened on its way out.
            ask()
        }
        var left = TimeUnit.MILLISECONDS.toNanos(PATIENCE_MS)
        while (!settled && left > 0 && windows.values.any { !it.gone }) {
            left = answers.awaitNanos(left)
        }
        settled = true
        windows.values.all { it.gone }
    }

    /** The game is in front again, and its activity resumed. */
    fun back() = lock.withLock {
        settled = false
        for (keys in windows.values) {
            keys.away = false
            keys.ask()
        }
    }

    /** The game has ended, and its windows with it. */
    fun forget() = lock.withLock { windows.clear() }

    companion object {
        /** A thread that answers has done so long before, while the game went off the screen. */
        const val PATIENCE_MS = 300L
    }
}
