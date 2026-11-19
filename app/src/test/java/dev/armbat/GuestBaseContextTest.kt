// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ApplicationInfo
import android.content.res.Resources
import android.hardware.display.DisplayManager
import android.view.Display
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * The guest context wraps the container's activity, but the guest's
 * Application and services sit on it and must not find that activity below
 * them: TikTok walks getBaseContext() from its Application to an Activity and
 * reads its own string through it, which the container's resources lack.
 * Chrome walks on to the first context that is no wrapper and reads its own
 * integer through that context's resources, so those must be the archive's.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestBaseContextTest {
    @Test
    fun belowTheGuestContextIsNoActivityAndTheArchivesResources() {
        val host = Robolectric.buildActivity(Activity::class.java).create().get()
        val archive = ApplicationInfo().apply { packageName = "com.zhiliaoapp.musically" }
        @Suppress("DEPRECATION")
        val guestResources = Resources(host.assets, host.resources.displayMetrics, host.resources.configuration)
        var context: Context? = GuestLauncher.GuestContext(
            host,
            guestResources,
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
        while (context is ContextWrapper) {
            assertFalse("reached ${context.javaClass.name}", context is Activity)
            context = context.baseContext
        }
        assertSame(guestResources, context!!.resources)
    }
}
