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

    /**
     * Android asks a window's context whether its application gets Back as a callback or as a key. The container asks for
     * the callback; Minecraft PE's text field waits for the key (onKeyPreIme), as every old game's dialog does.
     */
    @Test
    @Config(sdk = [33, 35])
    fun backReachesTheGuestAsItsOwnManifestSays() {
        fun rule(of: ApplicationInfo) = ApplicationInfo::class.java.getMethod("isOnBackInvokedCallbackEnabled").invoke(of) as Boolean
        val container = app.applicationInfo
        for (ours in listOf(true, false)) {
            for (theirs in listOf(true, false)) {
                setBackRule(container, ours)
                val archive = ApplicationInfo().apply { packageName = "com.example.game" }
                setBackRule(archive, theirs)
                assertEquals("container $ours", theirs, rule(guest(archive).applicationInfo))
                assertEquals("the container keeps its own", ours, rule(container))
            }
        }
    }

    private fun setBackRule(info: ApplicationInfo, callback: Boolean) {
        ApplicationInfo::class.java.getMethod("setEnableOnBackInvokedCallback", Boolean::class.javaPrimitiveType).invoke(info, callback)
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
