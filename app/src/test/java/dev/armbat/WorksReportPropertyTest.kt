// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import kotlin.random.Random
import org.json.JSONObject
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** The works table takes any answer, and its note says nothing private. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class WorksReportPropertyTest {
    private val pieces = listOf("a", " ", "é", "漢", "🎮", "\"", "\\", "\n", "\u0001", "user=me ", "a@b.co ")

    private fun Random.words(most: Int): String {
        val out = StringBuilder()
        val length = nextInt(most + 1)
        while (out.length < length) out.append(pieces.random(this))
        return out.toString()
    }

    /** The checks of supabase/migrations/20261201001500_works_reports.sql. */
    @Test
    fun theTableTakesAnyAnswer() = forAll { random ->
        val row = WorksReport.of(
            WorksReport.Game("com." + random.words(300), random.words(300), random.words(200)),
            WorksReport.Verdict.entries.random(random), WorksReport.Mode.entries.random(random), random.words(900), "00000000-0000-4000-8000-000000000000",
        ).copy(
            phone = WorksReport.Phone(random.words(100), random.words(100), random.words(30), 31),
            app = WorksReport.App("0.1.3" + random.words(60), WorksReport.Mode.APP),
        )
        val sent = JSONObject(String(row.toJson().toString().toByteArray(), Charsets.UTF_8))
        fun check(section: String, key: String, range: IntRange) {
            val value = (if (section.isEmpty()) sent else sent.getJSONObject(section)).getString(key)
            assertTrue("$section $key: $value", value.codePointCount(0, value.length) in range)
        }
        check("game", "package", 1..200)
        check("game", "label", 0..100)
        check("game", "version", 0..64)
        check("phone", "model", 1..64)
        check("phone", "android", 1..16)
        check("app", "version", 1..32)
        check("", "note", 0..300)
        // Android's org.json escapes '/' as well, so this is never less than the table counts.
        assertTrue(sent.toString().toByteArray().size + 100 <= 8192)
    }

    /** The note is redacted before it is cut: half an address is one nobody recognises. */
    @Test
    fun aNoteCutShortGivesNothingAway() = forAll { random ->
        val name = String(CharArray(8) { ('a'..'z').random(random) })
        val before = "It stops. ".repeat(33).take(260 + random.nextInt(60))
        val note = "$before $name@example.com in the menu"
        val sent = WorksReport.of(WorksReport.Game("a", "b", "c"), WorksReport.Verdict.BROKEN, WorksReport.Mode.APP, note, "x").note
        assertTrue(sent, (5..8).none { name.take(it) in sent } && sent.startsWith(before.take(250)))
    }
}
