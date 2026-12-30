// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationManager
import android.app.job.JobInfo
import android.content.Context
import com.sun.net.httpserver.HttpServer
import java.io.File
import java.io.IOException
import java.net.InetSocketAddress
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/** Who is told that a game got a fix, when, and how often. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class FixNoticesTest {
    private val context: Context = RuntimeEnvironment.getApplication()
    private val manager = context.getSystemService(NotificationManager::class.java)

    /** The installed app, and a release newer than it. */
    private val now = BuildConfig.VERSION_CODE
    private val later = now + 1
    private val game = "com.example.game"

    private var body = ""
    private var requests = 0
    private var agent = ""
    private var day = 0L
    private val server = HttpServer.create(InetSocketAddress("127.0.0.1", 0), 0).apply {
        createContext("/fixes.json") { exchange ->
            requests++
            agent = exchange.requestHeaders.getFirst("User-Agent").orEmpty()
            val bytes = body.toByteArray()
            exchange.sendResponseHeaders(200, bytes.size.toLong())
            runCatching { exchange.responseBody.use { it.write(bytes) } }
            exchange.close()
        }
        start()
    }
    private val url get() = "http://127.0.0.1:${server.address.port}/fixes.json"

    @After
    fun stop() = server.stop(0)

    private fun list(code: Int, versions: String = """["2.0"]""", side: String = "app") =
        """{"format":1,"fixes":[{"package":"$game","versions":$versions,"$side":{"code":$code,"name":"v$code"}}]}"""

    private fun wish(had: Int = now - 1, version: String = "2.0", mode: WorksReport.Mode = WorksReport.Mode.APP) =
        FixStore.wish(context, FixStore.Wish(game, "Game", version, mode, had))

    /** The next day's look. */
    private fun check(release: Int? = null) = FixCheck.run(context, null, url, ++day * UpdateRules.DAY_MS) { release }

    private fun notices(): List<String> =
        shadowOf(manager).allNotifications.map { it.extras.getCharSequence(Notification.EXTRA_TEXT).toString() }

    private fun words(id: Int, code: Int) = context.getString(id, "v$code")

    @Test
    fun aWishAndAnInstalledFixMakeOneNoticeAndNeverTwo() {
        body = list(now)
        wish()
        check()
        assertEquals(listOf(words(R.string.fix_notice_ready, now)), notices())
        manager.cancelAll()
        check()
        FixNotices.tell(context)
        // Ticked again for the same fix, by a player who had not taken it yet.
        wish()
        check()
        assertEquals(emptyList<String>(), notices())
    }

    @Test
    fun aFixThatIsNotReleasedIsNotTold() {
        body = list(later)
        wish()
        check(release = now)
        assertEquals(emptyList<String>(), notices())
        assertNull(FixNotices.load(context).line(game, "2.0", WorksReport.Mode.APP))
        // Released: the notice says it is in an update, not that it is fixed here.
        check(release = later)
        assertEquals(listOf(words(R.string.fix_notice_update, later)), notices())
    }

    @Test
    fun theAppUpdatedBetweenCheckAndTapOffersNoUpdate() {
        val fixes = FixList.parse(list(11))!!
        assertEquals(false, FixList.find(fixes, game, "2.0", WorksReport.Mode.APP, Have(10, 11))!!.ready)
        assertEquals(true, FixList.find(fixes, game, "2.0", WorksReport.Mode.APP, Have(11, 11))!!.ready)
    }

    @Test
    fun anotherGameVersionIsLeftAlone() {
        body = list(now)
        wish(version = "3.0")
        check()
        assertEquals(emptyList<String>(), notices())
        assertNull(FixNotices.load(context).line(game, "3.0", WorksReport.Mode.APP))
        assertTrue(FixStore.wished(context, game, "3.0", WorksReport.Mode.APP))
        // No versions named: all of them.
        body = list(now, versions = "[]")
        check()
        assertEquals(1, notices().size)
    }

    @Test
    fun aFixTheGameAlreadyFailedWithIsNotNews() {
        body = list(now)
        wish(had = now)
        check()
        assertEquals(emptyList<String>(), notices())
    }

    @Test
    fun aBrokenHugeOrOtherFormatFileChangesNothing() {
        body = list(now)
        check()
        val kept = FixStore.list(context)
        assertEquals(1, kept.size)
        wish()
        manager.cancelAll()
        FixStore.unwish(context, game, "2.0", WorksReport.Mode.APP)
        for (bad in listOf(
            "{",
            "<html>",
            """{"format":2,"fixes":[]}""",
            """{"format":"1","fixes":[]}""",
            """{"format":1,"fixes":[{"package":"$game"}]}""",
            """{"format":1,"fixes":[{"package":"$game","app":{"code":"9","name":"x"}}]}""",
            """{"format":1,"fixes":[{"package":"$game","app":{"code":1,"name":"${"x".repeat(33)}"}}]}""",
            """{"format":1,"fixes":[{"package":"$game","app":{"code":1,"name":"x"},"tip":{"en":"a\nb"}}]}""",
        )) {
            body = bad
            assertEquals(bad, "the list is refused", check())
            assertEquals(bad, kept, FixStore.list(context))
        }
        body = list(now) + " ".repeat(FixList.MAX_BYTES)
        assertThrows(IOException::class.java) { check() }
        assertEquals(kept, FixStore.list(context))
    }

    @Test
    fun offlineKeepsTheListAndTheWish() {
        body = list(later)
        wish()
        check(release = now)
        val kept = FixStore.list(context)
        server.stop(0)
        assertThrows(IOException::class.java) { check(release = later) }
        assertEquals(kept, FixStore.list(context))
        assertTrue(FixStore.wished(context, game, "2.0", WorksReport.Mode.APP))
    }

    @Test
    fun withoutNotificationsHomeSaysItUntilItIsClosed() {
        shadowOf(manager).setNotificationsEnabled(false)
        body = list(now)
        wish()
        check()
        assertEquals(emptyList<String>(), notices())
        val line = FixNotices.homeLines(context, FixNotices.load(context)).single()
        assertEquals(game, line.packageName)
        FixNotices.close(context, game, WorksReport.Mode.APP, line.found.at.code)
        assertTrue(FixNotices.homeLines(context, FixNotices.load(context)).isEmpty())
        // Allowed afterwards: what the player closed is not told again.
        shadowOf(manager).setNotificationsEnabled(true)
        check()
        assertEquals(emptyList<String>(), notices())
    }

    /** Only the daily job runs by the clock, and by the platform's: a phone's date changes nothing. */
    @Test
    fun aWishFromAWrongDateIsTold() {
        body = list(now)
        FixStore.wish(context, FixStore.Wish(game, "Game", "2.0", WorksReport.Mode.APP, now - 1, Long.MAX_VALUE))
        check()
        assertEquals(1, notices().size)
    }

    @Test
    fun theQuietLineGoesWhenTheGameWasPlayedWithTheFix() {
        body = list(later)
        check()
        FixStore.setReleased(context, WorksReport.Mode.APP, later)
        // Played with a version without the fix: the line stays.
        FixNotices.played(context, game, "2.0", WorksReport.Mode.APP)
        assertNotNull(FixNotices.load(context).line(game, "2.0", WorksReport.Mode.APP))
        body = list(now)
        check()
        assertNotNull(FixNotices.load(context).line(game, "2.0", WorksReport.Mode.APP))
        FixNotices.played(context, game, "2.0", WorksReport.Mode.APP)
        assertNull(FixNotices.load(context).line(game, "2.0", WorksReport.Mode.APP))
    }

    @Test
    fun aModuleWishGoesByTheModulesVersion() {
        body = list(9, side = "module")
        wish(had = 8, mode = WorksReport.Mode.MODULE)
        // Nobody read the module's version: nothing can be said of it.
        check(release = 9)
        assertEquals(emptyList<String>(), notices())
        FixStore.setModule(context, 8)
        check(release = 9)
        assertEquals(listOf(words(R.string.fix_notice_update_module, 9)), notices())
    }

    @Test
    fun checksOffAskOnlyWhileAWishWaits() {
        Updates.setAuto(context, false)
        body = list(now)
        check()
        assertEquals(0, requests)
        wish()
        check()
        assertEquals(1, requests)
        assertEquals(1, notices().size)
    }

    private fun report(id: String, versionCode: Int, sent: Boolean = true) = CrashReport(
        id = id,
        time = 1,
        playMillis = 0,
        game = CrashReport.Game(game, "Game", "2.0"),
        app = CrashReport.AppBuild("v", versionCode, "", "release", ""),
        phone = CrashReport.Phone("m", "b", "m", "14", 34, 4096, "s"),
        crash = CrashReport.Crash(CrashKind.JAVA, null, "p", "crash"),
        frames = emptyList(),
        log = emptyList(),
        sent = if (sent) CrashReport.Sent(1, null, null) else null,
    )

    @Test
    fun onlyReportsSentBeforeTheBoxGetALineOnHome() {
        body = list(now)
        check()
        CrashReports.save(context, report("0000000A", now - 1))
        val line = FixNotices.homeLines(context, FixNotices.load(context)).single()
        assertEquals(game, line.packageName)
        assertEquals(emptyList<String>(), notices())
        FixNotices.close(context, game, WorksReport.Mode.APP, now)
        assertTrue(FixNotices.homeLines(context, FixNotices.load(context)).isEmpty())
        // A later report had the box: it makes no line, also for a later fix.
        CrashReports.save(context, report("0000000B", now - 1))
        File(context.filesDir, "crash-reports/0000000A.json").delete()
        body = list(later)
        check()
        FixStore.setReleased(context, WorksReport.Mode.APP, later)
        assertTrue(FixNotices.homeLines(context, FixNotices.load(context)).isEmpty())
    }

    /** GitHub's count of the downloads is read as a number of phones a day. */
    @Test
    fun aPhoneTakesTheListOnceADayAndNamesNothing() {
        fun look(address: String = url) = FixCheck.run(context, null, address, 10 * UpdateRules.DAY_MS + 5) { null }
        // No answer: nothing was counted, so the next try asks again.
        assertThrows(IOException::class.java) { look("http://127.0.0.1:1/fixes.json") }
        // A full answer, refused all the same: that was today's download.
        body = "{"
        look()
        body = list(now)
        wish()
        look()
        assertEquals(1, requests)
        assertTrue(agent, "Armbat" !in agent && "Throwback" !in agent)
        FixCheck.run(context, null, url, 11 * UpdateRules.DAY_MS) { null }
        assertEquals(2, requests)
        assertEquals(1, notices().size)
    }

    @Test
    fun theJobRunsDailyOnAnyNetwork() {
        val job = FixCheck.job(context)
        assertEquals(UpdateRules.DAY_MS, job.intervalMillis)
        assertEquals(JobInfo.NETWORK_TYPE_ANY, @Suppress("DEPRECATION") job.networkType)
        assertTrue(job.isPersisted)
    }

    @Test
    fun thePublishedListIsOneTheAppTakes() {
        val file = listOf(File("../fixes.json"), File("fixes.json")).firstOrNull { it.isFile }
            ?: File(System.getProperty("tb.root", "."), "fixes.json")
        assertNotNull(file.path, FixList.parse(file.readText()))
    }
}
