// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.window.SplashScreen

/**
 * Where a guest's `SplashScreen.setSplashScreenTheme(int)` lands ([GuestDex]).
 *
 * It keeps the theme Android shows the next time the app starts from its icon.
 * The platform asks the activity it knows for the theme's name; that is the
 * container's, which has no such resource, so it threw
 * Resources.NotFoundException in the guest's onCreate (ZArchiver 1.0.10). With
 * a name it would be kept for the container's own icon. A guest does not start
 * from an icon of its own, so nothing is lost by leaving the call out.
 */
object GuestSplash {
    @JvmStatic
    @Suppress("UNUSED_PARAMETER")
    fun setSplashScreenTheme(screen: SplashScreen?, theme: Int) = Unit
}
