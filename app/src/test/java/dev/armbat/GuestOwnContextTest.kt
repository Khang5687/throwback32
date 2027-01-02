// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.Application
import android.content.BroadcastReceiver
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.content.res.Resources
import android.hardware.display.DisplayManager
import android.os.Looper
import android.util.TypedValue
import android.view.Display
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.util.ReflectionHelpers

/** On a phone each activity has a theme of its own, and a receiver sees its own application. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35])
class GuestOwnContextTest {
    private val host = Robolectric.buildActivity(Activity::class.java).create().get()
    private val archive = ApplicationInfo().apply {
        packageName = "com.example.guest"
        targetSdkVersion = 22
    }

    private fun guest() = GuestLauncher.GuestContext(
        host,
        host.resources,
        javaClass.classLoader!!,
        "/nonexistent.apk",
        archive,
        null,
        host.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY),
        archive.packageName,
        startGuest = { false },
        services = GuestServices({ null }, { _, _, _ -> error("no services") }),
        slots = GuestSlots(
            host,
            "/nonexistent.apk",
            archive.packageName,
            GuestServiceProcesses.read(host, "/nonexistent.apk"),
            ownProcess = null,
        ),
        guestResourcesFor = { null },
    )

    private fun Resources.Theme.attr(id: Int): Int =
        TypedValue().also { assertTrue("attribute $id unresolved", resolveAttribute(id, it, true)) }.data

    /** Vine: the start screen's windowNoTitle stayed for the home screen, whose own style does not name it. */
    @Test
    fun theNextActivitysThemeHasNothingOfTheOneBefore() {
        val context = guest()
        context.themeFor(android.R.style.Theme_Material_Light_Dialog)
        val first = context.theme
        assertNotEquals(0, first.attr(android.R.attr.windowIsFloating))

        context.themeFor(android.R.style.ThemeOverlay_Material_Dark)
        assertEquals("the dialog's theme went on", 0, context.theme.attr(android.R.attr.windowIsFloating))
        val dark = host.resources.newTheme().apply { applyStyle(android.R.style.ThemeOverlay_Material_Dark, true) }
        assertEquals(dark.attr(android.R.attr.colorBackground), context.theme.attr(android.R.attr.colorBackground))
        assertNotEquals("a theme in use changed", 0, first.attr(android.R.attr.windowIsFloating))
    }

    /** Hilt's receiver (Activity Launcher) ends the process when this is the container's application. */
    @Test
    fun aReceiverFindsTheGuestsApplicationAndCanBeTakenBack() {
        val context = guest()
        val application = Application()
        context.applicationSlot.application = application
        var received = 0
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                received++
            }
        }
        context.registerReceiver(receiver, IntentFilter("test.PING"))
        host.sendBroadcast(Intent("test.PING"))
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(1, received)
        // Robolectric calls it with a context of its own. Android takes the outer one of
        // the context it was registered with (ContextImpl.registerReceiverInternal).
        val registered = shadowOf(host.application).registeredReceivers.single { it.broadcastReceiver === receiver }
        val handed = ReflectionHelpers.callInstanceMethod<Context>(registered.context, "getOuterContext")
        assertSame(application, handed.applicationContext)

        // Registered through one of the guest's contexts, taken back through another.
        val other = context.createConfigurationContext(host.resources.configuration)
        assertTrue(other is ContextWrapper)
        other.unregisterReceiver(receiver)
        host.sendBroadcast(Intent("test.PING"))
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(1, received)
    }
}
