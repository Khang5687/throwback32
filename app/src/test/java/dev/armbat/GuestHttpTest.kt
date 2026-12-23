// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.ConscryptMode

/**
 * A guest's address is opened as the guest wrote it, and a redirect from http
 * to https is followed, the one step the platform refuses; the guest then
 * sees the last answer, as after any redirect the platform follows.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
@ConscryptMode(ConscryptMode.Mode.OFF) // LocalServers uses the JDK's own TLS
class GuestHttpTest {
    private val servers = LocalServers()

    @After
    fun stop() = servers.close()

    private fun open(address: String) = GuestHttp.openConnection(URL(address)) as HttpURLConnection

    private fun redirect(path: String, location: String, code: Int = 301) {
        servers.replies[path] = Reply(code, location)
    }

    private val askedAddresses get() = servers.asked.map { it.address }

    @Test
    fun opensWhatTheGuestAskedAndWaitsToConnect() {
        for (address in listOf(
            "http://dl.gameloft.com/partners/androidmarket/d.cdn.php?product=2044&version=1.3.4",
            servers.address("http", "/file"),
            servers.address("https", "/file"),
        )) {
            val url = URL(address)
            assertSame(url, GuestHttp.openConnection(url).url)
        }
        assertEquals(emptyList<String>(), askedAddresses)
        assertEquals("sun.net.www.protocol.file.FileURLConnection", GuestHttp.openConnection(URL("file:/x")).javaClass.name)
    }

    /** Asphalt 8. */
    @Test
    fun followsHttpToHttps() {
        val file = servers.address("https", "/a8.amz?fix=get")
        redirect("/d.cdn.php?product=1780", file)
        servers.replies["/a8.amz?fix=get"] = Reply(200, body = "the data")
        val connection = open(servers.address("http", "/d.cdn.php?product=1780"))
        connection.connect()
        assertEquals(200, connection.responseCode)
        assertEquals("Said", connection.responseMessage)
        assertEquals(8, connection.contentLength)
        assertEquals("8", connection.getHeaderField("Content-Length"))
        assertEquals(listOf("/a8.amz?fix=get"), connection.headerFields["X-Path"])
        assertEquals("the data", connection.inputStream.reader().readText())
        assertEquals(file, connection.url.toString())
        assertEquals(listOf(servers.address("http", "/d.cdn.php?product=1780"), file), askedAddresses)
    }

    /**
     * Cars: Fast as Lightning, Shark Dash, Tank Battles, asked for under the
     * server's own name: the plain server here answers as its proxy.
     */
    @Test
    fun httpToHttpStaysThePlatforms() {
        val address = "http://dl.gameloft.com/d.cdn.php?product=2044"
        redirect(address, servers.address("http", "/cars.amz"))
        servers.replies["/cars.amz"] = Reply(200, body = "cars")
        val proxy = URL(servers.address("http", ""))
        val names = listOf("http", "https").flatMap { listOf("$it.proxyHost" to proxy.host, "$it.proxyPort" to "${proxy.port}") }
        val before = names.map { (name, value) -> name to System.setProperty(name, value) }
        try {
            val connection = open(address)
            assertEquals("cars", connection.inputStream.reader().readText())
            assertEquals(servers.address("http", "/cars.amz"), connection.url.toString())
        } finally {
            for ((name, value) in before) if (value == null) System.clearProperty(name) else System.setProperty(name, value)
        }
    }

    @Test
    fun neverGoesFromHttpsToHttp() {
        redirect("/start", servers.address("https", "/back"))
        redirect("/back", servers.address("http", "/file"))
        servers.replies["/file"] = Reply(200, body = "plain")
        for (from in listOf(servers.address("http", "/start"), servers.address("https", "/back"))) {
            val connection = open(from)
            assertEquals(301, connection.responseCode)
            assertEquals(servers.address("https", "/back"), connection.url.toString())
        }
        assertTrue(askedAddresses.none { it.endsWith("/file") })
    }

    @Test
    fun aLoopEndsInTheSameErrorEachTime() {
        redirect("/start", servers.address("https", "/loop"))
        redirect("/loop", servers.address("https", "/loop"))
        val connection = open(servers.address("http", "/start"))
        val first = assertThrows(IOException::class.java) { connection.responseCode }
        val requests = servers.asked.size
        assertTrue("$requests requests", requests in 10..25)
        assertSame(first, assertThrows(IOException::class.java) { connection.inputStream })
        assertNull(connection.getHeaderField("Location"))
        assertEquals(requests, servers.asked.size)
    }

    @Test
    fun aGuestThatFollowsItselfGetsTheRedirect() {
        redirect("/start", servers.address("https", "/file"), 302)
        val connection = open(servers.address("http", "/start"))
        connection.instanceFollowRedirects = false
        assertEquals(302, connection.responseCode)
        assertEquals(servers.address("https", "/file"), connection.getHeaderField("Location"))
        assertEquals(1, servers.asked.size)
    }

    @Test
    fun aPostIsNotSentOn() {
        redirect("/start", servers.address("https", "/file"))
        val connection = open(servers.address("http", "/start"))
        connection.doOutput = true
        connection.outputStream.use { it.write("score=1".toByteArray()) }
        assertEquals(301, connection.responseCode)
        assertEquals(listOf("POST score=1"), servers.asked.map { "${it.method} ${it.body}" })
    }

    @Test
    fun aHeadStaysAHead() {
        redirect("/start", servers.address("https", "/file"), 308)
        servers.replies["/file"] = Reply(200, body = "12345")
        val connection = open(servers.address("http", "/start"))
        connection.requestMethod = "HEAD"
        assertEquals(5, connection.contentLength)
        assertEquals(listOf("HEAD", "HEAD"), servers.asked.map { it.method })
    }

    @Test
    fun theRequestGoesAlongButItsSecretsStayWithTheirHost() {
        for ((path, host) in listOf("/same" to "127.0.0.1", "/other" to "localhost")) {
            servers.asked.clear()
            redirect(path, servers.address("https", "/file", host))
            servers.replies["/file"] = Reply(200)
            val connection = open(servers.address("http", path))
            connection.setRequestProperty("range", "bytes=0-1")
            connection.setRequestProperty("Range", "bytes=5-9")
            connection.setRequestProperty("Cookie", "id=1")
            connection.setRequestProperty("Authorization", "Basic eA==")
            connection.ifModifiedSince = 86_400_000
            connection.connectTimeout = 7_000
            connection.readTimeout = 8_000
            assertEquals(200, connection.responseCode)
            val last = servers.asked.last().headers
            assertEquals("bytes=5-9", last["range"])
            assertEquals("Fri, 02 Jan 1970 00:00:00 GMT", last["if-modified-since"])
            val secrets = if (path == "/same") listOf("id=1", "Basic eA==") else listOf(null, null)
            assertEquals(path, secrets, listOf(last["cookie"], last["authorization"]))
            assertEquals(listOf(7_000, 8_000), listOf(connection.connectTimeout, connection.readTimeout))
        }
    }
}
