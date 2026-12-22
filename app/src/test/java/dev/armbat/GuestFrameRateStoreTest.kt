// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.hardware.display.DisplayManager
import android.view.Display
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestFrameRateStoreTest {
    private val context = RuntimeEnvironment.getApplication()

    @Test
    fun eachGameKeepsItsOwnRate() {
        GuestFrameRate.store(context, "com.one", 90f)
        GuestFrameRate.store(context, "com.two", 120f)
        assertEquals(90f, GuestFrameRate.stored(context, "com.one"))
        assertEquals(120f, GuestFrameRate.stored(context, "com.two"))
        assertEquals(60f, GuestFrameRate.stored(context, "com.three"))
    }

    @Test
    fun goingBackToTheDefaultUndoesTheChoice() {
        GuestFrameRate.store(context, "com.one", 90f)
        GuestFrameRate.store(context, "com.one", 60f)
        assertEquals(60f, GuestFrameRate.stored(context, "com.one"))
    }

    @Test
    fun theWindowAsksOnceForTheRateAndItsMode() {
        // The one rule of both modes: the container's window and, in the module, the game's own.
        val activity = Robolectric.buildActivity(Activity::class.java).create().get()
        val display = activity.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY)
        assertNotNull(FrameRates.ask(activity.window, display, 60f))
        assertEquals(60f, activity.window.attributes.preferredRefreshRate)
        assertNull(FrameRates.ask(activity.window, display, 60f))
        assertNotNull(FrameRates.ask(activity.window, display, 120f))
        assertEquals(120f, activity.window.attributes.preferredRefreshRate)
    }
}
