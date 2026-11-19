// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.pm.ApplicationInfo
import android.hardware.display.DisplayManager
import android.view.Display
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * Framework code running in the guest's process reads the guest's target SDK
 * from its context's ApplicationInfo: FragmentManager refuses an anonymous
 * fragment only for targets above 25, which is how Unity 5.6 asks for
 * permissions. The guest context has to answer the archive's target, not the
 * container's.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestTargetSdkTest {
    private val app: Application = RuntimeEnvironment.getApplication()

    @Test
    fun guestContextAnswersTheArchivesTarget() {
        val archive = ApplicationInfo().apply {
            packageName = "com.example.unity"
            targetSdkVersion = 25
        }
        assertEquals(25, guest(archive).applicationInfo.targetSdkVersion)
    }

    @Test
    fun unknownTargetKeepsTheContainers() {
        val archive = ApplicationInfo().apply { packageName = "com.example.unknown" }
        assertEquals(app.applicationInfo.targetSdkVersion, guest(archive).applicationInfo.targetSdkVersion)
    }

    private fun guest(archive: ApplicationInfo): GuestLauncher.GuestContext =
        GuestLauncher.GuestContext(
            app,
            app.resources,
            javaClass.classLoader!!,
            "/nonexistent.apk",
            archive,
            null,
            app.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY),
            archive.packageName,
            startGuest = { false },
            services = GuestServices({ null }, { _, _, _ -> error("no services") }),
            slots = GuestSlots(
                app,
                "/nonexistent.apk",
                archive.packageName,
                GuestServiceProcesses.read(app, "/nonexistent.apk"),
                ownProcess = null,
            ),
            guestResourcesFor = { null },
        )
}
