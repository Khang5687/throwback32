// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import java.io.File

/**
 * The panel's rate while a guest is on screen.
 *
 * The window belongs to a current application, so a 120 Hz phone gives it 120
 * frames a second, and a guest that steps its world once per frame runs at
 * double speed. The window asks for the guest's rate and its mode, but the
 * platform may ignore both: a OnePlus 13 stays at 90 Hz for every request made
 * while the guest starts. So the runtime holds the guest to its rate on any
 * panel (runtime/include/armbat/frame_pacing.h), and [RateRetry] asks again,
 * because frames are only evenly spaced on a panel that shows each of them for
 * the same time.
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
    private val retry = RateRetry(host) { ArmbatLog.i(TAG, "display: $it") }

    /** Takes the rate stored for [packageName] for this run and asks the panel for it. */
    fun start(packageName: String) {
        val display = host.display
        val stored = stored(host, packageName)
        chosen = if (display == null) FrameRates.RATE else FrameRates.usable(stored, FrameRates.choices(display))
        ArmbatLog.i(TAG, "display: $packageName runs at $chosen Hz (stored $stored)")
        GuestNatives.setFrameRate(chosen)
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
                .registerDisplayListener(this, Handler(Looper.getMainLooper()))
        }
        log(why)
        retry.asked(chosen)
    }

    /** No guest, no guest frame rate: the window goes back to the panel's. */
    fun clear() {
        if (listening) {
            listening = false
            host.getSystemService(DisplayManager::class.java).unregisterDisplayListener(this)
        }
        logged = null
        retry.stop()
        val window = host.window.attributes
        window.preferredRefreshRate = 0f
        window.preferredDisplayModeId = 0
        host.window.attributes = window
    }

    override fun onDisplayChanged(displayId: Int) {
        if (displayId == host.display?.displayId) {
            log("changed")
            retry.settle()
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

/** Asphalt 8's 60 fps switch ([FpsLimit]), kept per game like the frame rate. */
internal object GuestFpsLimit {
    private const val TAG = "Armbat"
    private const val PREFS = "armbat.fps_limit"

    /** The limit [packageName] starts with; 0 when its switch was never touched. */
    fun stored(context: Context, packageName: String): Int =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getInt(packageName, 0)

    /** Off is stored too: the next start puts the game's own limit back. */
    fun store(context: Context, packageName: String, high: Boolean) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
            .putInt(packageName, if (high) FpsLimit.HIGH else FpsLimit.OWN).apply()
    }

    /** Sets the stored limit in the game's file, before any of its code reads it. */
    fun start(context: Context, packageName: String) {
        if (packageName != FpsLimit.PACKAGE) {
            return
        }
        val file = File(GuestStorage.externalFilesDir(packageName), FpsLimit.FILE)
        FpsLimit.set(file, stored(context, packageName))?.let { ArmbatLog.i(TAG, "fps: $it") }
    }
}
