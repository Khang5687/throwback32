// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.util.concurrent.ConcurrentLinkedQueue

/**
 * What the archive asks of its own activities, applied one at a time and never
 * inside the archive's callback that asked: [hold] keeps the queue while the
 * container runs lifecycle steps of its own, and drains it after them.
 *
 * Any thread may [add]; everything else is the main thread's.
 */
internal class GuestRequests<T : Any>(
    /** False when no session is left to apply a request to. */
    private val ready: () -> Boolean,
    private val failed: (Throwable) -> Unit,
    private val apply: (T) -> Unit,
) {
    private val queue = ConcurrentLinkedQueue<T>()
    private var held = false

    /** The archive moved on while a step of it ran. */
    fun waiting(): Boolean = queue.isNotEmpty()

    fun any(wanted: (T) -> Boolean): Boolean = queue.any(wanted)

    fun add(request: T) {
        queue.add(request)
    }

    fun clear() = queue.clear()

    /** Applies what waits, until the archive asks for no more. Does nothing inside [hold]. */
    fun drain() {
        if (held) {
            return
        }
        held = true
        try {
            while (ready()) {
                apply(queue.poll() ?: break)
            }
        } catch (error: Throwable) {
            failed(error)
        } finally {
            held = false
        }
    }

    /** Runs [steps] with the queue held; the outermost hold drains it. */
    fun hold(steps: () -> Unit) {
        if (held) {
            steps()
            return
        }
        held = true
        try {
            steps()
        } finally {
            held = false
            drain()
        }
    }
}

/** How far one activity of the archive is, and the steps that move it. */
internal abstract class GuestSteps {
    var started = false
        private set
    var resumed = false
        private set

    /** It had its onStop: the next onStart follows an onRestart. */
    private var stopped = false
    private var startedBefore = false

    /** The archive called finish(); the result still has to be handed back. */
    var finished = false
    var destroyed = false

    protected abstract fun onStart(again: Boolean)

    /** Once, right after the first onStart: the saved state and onPostCreate. */
    protected abstract fun onFirstStart()
    protected abstract fun onResume()

    /** After onResume: the window's focus and what else follows a resume. */
    protected abstract fun onFront()
    protected abstract fun onPause()
    protected abstract fun onStop()

    fun start() {
        onStart(again = stopped)
        if (!startedBefore) {
            startedBefore = true
            onFirstStart()
        }
        stopped = false
        started = true
    }

    /**
     * Starts and resumes the activity as far as the container's own state lets
     * it: a game whose loading ends after the player left stays silent until
     * the player is back. False when the archive moved on meanwhile; the
     * caller holds [requests].
     */
    fun raise(presence: GuestPresence, requests: GuestRequests<*>): Boolean {
        if (presence.visible && !started) {
            start()
            if (requests.waiting()) {
                return false
            }
        }
        if (presence.front && !resumed) {
            onResume()
            resumed = true
            onFront()
            if (requests.waiting()) {
                return false
            }
        }
        return true
    }

    /** Takes the activity from where it is to paused, and to stopped with [stop]. */
    fun quiet(stop: Boolean) {
        if (resumed) {
            resumed = false
            onPause()
        }
        if (stop && started) {
            started = false
            stopped = true
            onStop()
        }
    }

    /**
     * Another screen came and went over this activity alone and left [answer]:
     * it is paused, answered and resumed, unless the answer made it finish or
     * open another one ([top] is then not this). The container never left the
     * front, so the one it opened is resumed like any other.
     */
    fun answered(presence: GuestPresence, requests: GuestRequests<*>, top: () -> GuestSteps?, answer: () -> Unit) {
        val covered = resumed && top() === this
        requests.hold {
            if (covered) {
                quiet(stop = false)
            }
            answer()
        }
        if (covered && top() === this && !finished) {
            requests.hold { raise(presence, requests) }
        }
    }
}

/**
 * The last callbacks of the archive's last activity, in their order and each in
 * a message of its own, with what the player does handled in between.
 *
 * On a phone another screen is in front by then, so nobody notices an engine
 * that waits seconds in each of them (Unity: 4 s in onPause, 4 s in onDestroy).
 * Here they share the main thread with the container's window, and in one
 * message they are together longer than the 5 s Android lets a touch wait.
 * Main thread only.
 */
internal class LastSteps(private val post: (Runnable, Long) -> Unit) {
    private val left = ArrayDeque<() -> Unit>()

    /** The first step comes [after] ms from now. */
    fun begin(after: Long, steps: List<() -> Unit>) {
        finish()
        left += steps
        post(::next, after)
    }

    private fun next() {
        val step = left.removeFirstOrNull() ?: return
        step()
        if (left.isNotEmpty()) {
            post(::next, 0)
        }
    }

    /** What is left, now: the process is about to end, or the archive opened its next screen. */
    fun finish() {
        while (true) {
            val step = left.removeFirstOrNull() ?: return
            step()
        }
    }
}

/**
 * Which copy of the container's activity owns the one game of this process.
 *
 * Android builds a second copy in the same process when a file manager opens an
 * archive in its own task. The native world is the process's, not the copy's
 * (see GuestLauncher.endWorld). Main thread only, except [used] and [taken].
 */
internal class GuestClaim<T : Any> {
    @Volatile
    var holder: T? = null
        private set
    private var loading = false
    private var left = false

    /** A guest world was built: the process can not build another one. */
    @Volatile
    var used = false

    /** No game may start in this process any more, or not now. */
    val taken: Boolean get() = used || holder != null

    /** [who] starts a game; false when the process is taken. */
    fun take(who: T): Boolean {
        if (taken) {
            return false
        }
        holder = who
        loading = true
        left = false
        return true
    }

    /** The start [take] allowed is over, however it went. */
    fun loaded() {
        loading = false
        if (left) {
            free()
        }
    }

    /** Whether [who] may end the game, its service and the process. */
    fun mayEnd(who: T): Boolean = holder == null || holder === who

    /**
     * [who] was asked for the game that is alive. Its holder alone brings it
     * back, never another start of the container's activity: Android may not
     * find the holder's task (a file manager's) and would build one more copy,
     * which is asked the same again.
     */
    fun bringBack(who: T, back: (holder: T, elsewhere: Boolean) -> Unit) {
        val holder = holder ?: return
        back(holder, holder !== who)
    }

    /** [who] has no game any more. A start still on its way keeps the process taken until [loaded]. */
    fun release(who: T) {
        if (holder !== who) {
            return
        }
        left = true
        if (!loading) {
            free()
        }
    }

    private fun free() {
        if (!used) {
            holder = null
        }
    }
}
