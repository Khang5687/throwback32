// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.pm.ActivityInfo

/**
 * The orientation of the one window all activities of an archive share.
 *
 * On a phone it is the front activity's own: what its manifest declares, or
 * what it asked for since, and it counts from before its onCreate. Zombies Ate
 * My Friends opens on Google's download screen, which declares none, and its
 * game after it declares landscape and only starts on a landscape surface.
 *
 * Main thread only.
 */
internal class GuestOrientation(
    /** What the window is asked for now. */
    private val asked: () -> Int,
    private val ask: (Int) -> Unit,
    /** Whether the window lies sideways now, turned or not yet turned. */
    private val windowSideways: () -> Boolean,
    /** Gives the archive's canvas this shape at once; the phone turns the window later. */
    private val shape: (landscape: Boolean) -> Unit,
) {
    /**
     * An activity opens, before its onCreate. One whose manifest leaves the
     * orientation open keeps the shape of the activity before it.
     */
    fun open(declared: Int) {
        if (declared != ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED && declared != ActivityInfo.SCREEN_ORIENTATION_BEHIND) {
            follow(declared)
        }
    }

    /** What the front activity leaves behind when another opens over it, for [follow] on the way back. */
    fun leave(): Int = asked()

    fun follow(orientation: Int) {
        if (orientation == asked()) {
            return
        }
        ask(orientation)
        shape(landscape(orientation) ?: windowSideways())
    }

    companion object {
        /** The shape an orientation names; null for one that follows the phone. */
        fun landscape(orientation: Int): Boolean? = when (orientation) {
            ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE,
            ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE,
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,
            ActivityInfo.SCREEN_ORIENTATION_USER_LANDSCAPE,
            -> true

            ActivityInfo.SCREEN_ORIENTATION_PORTRAIT,
            ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT,
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT,
            ActivityInfo.SCREEN_ORIENTATION_USER_PORTRAIT,
            -> false

            else -> null
        }
    }
}
