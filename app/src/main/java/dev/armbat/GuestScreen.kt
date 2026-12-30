// Modified for Throwback32: the size of a guest's screen is worked out here, and "Sharp picture" draws one old game at 1080; widescreen has the shape of the whole window.
package dev.armbat

import android.content.Context
import android.os.Build
import android.view.WindowManager

/**
 * How large a guest's screen is, and how much of the panel it takes.
 *
 * The default is the screen the archive was written for: an old game lays its
 * interface out in the pixels of a 480x800 phone, its layout has no room for a
 * 19.5:9 panel, and the picture is scaled to the panel with bars where the
 * aspect differs. Widescreen gives the guest the panel's aspect on its long
 * side instead -- the short side keeps the old pixel size -- so the layout has
 * the space it has on a modern phone and the picture fills the display, which
 * is what the same application does when installed on the device.
 *
 * "Sharp picture" is the other choice, per game and on the game's details
 * screen: an old game is drawn on a 1080 screen instead of its era's 480 or
 * 720 one. It is off by default, because it is up to five times the pixels.
 */
object GuestScreen {
    private const val PREFS = "armbat.screen"
    private const val KEY_WIDESCREEN = "widescreen"
    private const val SHARP_PREFS = "armbat.sharp"

    /** The newest era's screen, and the one "Sharp picture" gives. */
    private val MODERN = 1080 to 1920

    fun widescreen(context: Context): Boolean =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            .getBoolean(KEY_WIDESCREEN, false)

    fun setWidescreen(context: Context, on: Boolean) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            .edit()
            .putBoolean(KEY_WIDESCREEN, on)
            .apply()
    }

    /** Whether [packageName] has "Sharp picture" on. */
    internal fun sharp(context: Context, packageName: String, versionCode: Long): TestedSettings.Decision {
        val picked = context.getSharedPreferences(SHARP_PREFS, Context.MODE_PRIVATE)
        val own = if (picked.contains(packageName)) picked.getBoolean(packageName, false) else null
        return TestedSettings.decide(context, TestedSetting.SHARP, packageName, versionCode, own)
    }

    /** Keeps the player's choice for [packageName]'s next start; off too, because he picked it. */
    fun setSharp(context: Context, packageName: String, on: Boolean) {
        context.getSharedPreferences(SHARP_PREFS, Context.MODE_PRIVATE).edit().putBoolean(packageName, on).apply()
    }

    /** Whether "Sharp picture" changes anything for a game that targets [targetSdk]. */
    fun canSharpen(targetSdk: Int): Boolean = era(targetSdk).first < MODERN.first

    /** The short and the long side of the screen an application of this age was written for. */
    private fun era(targetSdk: Int): Pair<Int, Int> = when {
        targetSdk <= Build.VERSION_CODES.KITKAT -> 480 to 800
        targetSdk <= Build.VERSION_CODES.LOLLIPOP_MR1 -> 720 to 1280
        else -> MODERN
    }

    /**
     * The width and height of the screen a guest draws on.
     *
     * Games of the Android 2.x/4.x era were laid out for a 480x800 "normal"
     * phone or a 720p panel, and draw their interface in display pixels; later
     * ones expect a modern 1080p screen. The guest is given that size and the
     * picture is then scaled to the real display. With [sharp] every guest gets
     * the 1080p screen, with the density that belongs to it.
     *
     * In widescreen the short side keeps that size and the long one follows the
     * panel: these games scale their width and their height independently and
     * only lay out along the short side, so on a 19.5:9 phone the same
     * interface simply has more room, and the picture fills the display the way
     * it does when the application is installed on the device. The panel is the
     * window's whole size, because the picture covers all of it: up to Android
     * 14 displayMetrics leaves out the cutout and the navigation bar, which
     * left bars beside the picture, and other ones after a turn.
     */
    fun size(context: Context, targetSdk: Int, sharp: Boolean, landscape: Boolean): Pair<Int, Int> {
        val (short, eraLong) = if (sharp) MODERN else era(targetSdk)
        val long = if (widescreen(context)) {
            val panel = context.getSystemService(WindowManager::class.java).currentWindowMetrics.bounds
            val ratio = maxOf(panel.width(), panel.height()).toFloat() / minOf(panel.width(), panel.height())
            (short * ratio).toInt()
        } else {
            eraLong
        }
        return if (landscape) long to short else short to long
    }
}
