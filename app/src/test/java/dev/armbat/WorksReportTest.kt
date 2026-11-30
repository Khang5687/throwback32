// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * "Does this game work?" answers: the row the works_reports table takes
 * (supabase/migrations/20261201001500_works_reports.sql) and the request that
 * carries it, against a local server standing in for Supabase.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class WorksReportTest {
    private val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0)
    private val requests = mutableListOf<Triple<Map<String, String?>, String, String>>()
    private var answer = 201

    init {
        server.createContext("/rest/v1/works_reports") { exchange ->
            val headers = listOf("apikey", "Authorization", "Prefer", "Content-Type")
                .associateWith { exchange.requestHeaders.getFirst(it) }
            requests += Triple(headers, exchange.requestMethod, exchange.requestBody.readBytes().toString(Charsets.UTF_8))
            exchange.sendResponseHeaders(answer, -1)
            exchange.close()
        }
        server.start()
    }

    @After
    fun stop() = server.stop(0)

    private val url get() = "http://127.0.0.1:${server.address.port}/rest/v1/works_reports"

    private fun report(note: String = "", label: String = "Angry Birds") = WorksReport(
        id = "0A1B2C3D",
        game = WorksReport.Game("com.rovio.angrybirds", label, "2.9.1"),
        verdict = WorksReport.Verdict.PARTLY,
        phone = WorksReport.Phone("OnePlus", "CPH2653", "16", 36),
        app = WorksReport.App("0.1.3", WorksReport.Mode.MODULE),
        note = note,
    )

    @Test
    fun rowHasTheTablesFieldsAndNoMore() {
        val json = report(note = "sound cuts out").toJson()
        assertEquals(setOf("id", "schema", "game", "verdict", "phone", "app", "note"), json.keys().asSequence().toSet())
        assertEquals(1, json.getInt("schema"))
        assertEquals("partly", json.getString("verdict"))
        assertEquals("com.rovio.angrybirds", json.getJSONObject("game").getString("package"))
        assertEquals("CPH2653", json.getJSONObject("phone").getString("model"))
        assertEquals(36, json.getJSONObject("phone").getInt("sdk"))
        assertEquals("module", json.getJSONObject("app").getString("mode"))
        assertEquals("sound cuts out", json.getString("note"))
    }

    @Test
    fun textsAreCutToTheTablesLimits() {
        val json = report(label = "L".repeat(150)).toJson()
        assertEquals(100, json.getJSONObject("game").getString("label").length)
    }

    @Test
    fun answerFromThisPhoneCutsAndRedactsTheNote() {
        val game = WorksReport.Game("com.rovio.angrybirds", "Angry Birds", "2.9.1")
        val long = WorksReport.of(game, WorksReport.Verdict.WORKS, WorksReport.Mode.APP, "x".repeat(400))
        assertEquals(WorksReport.NOTE_MAX, long.note.length)
        assertTrue(Regex("^[0-9A-F]{8}$").matches(long.id))
        val mail = WorksReport.of(game, WorksReport.Verdict.WORKS, WorksReport.Mode.APP, "  crashes, mail me at a.b@example.com ")
        assertEquals("crashes, mail me at <email>", mail.note)
    }

    @Test
    fun sendPostsTheRowWithThePublishableKeyAndAsksForNoRowBack() {
        val result = WorksReport.send(report(), url, "sb_publishable_test")
        assertTrue(result.isSuccess)
        val (headers, method, body) = requests.single()
        assertEquals("POST", method)
        assertEquals("sb_publishable_test", headers["apikey"])
        assertNull(headers["Authorization"])
        assertEquals("return=minimal", headers["Prefer"])
        assertEquals("application/json", headers["Content-Type"])
        assertEquals("0A1B2C3D", JSONObject(body).getString("id"))
    }

    @Test
    fun refusedRowIsAFailure() {
        answer = 401
        val result = WorksReport.send(report(), url, "sb_publishable_test")
        assertFalse(result.isSuccess)
        assertEquals("server answered 401", result.exceptionOrNull()?.message)
    }

    @Test
    fun buildWithoutAKeyDoesNotSend() {
        assertFalse(WorksReport.send(report(), url, "").isSuccess)
        assertTrue(requests.isEmpty())
    }
}
