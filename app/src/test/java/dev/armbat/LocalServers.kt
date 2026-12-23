// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.Closeable
import java.io.File
import java.io.IOException
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.security.KeyStore
import java.util.Collections
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.TrustManagerFactory
import kotlin.concurrent.thread

/** What the servers send for one path. */
internal class Reply(val code: Int, val location: String? = null, val body: String = "")

/** One request as a server saw it; header names in lower case. */
internal class Asked(val method: String, val address: String, val headers: Map<String, String>, val body: String)

/**
 * An http and an https server on this PC, both also under the name localhost,
 * so a test has two hosts. Its https certificate is trusted until [close].
 */
internal class LocalServers : Closeable {
    val asked: MutableList<Asked> = Collections.synchronizedList(ArrayList())
    val replies: MutableMap<String, Reply> = Collections.synchronizedMap(HashMap())

    private val trustedBefore = HttpsURLConnection.getDefaultSSLSocketFactory()
    private val loopback = InetAddress.getByName("127.0.0.1")
    private val plain = ServerSocket(0, 50, loopback)
    private val secure = tls.serverSocketFactory.createServerSocket(0, 50, loopback)

    init {
        HttpsURLConnection.setDefaultSSLSocketFactory(tls.socketFactory)
        serve(plain, "http")
        serve(secure, "https")
    }

    fun address(protocol: String, path: String, host: String = "127.0.0.1"): String =
        "$protocol://$host:${(if (protocol == "http") plain else secure).localPort}$path"

    override fun close() {
        plain.close()
        secure.close()
        HttpsURLConnection.setDefaultSSLSocketFactory(trustedBefore)
    }

    private fun serve(server: ServerSocket, protocol: String) {
        thread(isDaemon = true) {
            while (!server.isClosed) {
                try {
                    server.accept().use { answer(it, protocol) }
                } catch (_: IOException) {
                    // Closed, or a client that went away.
                }
            }
        }
    }

    private fun answer(client: Socket, protocol: String) {
        client.soTimeout = 10_000
        val input = client.getInputStream().buffered()
        val lines = generateSequence {
            val line = StringBuilder()
            while (true) {
                val byte = input.read()
                if (byte < 0 || byte == '\n'.code) break
                if (byte != '\r'.code) line.append(byte.toChar())
            }
            line.toString().ifEmpty { null }
        }.toList()
        if (lines.isEmpty()) return
        val (method, path) = lines[0].split(' ')
        val headers = lines.drop(1).associate { it.substringBefore(':').lowercase() to it.substringAfter(": ") }
        val sent = ByteArray(headers["content-length"]?.toInt() ?: 0)
        var got = 0
        while (got < sent.size) got += input.read(sent, got, sent.size - got).also { if (it < 0) return }
        asked += Asked(method, "$protocol://${headers["host"]}$path", headers, String(sent))
        val reply = replies[path] ?: Reply(404, body = "no $path")
        val head = "HTTP/1.1 ${reply.code} Said\r\nContent-Length: ${reply.body.length}\r\nX-Path: $path\r\n" +
            reply.location?.let { "Location: $it\r\n" }.orEmpty() + "Connection: close\r\n\r\n"
        client.getOutputStream().run {
            write((head + if (method == "HEAD") "" else reply.body).toByteArray())
            flush()
        }
    }

    private companion object {
        /** The JDK's own TLS on both ends, with a certificate made for this run. */
        val tls: SSLContext by lazy {
            val file = File.createTempFile("tb32-server", ".p12").apply { delete() }
            val password = "tb32test"
            val made = ProcessBuilder(
                File(System.getProperty("java.home"), "bin/keytool").path, "-genkeypair", "-alias", "server",
                "-keyalg", "EC", "-dname", "CN=localhost", "-ext", "san=dns:localhost,ip:127.0.0.1",
                "-validity", "2", "-storetype", "PKCS12", "-storepass", password, "-keystore", file.path,
            ).redirectErrorStream(true).start()
            val said = made.inputStream.reader().readText()
            check(made.waitFor() == 0) { "keytool made no certificate: $said" }
            val keys = KeyStore.getInstance("PKCS12", "SunJSSE")
            file.inputStream().use { keys.load(it, password.toCharArray()) }
            file.delete()
            val own = KeyManagerFactory.getInstance("SunX509", "SunJSSE")
            own.init(keys, password.toCharArray())
            val trusted = KeyStore.getInstance("PKCS12", "SunJSSE")
            trusted.load(null, null)
            trusted.setCertificateEntry("server", keys.getCertificate("server"))
            val trust = TrustManagerFactory.getInstance("PKIX", "SunJSSE")
            trust.init(trusted)
            SSLContext.getInstance("TLS", "SunJSSE").apply { init(own.keyManagers, trust.trustManagers, null) }
        }
    }
}
