// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.net.HttpURLConnection
import java.net.URL
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.ConscryptMode

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
@ConscryptMode(ConscryptMode.Mode.OFF) // LocalServers uses the JDK's own TLS
class GuestHttpPropertyTest {
    private class Stop(val protocol: String, val host: String, val path: String)

    /**
     * A guest sent from server to server ends where the rule says: on within
     * one protocol, on from http to https for a GET or HEAD, no further from
     * https to http. (Asphalt 8 stopped before https; opening its address as
     * https from the start stopped Cars: Fast as Lightning before http.)
     */
    @Test
    fun aGuestEndsWhereTheRuleSays() = LocalServers().use { servers ->
        forAll(300) { random ->
            servers.asked.clear()
            servers.replies.clear()
            var secure = random.nextInt(8) == 0
            val stops = List(1 + random.nextInt(7)) { index ->
                // Rarely away from https again, or most chains would end there.
                if (index > 0) secure = if (secure) random.nextInt(6) != 0 else random.nextInt(3) == 0
                Stop(if (secure) "https" else "http", listOf("127.0.0.1", "localhost").random(random), "/$index?x=%20$index")
            }
            fun address(stop: Stop) = servers.address(stop.protocol, stop.path, stop.host)
            val method = listOf("GET", "GET", "HEAD", "POST").random(random)
            val follow = random.nextInt(6) != 0
            for ((from, to) in stops.zipWithNext()) {
                val near = from.protocol == to.protocol && from.host == to.host
                // The JDK, this test's platform, does not know 308 and turns no 307 of a POST into a GET.
                val codes = if (from.protocol != to.protocol) listOf(301, 302, 307, 308) else listOf(300, 301, 302, 303)
                servers.replies[from.path] =
                    Reply(codes.random(random), if (near && random.nextBoolean()) to.path else address(to), "moved")
            }
            val end = Reply(listOf(200, 200, 206, 304, 404).random(random), body = "x".repeat(random.nextInt(20)))
            servers.replies[stops.last().path] = if (end.code == 304) Reply(304) else end

            // The model: how far the guest gets, one server at a time.
            var last = 0
            while (follow && last < stops.lastIndex) {
                val step = stops[last].protocol + ">" + stops[last + 1].protocol
                if (step == "https>http" || step == "http>https" && method == "POST") break
                last++
            }
            val path = stops.subList(0, last + 1).map(::address)
            val reply = servers.replies.getValue(stops[last].path)

            val connection = GuestHttp.openConnection(URL(address(stops[0]))) as HttpURLConnection
            connection.requestMethod = method
            connection.instanceFollowRedirects = follow
            connection.setRequestProperty("X-Game", "a8")
            connection.setRequestProperty("Cookie", "id=1")
            // Whatever the guest asks first, it gets the last answer.
            when (random.nextInt(5)) {
                0 -> connection.connect()
                1 -> assertEquals(stops[last].path, connection.getHeaderField("X-Path"))
                2 -> assertEquals(reply.body.length, connection.contentLength)
                3 -> assertEquals("Said", connection.responseMessage)
            }
            assertEquals(reply.code, connection.responseCode)
            assertEquals(path.last(), connection.url.toString())
            assertEquals(reply.location, connection.getHeaderField("Location"))
            val body = if (reply.code < 400) connection.inputStream else connection.errorStream
            val sent = if (method == "HEAD") "" else reply.body
            assertEquals(sent, body?.use { it.reader().readText() }.orEmpty())
            assertEquals(path, servers.asked.map { it.address })
            // Our own step is the one that enters https.
            val entered = (1..last).firstOrNull { stops[it].protocol == "https" && stops[it - 1].protocol == "http" }
            if (entered != null) {
                assertEquals("a8", servers.asked[entered].headers["x-game"])
                assertEquals(
                    if (stops[entered].host == stops[0].host) "id=1" else null,
                    servers.asked[entered].headers["cookie"],
                )
            }
        }
    }
}
