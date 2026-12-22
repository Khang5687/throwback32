// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.net.URL
import java.net.URLConnection
import java.util.concurrent.ConcurrentHashMap

/**
 * Where a guest's `URL.openConnection()` lands ([GuestDex]).
 *
 * Some game servers that still work have moved: the plain http address in the
 * archive answers with a redirect to https. The platform's HttpURLConnection
 * follows a redirect only within one protocol, so the guest gets the empty 301
 * body instead of its file. Asphalt 8's installer reads that as a file of 0
 * bytes, reports an error and starts over, for ever, while the 1.4 GB it wants
 * is still there behind the https address.
 *
 * For the servers known to answer this way the connection is opened as https
 * from the start; the certificate is checked as for any other connection. Every
 * other address goes to the platform unchanged.
 */
object GuestHttp {

    // Each one measured: the same path and query over https reaches the same
    // file, and over http only a redirect to https.
    private val MOVED_TO_HTTPS = setOf(
        "dl.gameloft.com",
    )

    private const val HTTP_PORT = 80

    private val logged = ConcurrentHashMap.newKeySet<String>()

    @JvmStatic
    fun openConnection(url: URL): URLConnection = address(url).openConnection()

    /** [url], or its https form when its server only redirects there. */
    internal fun address(url: URL): URL {
        if (url.protocol != "http" || (url.port != -1 && url.port != HTTP_PORT)) {
            return url
        }
        val host = url.host.lowercase()
        if (host !in MOVED_TO_HTTPS) {
            return url
        }
        if (logged.add(host)) {
            ArmbatLog.i("Armbat", "http: $host answers only over https; opening it there")
        }
        return URL("https", url.host, url.file)
    }
}
