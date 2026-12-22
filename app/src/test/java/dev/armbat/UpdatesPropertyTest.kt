// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.net.InetAddress
import java.net.ServerSocket
import java.security.MessageDigest
import kotlin.random.Random
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** A download is the published file or nothing, however the network cuts it up. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class UpdatesPropertyTest {
    private val context = RuntimeEnvironment.getApplication()

    /** What the server answers next, written in these pieces, and how often it was asked. */
    @Volatile private var answer: List<ByteArray> = emptyList()

    @Volatile private var asked = 0

    private val server = ServerSocket(0, 50, InetAddress.getLoopbackAddress())
    private val url = "http://127.0.0.1:${server.localPort}/a"

    init {
        Thread {
            while (true) {
                val client = runCatching { server.accept() }.getOrNull() ?: return@Thread
                runCatching {
                    client.use {
                        client.tcpNoDelay = true
                        val request = client.getInputStream().bufferedReader()
                        while (request.readLine().orEmpty().isNotEmpty()) Unit
                        asked++
                        for (piece in answer) {
                            client.getOutputStream().write(piece)
                            client.getOutputStream().flush()
                        }
                        client.shutdownOutput()
                    }
                }
            }
        }.apply { isDaemon = true }.start()
    }

    @After
    fun close() = server.close()

    private fun Random.pieces(all: ByteArray): List<ByteArray> {
        val cuts = List(nextInt(6)) { nextInt(all.size + 1) } + listOf(0, all.size)
        return cuts.sorted().zipWithNext { from, to -> all.copyOfRange(from, to) }.filter { it.isNotEmpty() }
    }

    /** An HTTP answer with [body], its length told up front or by chunks. */
    private fun Random.reply(body: ByteArray): ByteArray {
        val head = "HTTP/1.1 200 OK\r\nConnection: close\r\n"
        if (nextBoolean()) return (head + "Content-Length: ${body.size}\r\n\r\n").toByteArray() + body
        return pieces(body).fold((head + "Transfer-Encoding: chunked\r\n\r\n").toByteArray()) { all, piece ->
            all + "${Integer.toHexString(piece.size)}\r\n".toByteArray() + piece + "\r\n".toByteArray()
        } + "0\r\n\r\n".toByteArray()
    }

    @Test
    fun aDownloadIsTheWholeFileOrNone() = forAll(cases = 150) { random ->
        val folder = File(context.cacheDir, "updates").apply { deleteRecursively(); mkdirs() }
        val apk = random.nextBytes(1 + random.nextInt(4000))
        fun changed() = apk.copyOf().also { it[random.nextInt(it.size)]++ }
        val digest = "sha256:" + MessageDigest.getInstance("SHA-256").digest(apk).joinToString("") { "%02x".format(it) }
        val update = Updates.Update("v0.1.4", "armbat-0.1.4-9.apk", url, apk.size.toLong(), digest)
        // Left by an earlier try: this file, a nightly of the same name, or an older version's.
        val before = random.nextInt(4)
        val target = File(folder, update.assetName)
        if (before == 1) target.writeBytes(apk)
        if (before == 2) target.writeBytes(changed())
        val older = File(folder, "armbat-0.1.3-8.apk")
        if (before == 3) older.writeBytes(apk)

        val broken = random.nextInt(4)
        val whole = random.reply(if (broken == 1) changed() else apk)
        answer = random.pieces(if (broken == 0) whole.copyOf(random.nextInt(whole.size - 5)) else whole)
        val askedBefore = asked
        val told = ArrayList<Int>()
        val file = runCatching { runBlocking { Updates.download(context, update) { told.add(it) } } }.getOrNull()
        if (before == 1) assertEquals("a good file is not fetched again", askedBefore, asked)
        if (before == 1 || broken > 1) assertTrue("the file came whole", file != null)
        if (file != null) {
            assertArrayEquals(apk, file.readBytes())
            assertEquals(100, told.last())
            assertEquals(told.sorted(), told)
        } else {
            assertTrue("no part of a file stays", !target.exists())
        }
        if (before == 3) assertTrue("the older version goes", !older.exists())
    }

    /** The module's update.json is read whole or not at all: a cut one never names a version. */
    @Test
    fun aModuleAnswerReadsTheSameInPieces() = forAll(cases = 150) { random ->
        val info = ModuleUpdates.Info("0.${random.nextInt(9)}.${random.nextInt(99)}", 1 + random.nextInt(99_999), "https://x/${random.nextInt()}.zip")
        val text = "{\n  \"version\": \"${info.version}\",\n  \"zipUrl\": \"${info.zipUrl}\",\n  \"note\": \"漢é\",\n  \"versionCode\": ${info.versionCode}\n}"
        val bytes = text.toByteArray()
        answer = random.pieces(random.reply(bytes))
        assertEquals(info, ModuleUpdates.fetch(url))
        answer = random.pieces(random.reply(bytes.copyOf(random.nextInt(bytes.size))))
        assertTrue(runCatching { ModuleUpdates.fetch(url) }.isFailure)
    }
}
