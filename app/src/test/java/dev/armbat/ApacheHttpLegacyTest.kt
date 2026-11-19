// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * Which archives get the platform's Apache HTTP client ahead of their own dex.
 * A device adds it for a target below 28 only: Clash of Clans (target 23)
 * ships the SDK's throwing stubs of those classes and needs the real ones
 * first, while an archive that targets 28 or later and bundles its own
 * httpclient must keep its copy.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ApacheHttpLegacyTest {
    private val jar = "/system/framework/org.apache.http.legacy.jar"
    private val shared = arrayOf("/product/app/WebViewGoogle/WebViewGoogle.apk", jar)

    @Test
    fun olderTargetGetsTheListedJar() {
        assertEquals(jar, GuestLauncher.apacheHttpLegacy(shared, 23))
        assertEquals(jar, GuestLauncher.apacheHttpLegacy(shared, 27))
    }

    @Test
    fun currentOrUnknownTargetKeepsItsOwnClasses() {
        assertNull(GuestLauncher.apacheHttpLegacy(shared, 28))
        assertNull(GuestLauncher.apacheHttpLegacy(shared, 34))
        assertNull(GuestLauncher.apacheHttpLegacy(shared, 0))
    }
}
