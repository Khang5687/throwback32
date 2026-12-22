// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import android.view.Display
import kotlin.math.abs

/**
 * The panel's rate while a guest is on screen.
 *
 * The window belongs to a current application, so a 120 Hz phone gives it 120
 * frames a second, and a guest that steps its world once per frame runs at
 * double speed. The rate alone is only a hint: a OnePlus 13 ran its panel at
 * 90 Hz in spite of it in 11 of 19 runs, why is unknown, and the guest then
 * showed 45 to 55 frames a second. So the window asks for the mode as well, and
 * the log says what the panel did.
 */
internal class GuestFrameRate(private val host: Activity) : DisplayManager.DisplayListener {
    /** One display mode, as [Display.Mode] has it. */
    data class Mode(val id: Int, val width: Int, val height: Int, val rate: Float)

    private var logged: String? = null
    private var listening = false

    /**
     * Asks for [RATE] and follows what the panel does. Called again on resume
     * and on a turn, since the modes on offer change with the resolution the
     * user picks; asking for what is already asked for changes nothing.
     */
    fun ask(why: String) {
        val display = host.display
        val current = display?.mode?.let(::modeOf)
        val offered = display?.supportedModes?.map(::modeOf).orEmpty()
        val wanted = current?.let { modeAt(RATE, it, offered) }
        val window = host.window.attributes
        val id = wanted?.id ?: 0
        if (window.preferredRefreshRate != RATE || window.preferredDisplayModeId != id) {
            window.preferredRefreshRate = RATE
            window.preferredDisplayModeId = id
            host.window.attributes = window
            ArmbatLog.i(
                TAG,
                if (wanted != null) {
                    "display: $why asks for mode $id (${wanted.width}x${wanted.height} at ${wanted.rate} Hz)"
                } else {
                    // Another mode would be a wrong speed, not a second best.
                    "display: $why finds no $RATE Hz mode of this size, only the rate is asked for; offered $offered"
                },
            )
        }
        if (!listening) {
            listening = true
            host.getSystemService(DisplayManager::class.java)
                .registerDisplayListener(this, Handler(Looper.getMainLooper()))
        }
        log(why)
    }

    /** No guest, no guest frame rate: the window goes back to the panel's. */
    fun clear() {
        if (listening) {
            listening = false
            host.getSystemService(DisplayManager::class.java).unregisterDisplayListener(this)
        }
        logged = null
        val window = host.window.attributes
        window.preferredRefreshRate = 0f
        window.preferredDisplayModeId = 0
        host.window.attributes = window
    }

    override fun onDisplayChanged(displayId: Int) {
        if (displayId == host.display?.displayId) {
            log("changed")
        }
    }

    override fun onDisplayAdded(displayId: Int) = Unit

    override fun onDisplayRemoved(displayId: Int) = Unit

    /**
     * The rate and mode the panel has now, once per change: the last such line
     * before "gfx: first eglSwapBuffers" is what the first frame was shown at.
     */
    fun log(why: String) {
        val display = host.display ?: return
        val mode = display.mode
        val now = "refresh ${display.refreshRate} Hz, mode ${mode.modeId} " +
            "(${mode.physicalWidth}x${mode.physicalHeight} at ${mode.refreshRate} Hz)"
        if (now != logged) {
            logged = now
            ArmbatLog.i(TAG, "display: $why, $now")
        }
    }

    companion object {
        private const val TAG = "Armbat"

        /**
         * The frame rate the guest's era assumes. Every archive the container
         * can run is 32-bit, so none of them was written for a faster panel:
         * the engine advances its simulation once per presented frame and
         * counts on sixty of them a second.
         */
        const val RATE = 60f

        // Panels report 59.94 or 60.000004 for the same mode.
        private const val TOLERANCE = 0.5f

        private fun modeOf(mode: Display.Mode) =
            Mode(mode.modeId, mode.physicalWidth, mode.physicalHeight, mode.refreshRate)

        /** The mode of [current]'s size at [rate], [current] itself when it is one; null when there is none. */
        fun modeAt(rate: Float, current: Mode, offered: List<Mode>): Mode? =
            (listOf(current) + offered).firstOrNull {
                it.width == current.width && it.height == current.height && abs(it.rate - rate) <= TOLERANCE
            }
    }
}
