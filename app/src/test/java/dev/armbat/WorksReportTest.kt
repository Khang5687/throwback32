// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import com.sun.net.httpserver.HttpServer
import java.net.InetSocketAddress
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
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

    /** A server whose table has no log column (PostgREST: 400, PGRST204). */
    private var knowsLog = true

    init {
        server.createContext("/rest/v1/works_reports") { exchange ->
            val headers = listOf("apikey", "Authorization", "Prefer", "Content-Type")
                .associateWith { exchange.requestHeaders.getFirst(it) }
            val body = exchange.requestBody.readBytes().toString(Charsets.UTF_8)
            requests += Triple(headers, exchange.requestMethod, body)
            exchange.sendResponseHeaders(if (!knowsLog && JSONObject(body).has("log")) 400 else answer, -1)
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
        installId = "3f2b8c1e-7d4a-4e5f-9a6b-0c1d2e3f4a5b",
    )

    /** The table's check on install_id (supabase/migrations/20261201011500_works_install_id.sql). */
    private val tableInstallId = Regex("^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$")

    @Test
    fun rowHasTheTablesFieldsAndNoMore() {
        val json = report(note = "sound cuts out").toJson()
        assertEquals(
            setOf("id", "schema", "game", "verdict", "phone", "app", "note", "install_id"),
            json.keys().asSequence().toSet(),
        )
        assertEquals(2, json.getInt("schema"))
        assertEquals("partly", json.getString("verdict"))
        assertEquals("com.rovio.angrybirds", json.getJSONObject("game").getString("package"))
        assertEquals("CPH2653", json.getJSONObject("phone").getString("model"))
        assertEquals(36, json.getJSONObject("phone").getInt("sdk"))
        assertEquals("module", json.getJSONObject("app").getString("mode"))
        assertEquals("sound cuts out", json.getString("note"))
        assertEquals("3f2b8c1e-7d4a-4e5f-9a6b-0c1d2e3f4a5b", json.getString("install_id"))
    }

    @Test
    fun textsAreCutToTheTablesLimits() {
        val json = report(label = "L".repeat(150)).toJson()
        assertEquals(100, json.getJSONObject("game").getString("label").length)
    }

    @Test
    fun answerFromThisPhoneCutsAndRedactsTheNote() {
        val game = WorksReport.Game("com.rovio.angrybirds", "Angry Birds", "2.9.1")
        val id = "3f2b8c1e-7d4a-4e5f-9a6b-0c1d2e3f4a5b"
        val long = WorksReport.of(game, WorksReport.Verdict.WORKS, WorksReport.Mode.APP, "x".repeat(400), id)
        assertEquals(WorksReport.NOTE_MAX, long.note.length)
        assertTrue(Regex("^[0-9A-F]{8}$").matches(long.id))
        assertEquals(id, long.installId)
        val mail = WorksReport.of(game, WorksReport.Verdict.WORKS, WorksReport.Mode.APP, "  crashes, mail me at a.b@example.com ", id)
        assertEquals("crashes, mail me at <email>", mail.note)
    }

    @Test
    fun installIdIsOneRandomUuidPerInstallUntilClearData() {
        val context = RuntimeEnvironment.getApplication()
        val first = WorksReport.installId(context)
        assertTrue(first, tableInstallId.matches(first))
        assertEquals(first, WorksReport.installId(context))
        // "Clear data" empties the app's settings: the next answer gets a new number.
        context.getSharedPreferences("works", Context.MODE_PRIVATE).edit().clear().commit()
        val second = WorksReport.installId(context)
        assertTrue(second, tableInstallId.matches(second))
        assertNotEquals(first, second)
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

    private val log = listOf("2026-12-26 10:00:00.001 I/Armbat     tid=100   main       launch: start com.rovio.angrybirds from /x.apk")

    private fun answered(verdict: WorksReport.Verdict, log: List<String>, addLog: Boolean) = WorksReport.of(
        WorksReport.Game("com.rovio.angrybirds", "Angry Birds", "2.9.1"),
        verdict, WorksReport.Mode.APP, "", "3f2b8c1e-7d4a-4e5f-9a6b-0c1d2e3f4a5b", log, addLog,
    )

    @Test
    fun logGoesOnlyWhenTickedAndTheAnswerIsNotWorks() {
        for (verdict in WorksReport.Verdict.entries) {
            for (ticked in listOf(false, true)) {
                requests.clear()
                assertTrue(WorksReport.send(answered(verdict, log, ticked), url, "sb_publishable_test").isSuccess)
                val sent = JSONObject(requests.single().third)
                if (ticked && verdict != WorksReport.Verdict.WORKS) {
                    assertEquals(log, sent.getJSONArray("log").let { lines -> List(lines.length()) { lines.getString(it) } })
                } else {
                    assertFalse("$verdict, ticked $ticked", sent.has("log"))
                }
            }
        }
    }

    @Test
    fun answerCountsOnAServerWithoutTheLogColumn() {
        knowsLog = false
        val taken = WorksReport.send(answered(WorksReport.Verdict.BROKEN, log, true), url, "sb_publishable_test").getOrThrow()
        assertEquals(emptyList<String>(), taken.log)
        assertEquals(listOf(true, false), requests.map { JSONObject(it.third).has("log") })
        requests.clear()
        // Without a log there is nothing to leave out: one refusal is the answer.
        answer = 400
        assertFalse(WorksReport.send(answered(WorksReport.Verdict.BROKEN, log, false), url, "sb_publishable_test").isSuccess)
        assertEquals(1, requests.size)
        requests.clear()
        // A server that is down says nothing about the log.
        knowsLog = true
        answer = 503
        assertFalse(WorksReport.send(answered(WorksReport.Verdict.BROKEN, log, true), url, "sb_publishable_test").isSuccess)
        assertEquals(1, requests.size)
    }

    @Test
    fun buildWithoutAKeyDoesNotSend() {
        assertFalse(WorksReport.send(report(), url, "").isSuccess)
        assertTrue(requests.isEmpty())
    }
}
