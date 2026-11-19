// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * What a guest learns about its own bitness. Facebook's SoLoader takes
 * Build.SUPPORTED_ABIS minus the ABIs of the bitness Process.is64Bit does not
 * report, and looks for the system libraries a packed library needs in
 * LD_LIBRARY_PATH (else /vendor/lib:/system/lib). With is64Bit true next to a
 * 32-bit SUPPORTED_ABIS it chose no ABI, unpacked none of its libraries, and
 * died on libbreakpad.so.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestProcessTest {

    @After
    fun reset() {
        GuestProcess.systemLibraries = null
    }

    @Test
    fun soLoaderPicksTheGuestAbi() {
        val sameBitness = if (GuestProcess.is64Bit()) setOf("arm64-v8a", "x86_64") else setOf("armeabi-v7a", "x86")
        val supported = arrayOf(GuestLauncher.GUEST_ABI, GuestLauncher.GUEST_ABI2)

        assertEquals(listOf("armeabi-v7a"), supported.filter { it in sameBitness })
    }

    /** The runtime builds the guest's /system/lib in `<codeCacheDir>/sysroot` (GuestSysroot). */
    @Test
    fun ldLibraryPathNamesTheGuestSystemLibraries() {
        val context = RuntimeEnvironment.getApplication()

        GuestLauncher.presentGuestAbi(context)

        assertEquals(File(context.codeCacheDir, "sysroot").absolutePath, GuestProcess.getenv("LD_LIBRARY_PATH"))
        assertEquals(System.getenv("PATH"), GuestProcess.getenv("PATH"))
    }

    @Test
    fun beforeLaunchTheEnvironmentIsTheProcesses() {
        assertEquals(System.getenv("LD_LIBRARY_PATH"), GuestProcess.getenv("LD_LIBRARY_PATH"))
    }
}
