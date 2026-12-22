// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.net.URL
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestHttpPropertyTest {
    /** A server that moved to https is asked there for the very same file; every other address is the guest's own. */
    @Test
    fun onlyTheProtocolOfAMovedServerChanges() = forAll { random ->
        val moved = random.nextBoolean()
        val name = if (moved) {
            "dl.gameloft.com".map { if (random.nextInt(4) == 0) it.uppercaseChar() else it }.joinToString("")
        } else {
            listOf("gameloft.com", "xdl.gameloft.com", "dl.gameloft.com.x.org", "localhost").random(random)
        }
        val port = listOf("", ":80", ":8080", ":443").random(random)
        val protocol = listOf("http", "http", "HTTP", "https").random(random)
        val file = if (random.nextInt(4) == 0) "" else "/a b/%2F..;x=1/漢//f.zip?u=http://dl.gameloft.com/&q=${random.nextInt()}?&"
        val url = URL("$protocol://$name$port$file")
        val opened = GuestHttp.address(url)
        if (moved && url.protocol == "http" && port in listOf("", ":80")) {
            assertEquals("https://$name$file", opened.toString())
        } else {
            assertSame(url, opened)
        }
    }
}
