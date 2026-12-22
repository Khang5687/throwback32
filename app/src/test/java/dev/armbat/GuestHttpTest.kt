// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.net.URL
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * A server that only redirects http to https is opened over https with the
 * same path and query, which carry what the game asks for; any other address,
 * a name that merely ends the same way included, stays as the guest wrote it.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestHttpTest {
    @Test
    fun movedServerKeepsPathAndQuery() {
        val asked = "dl.gameloft.com/partners/androidmarket/d.cdn.php?model=a%20b&product=1780&version=3.9.0"
        assertEquals("https://$asked", GuestHttp.address(URL("http://$asked")).toString())
        assertEquals("https://$asked", GuestHttp.address(URL("http://" + asked.replace(".com/", ".com:80/"))).toString())
    }

    @Test
    fun otherAddressesAreUntouched() {
        for (address in listOf(
            "http://example.com/file",
            "http://not-dl.gameloft.com/file",
            "http://dl.gameloft.com:8080/file",
            "https://dl.gameloft.com/file",
            "file:/sdcard/dl.gameloft.com",
        )) {
            val url = URL(address)
            assertSame(url, GuestHttp.address(url))
        }
    }
}
