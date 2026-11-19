// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.os.Bundle
import android.os.Looper
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * The container calls a guest activity's onCreate/onStart/onResume/... itself,
 * not Activity.perform*, so the platform fragment manager moves only as far as
 * [GuestLauncher.platformFragments] takes it. Clash of Clans shows its
 * "Update is available!" box as an android.app.DialogFragment; with the
 * manager left at CREATED the box was never made and the game sat on its
 * splash.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
@Suppress("DEPRECATION")
class GuestPlatformFragmentsTest {

    class UpdateBox : android.app.DialogFragment() {
        override fun onCreateDialog(savedInstanceState: Bundle?): Dialog =
            AlertDialog.Builder(activity).setTitle("Update is available!").create()
    }

    /** One lifecycle step the way GuestLauncher.lifecycle makes it. */
    private fun step(activity: Activity, name: String) {
        GuestLauncher.platformFragments(activity, name, before = true)
        if (name == "onCreate") {
            Activity::class.java.getDeclaredMethod(name, Bundle::class.java)
                .apply { isAccessible = true }
                .invoke(activity, null)
        } else {
            Activity::class.java.getDeclaredMethod(name).apply { isAccessible = true }.invoke(activity)
        }
        GuestLauncher.platformFragments(activity, name, before = false)
    }

    @Test
    fun dialogFragmentFollowsTheGuestLifecycle() {
        // Attached (Activity.attach hosts the fragment manager), not created.
        val activity = Robolectric.buildActivity(Activity::class.java).get()
        step(activity, "onCreate")
        step(activity, "onStart")
        step(activity, "onResume")

        val box = UpdateBox()
        box.show(activity.fragmentManager, "NativeDialog")
        shadowOf(Looper.getMainLooper()).idle()
        val dialog = box.dialog
        assertTrue("the box is on screen once resumed", dialog?.isShowing == true)

        step(activity, "onPause")
        step(activity, "onStop")
        assertFalse("a stopped activity's box is hidden", dialog!!.isShowing)

        step(activity, "onDestroy")
        assertNull("the box is gone with its activity", box.dialog)
    }
}
