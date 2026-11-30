// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/**
 * The launch checks ask at most once a day (UpdateRules.due), and the root
 * module's notice compares module/update.json with the installed module,
 * here against a local server standing in for raw.githubusercontent.com.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ModuleUpdatesTest {
    private val context = RuntimeEnvironment.getApplication()
    private val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)
    private var hits = 0
    private var body = UPDATE_JSON_0_2_3
    private var answer = 200

    init {
        server.createContext("/module/update.json") { exchange ->
            hits++
            val bytes = body.toByteArray()
            exchange.sendResponseHeaders(answer, if (answer == 200) bytes.size.toLong() else -1)
            if (answer == 200) exchange.responseBody.use { it.write(bytes) }
            exchange.close()
        }
        server.start()
    }

    @After
    fun stop() = server.stop(0)

    private val url get() = "http://127.0.0.1:${server.address.port}/module/update.json"

    private fun installed(code: Int) =
        RootModule.State("0.2.$code", code, running = true, onNextBoot = true, tango32On = false, tool = RootTool.KSU)

    private fun forgetLastCheck() {
        context.getSharedPreferences("updates", 0).edit().remove("module_checked_at").commit()
    }

    @Test
    fun dueOnceADayAndWhenTheClockWentBack() {
        val day = 24 * 60 * 60 * 1000L
        assertTrue(UpdateRules.due(0L, 1_000L, day))
        assertFalse(UpdateRules.due(10 * day, 10 * day + day - 1, day))
        assertTrue(UpdateRules.due(10 * day, 11 * day, day))
        assertTrue(UpdateRules.due(10 * day, 9 * day, day))
    }

    @Test
    fun parseReadsTheModulesUpdateFile() {
        val info = ModuleUpdates.parse(UPDATE_JSON_0_2_3)
        assertEquals(ModuleUpdates.Info("0.2.3", 5, "https://example.invalid/throwback32-0.2.3.zip"), info)
        assertTrue(ModuleUpdates.newer(info, installed(4)))
        assertFalse(ModuleUpdates.newer(info, installed(5)))
    }

    @Test
    fun newerModuleIsFoundAndTheDaysAnswerIsKept() {
        assertEquals("0.2.3", ModuleUpdates.check(context, installed(4), url)?.version)
        assertEquals(1, hits)
        // Same day: no second request, the kept answer still counts.
        assertEquals("0.2.3", ModuleUpdates.check(context, installed(4), url)?.version)
        assertEquals(1, hits)
        // Updated in the root manager meanwhile: no notice, still no request.
        assertNull(ModuleUpdates.check(context, installed(5), url))
        assertEquals(1, hits)
    }

    @Test
    fun failedRequestKeepsTheLastAnswerAndCountsAsTheDaysCheck() {
        ModuleUpdates.check(context, installed(4), url)
        forgetLastCheck()
        answer = 404
        assertEquals("0.2.3", ModuleUpdates.check(context, installed(4), url)?.version)
        assertEquals(2, hits)
        ModuleUpdates.check(context, installed(4), url)
        assertEquals(2, hits)
    }

    @Test
    fun sameOrOlderPublishedModuleShowsNothing() {
        body = UPDATE_JSON_0_2_3.replace("\"versionCode\": 5", "\"versionCode\": 3")
        assertNull(ModuleUpdates.check(context, installed(4), url))
    }

    private companion object {
        const val UPDATE_JSON_0_2_3 = """{
  "version": "0.2.3",
  "versionCode": 5,
  "zipUrl": "https://example.invalid/throwback32-0.2.3.zip",
  "changelog": "https://example.invalid/CHANGELOG.md"
}"""
    }
}
