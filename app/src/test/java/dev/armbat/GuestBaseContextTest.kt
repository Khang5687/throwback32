// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ApplicationInfo
import android.hardware.display.DisplayManager
import android.view.Display
import org.junit.Assert.assertFalse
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
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestBaseContextTest {
    @Test
    fun noActivityBelowTheGuestContext() {
        val host = Robolectric.buildActivity(Activity::class.java).create().get()
        val archive = ApplicationInfo().apply { packageName = "com.zhiliaoapp.musically" }
        var context: Context? = GuestLauncher.GuestContext(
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
        while (context is ContextWrapper) {
            assertFalse("reached ${context.javaClass.name}", context is Activity)
            context = context.baseContext
        }
    }
}
