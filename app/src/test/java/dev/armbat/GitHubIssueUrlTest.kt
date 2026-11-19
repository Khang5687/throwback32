// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.URLDecoder

/**
 * "Open GitHub issue" fills the new-issue form through the URL, which GitHub
 * and browsers cap; the link must stay under the cap whatever the report
 * holds, keep the facts, and say when the log did not fit.
 */
class GitHubIssueUrlTest {
    private fun report(logLines: Int, lineLength: Int = 120, note: String = "") = CrashReport(
        id = "A7F3C21B",
        time = 0L,
        playMillis = 360_000L,
        game = CrashReport.Game("com.dvloper.granny", "Granny", "1.8.0.1"),
        app = CrashReport.AppBuild("0.1.3", 4, "7e4e3f41b411", "release", ""),
        phone = CrashReport.Phone("OnePlus", "OnePlus", "CPH2653", "15", 35, 16384, "Qualcomm SM8750"),
        crash = CrashReport.Crash(CrashKind.NATIVE, 11, "libunity.so+0x3a1f4c", "crash-native"),
        frames = (1..30).map { "libunity.so+0x${(0x100000 + it).toString(16)}" },
        log = (1..logLines).map { "line $it " + "x".repeat(lineLength) },
        note = note,
    )

    private fun query(url: String, name: String): String =
        URLDecoder.decode(url.substringAfter("$name=").substringBefore('&'), "UTF-8")

    @Test
    fun shortReportFitsWhole() {
        val url = GitHubIssue.url(report(5))
        assertTrue(url.startsWith("https://github.com/Khang5687/throwback32/issues/new?title="))
        assertTrue(url.length <= GitHubIssue.MAX_URL)
        val body = query(url, "body")
        assertTrue(body.contains("line 5 "))
        assertTrue(body.contains("libunity.so+0x3a1f4c"))
        assertTrue(body.contains("#A7F3C21B"))
        assertFalse(body.contains("Please attach the full report"))
        assertEquals("Crash: Granny 1.8.0.1: Native crash at libunity.so+0x3a1f4c", query(url, "title"))
        assertFalse(url.contains('+'))
    }

    @Test
    fun longLogIsCutFromTheStartAndSaysSo() {
        val url = GitHubIssue.url(report(500))
        assertTrue(url.length <= GitHubIssue.MAX_URL)
        val body = query(url, "body")
        // The newest lines are the ones that explain the crash.
        assertTrue(body.contains("line 500 "))
        assertFalse(body.contains("line 1 "))
        assertTrue(body.contains("Please attach the full report"))
        assertTrue(body.contains("libunity.so+0x3a1f4c"))
    }

    @Test
    fun hugeNoteStillFits() {
        val url = GitHubIssue.url(report(500, note = "é".repeat(5000)))
        assertTrue(url.length <= GitHubIssue.MAX_URL)
        assertTrue(query(url, "body").contains("Granny 1.8.0.1"))
    }
}
