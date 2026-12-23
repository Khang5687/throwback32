// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.content.pm.ApplicationInfo
import android.graphics.Point
import android.hardware.display.DisplayManager
import android.view.Display
import android.view.WindowManager
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowDisplayManager

/**
 * A guest hears one screen size from every call that has one. Create Your
 * Frisk got the panel's from DisplayManager.getDisplay(0) and the virtual
 * screen's from its surface, and lost both sides of its picture.
 */
@RunWith(RobolectricTestRunner::class)
// The platform keeps its list of displays in another place from API 34 on.
@Config(sdk = [31, 34])
class GuestDisplaysTest {
    private val host = Robolectric.buildActivity(Activity::class.java).create().get()

    private fun displays(context: Context) = context.getSystemService(DisplayManager::class.java)

    private fun guest(screen: Display) = GuestLauncher.GuestContext(
        host,
        host.resources,
        javaClass.classLoader!!,
        "/nonexistent.apk",
        ApplicationInfo().apply { packageName = "com.TiredTeam.CYFAndroid" },
        null,
        screen,
        "com.TiredTeam.CYFAndroid",
        startGuest = { false },
        services = GuestServices({ null }, { _, _, _ -> error("no services") }),
        slots = GuestSlots(
            host,
            "/nonexistent.apk",
            "com.TiredTeam.CYFAndroid",
            GuestServiceProcesses.read(host, "/nonexistent.apk"),
            ownProcess = null,
        ),
        guestResourcesFor = { null },
    )

    @Suppress("DEPRECATION")
    private fun size(display: Display) = Point().also { display.getRealSize(it) }

    @Test
    fun everyCallAnswersTheVirtualScreen() {
        val panel = size(displays(host).getDisplay(Display.DEFAULT_DISPLAY))
        for (qualifiers in listOf("w640dp-h360dp-land-xxhdpi", "w320dp-h533dp-port-hdpi", "w800dp-h480dp-land-mdpi")) {
            val screen = displays(host).getDisplay(ShadowDisplayManager.addDisplay(qualifiers))
            val wanted = size(screen)
            assertNotEquals("the panel has another size", panel, wanted)
            val context = guest(screen)
            @Suppress("DEPRECATION")
            val window = context.getSystemService(WindowManager::class.java).defaultDisplay
            assertEquals("window manager", wanted, size(window))
            assertEquals("display 0", wanted, size(displays(context).getDisplay(Display.DEFAULT_DISPLAY)))
            assertEquals("its own id", wanted, size(displays(context).getDisplay(screen.displayId)))
            assertEquals("the container keeps the panel", panel, size(displays(host).getDisplay(Display.DEFAULT_DISPLAY)))
        }
    }

    @Test
    fun aGuestOnThePanelKeepsThePlatformsManager() {
        val panel = displays(host).getDisplay(Display.DEFAULT_DISPLAY)
        assertEquals(size(panel), size(displays(guest(panel)).getDisplay(Display.DEFAULT_DISPLAY)))
    }
}
