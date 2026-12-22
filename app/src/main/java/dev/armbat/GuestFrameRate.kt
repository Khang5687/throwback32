// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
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
 *
 * A game that keeps its own time (Hill Climb Racing steps its physics in 1/60 s
 * of elapsed time) may have a faster panel: its details screen offers the rates,
 * and [start] takes the stored one for the whole run. The guest's own screen
 * reports the same rate (GuestLauncher.createVirtualDisplay), since engines
 * pace themselves by what Display answers.
 */
internal class GuestFrameRate(private val host: Activity) : DisplayManager.DisplayListener {
    private var logged: String? = null
    private var listening = false
    private val main = Handler(Looper.getMainLooper())

    // Choreographer and eglSwapInterval follow the panel, Display answers [chosen].
    private val compare = Runnable {
        val rate = host.display?.refreshRate ?: return@Runnable
        if (abs(rate - chosen) > FrameRates.TOLERANCE) {
            ArmbatLog.w(TAG, "display: the guest is told $chosen Hz, the panel runs at $rate Hz")
        }
    }

    /** Takes the rate stored for [packageName] for this run and asks the panel for it. */
    fun start(packageName: String) {
        val display = host.display
        val stored = stored(host, packageName)
        chosen = if (display == null) FrameRates.RATE else FrameRates.usable(stored, FrameRates.choices(display))
        ArmbatLog.i(TAG, "display: $packageName runs at $chosen Hz (stored $stored)")
        ask("launch")
    }

    /**
     * Asks for [chosen] and follows what the panel does. Called again on resume
     * and on a turn, since the modes on offer change with the resolution the
     * user picks; asking for what is already asked for changes nothing.
     */
    fun ask(why: String) {
        FrameRates.ask(host.window, host.display, chosen)?.let { ArmbatLog.i(TAG, "display: $why $it") }
        if (!listening) {
            listening = true
            host.getSystemService(DisplayManager::class.java)
                .registerDisplayListener(this, main)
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
        main.removeCallbacks(compare)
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
        // The panel takes a moment to switch: only what it settles on counts.
        main.removeCallbacks(compare)
        main.postDelayed(compare, SETTLE_MS)
    }

    companion object {
        private const val TAG = "Armbat"
        private const val SETTLE_MS = 2_000L

        private const val PREFS = "armbat.frame_rate"

        /** The rate of the guest that runs in this process. */
        @Volatile
        var chosen = FrameRates.RATE
            private set

        fun stored(context: Context, packageName: String): Float =
            context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getFloat(packageName, FrameRates.RATE)

        /** Keeps [rate] for [packageName]'s next start; the default is not stored. */
        fun store(context: Context, packageName: String, rate: Float) {
            val edit = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
            if (rate == FrameRates.RATE) edit.remove(packageName) else edit.putFloat(packageName, rate)
            edit.apply()
        }
    }
}
