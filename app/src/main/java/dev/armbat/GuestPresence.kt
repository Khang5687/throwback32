// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.SystemClock

/**
 * How far the archive's activity on top may be: the container's own activity
 * sets the limit, and the library, when it lies over a game that is alive,
 * stops the game as another application in front would.
 *
 * It also times the way back, from what the player did to the archive's
 * onResume ([returned]). Main thread only.
 */
internal class GuestPresence(private val now: () -> Long = SystemClock::uptimeMillis) {
    /** The library lies over the archive. */
    var covered = false
        private set
    private var started = false
    private var resumed = false
    private var asked: Long? = null

    /**
     * The orientation the archive wants, while the library lies over it: the
     * library keeps the phone's own, and the last one asked for is applied on
     * the way back. Null while the archive's requests reach the window.
     */
    var orientation: Int? = null
        private set

    /** The archive's activity may be started. */
    val visible: Boolean get() = started && !covered

    /** The archive's activity may be resumed. */
    val front: Boolean get() = resumed && !covered

    /** The player looks at the library while an archive is alive behind it. */
    val libraryInFront: Boolean get() = started && covered

    /** The container came back to the screen; [alive] tells whether an archive waits there. */
    fun hostStarted(alive: Boolean) {
        started = true
        if (alive && !covered && asked == null) {
            asked = now()
        }
    }

    fun hostResumed() {
        started = true
        resumed = true
    }

    fun hostPaused() {
        resumed = false
    }

    fun hostStopped() {
        resumed = false
        started = false
        asked = null
    }

    /** The library goes over the archive; false when it already does. */
    fun cover(): Boolean {
        asked = null
        if (covered) {
            return false
        }
        covered = true
        return true
    }

    /** The library goes away; false when it was not there. */
    fun uncover(): Boolean {
        if (!covered) {
            return false
        }
        covered = false
        return true
    }

    /** From here on [askOrientation] keeps what the archive asks for; [current] is what it had. */
    fun holdOrientation(current: Int) {
        orientation = current
    }

    /** The archive asks for an orientation; false when the window may follow it now. */
    fun askOrientation(wanted: Int): Boolean {
        if (orientation == null) {
            return false
        }
        orientation = wanted
        return true
    }

    /** What the window has to follow again, once; null when nothing was held. */
    fun takeOrientation(): Int? = orientation.also { orientation = null }

    /** The player asked for the archive that is alive: its way back is timed from here. */
    fun ask() {
        asked = now()
    }

    /** The archive's activity is resumed: how many ms that took, null when nobody came back. */
    fun returned(): Long? {
        val from = asked ?: return null
        asked = null
        return now() - from
    }

    /** What a tap on a game does. */
    enum class Choice {
        /** It is alive: back to it, nothing is started. */
        RESUME,

        /** This process holds a world, alive or used up: a new process starts the game. */
        SWITCH,

        START,
    }

    companion object {
        /**
         * [alive] is the archive whose session this process holds, in any copy
         * of the container's activity, [used] whether the process is taken
         * ([GuestClaim.taken]): there is one guest world per process, and it
         * can not be built again (GuestLauncher.endWorld).
         */
        fun choose(alive: String?, used: Boolean, wanted: String): Choice = when {
            alive == wanted -> Choice.RESUME
            alive != null || used -> Choice.SWITCH
            else -> Choice.START
        }
    }
}
