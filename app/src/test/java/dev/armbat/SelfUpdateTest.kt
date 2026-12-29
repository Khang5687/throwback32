// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.app.job.JobScheduler
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.Uri
import android.os.Bundle
import android.os.Process
import java.io.File
import java.io.IOException
import java.time.Instant
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowNetworkCapabilities

/** When a release installs without a tap, and everything that keeps it from doing so. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class SelfUpdateTest {
    private val context: Context = RuntimeEnvironment.getApplication()

    private val out = Instant.parse("2027-01-10T12:00:00Z").toEpochMilli()
    private val day = UpdateRules.DAY_MS
    private val next = Updates.Update(
        version = "0.1.10",
        assetName = "armbat-0.1.10-11.apk",
        url = "https://github.com/Khang5687/throwback32/releases/download/v0.1.10/armbat-0.1.10-11.apk",
        size = 3,
        digest = "sha256:00",
        code = 11,
        published = out,
    )

    /** A phone that may install, and a page that offers [next]; each answer of the page is used up but the last. */
    private inner class Fake(vararg answers: Updates.Status, var now: Long = out + day) : UpdateRun.Phone {
        val page = ArrayDeque(answers.toList().ifEmpty { listOf(Updates.Status.Available(next)) })
        val done = ArrayList<String>()
        var holding: () -> String? = { null }
        var refusal: String? = null
        var commits: () -> Unit = {}
        override val installed = 10L
        override var last: UpdateRules.Try? = null
        override fun holds() = holding()
        override fun newest() = (if (page.size > 1) page.removeFirst() else page.first()) to now
        override fun download(update: Updates.Update): File = File("a.apk").also { done += "download" }
        override fun refuses(file: File, update: Updates.Update) = refusal
        override fun stage(file: File) = object : UpdateRun.Staged {
            override fun commit() {
                commits()
                done += "commit"
            }

            override fun abandon() {
                done += "abandon"
            }
        }

        override fun clear() {
            done += "clear"
        }

        fun run(): List<String> {
            done.clear()
            UpdateRun(this).go()
            return done.toList()
        }
    }

    private val installed = listOf("download", "commit")

    @Test
    fun aReleaseWaitsOneDayByGitHubsClock() {
        assertEquals(emptyList<String>(), Fake(now = out + day - 1).run())
        assertEquals(installed, Fake(now = out + day).run())
        assertEquals("GitHub told no time", emptyList<String>(), Fake(now = 0).run())
        assertEquals(
            "GitHub told no release date",
            emptyList<String>(),
            Fake(Updates.Status.Available(next.copy(published = 0))).run(),
        )
    }

    @Test
    fun aReleasePulledMeanwhileIsNotInstalled() {
        val phone = Fake(Updates.Status.Available(next), Updates.Status.UpToDate)
        assertEquals(listOf("download", "clear", "abandon"), phone.run())
        assertNull("no try was used up", phone.last)
    }

    @Test
    fun aReleaseReplacedMeanwhileIsNotInstalled() {
        val newer = next.copy(version = "0.1.11", code = 12, published = out)
        val swapped = next.copy(digest = "sha256:01")
        for (other in listOf(newer, swapped, newer.copy(published = out + day))) {
            val phone = Fake(Updates.Status.Available(next), Updates.Status.Available(other))
            assertEquals("$other", listOf("download", "abandon"), phone.run())
        }
    }

    @Test
    fun onlyANewerFileOfOursWithAHashIsTaken() {
        val wrong = listOf(
            next.copy(code = 10),
            next.copy(code = 9),
            next.copy(code = null),
            next.copy(digest = null),
            next.copy(url = "http://github.com/Khang5687/throwback32/releases/download/v0.1.10/armbat-0.1.10-11.apk"),
            next.copy(url = "https://github.com/Khang5687/throwback32-evil/releases/download/v1/armbat-0.1.10-11.apk"),
        )
        for (update in wrong) {
            assertEquals("$update", emptyList<String>(), Fake(Updates.Status.Available(update)).run())
        }
        assertEquals(emptyList<String>(), Fake(Updates.Status.Failed("no apk asset")).run())
    }

    @Test
    fun aFileThatIsNotThisAppNeverReachesAndroid() {
        val phone = Fake().apply { refusal = "another key" }
        assertEquals(listOf("download", "clear"), phone.run())
        assertEquals("not fetched again the same day", emptyList<String>(), phone.run())

        val own = UpdateRules.Apk("dev.throwback32", 10, setOf("ours"))
        val good = own.copy(code = 11)
        assertNull(UpdateRules.refuses(good, own, 11))
        assertNotNull("wrong key", UpdateRules.refuses(good.copy(signers = setOf("theirs")), own, 11))
        assertNotNull("one key more", UpdateRules.refuses(good.copy(signers = setOf("ours", "theirs")), own, 11))
        assertNotNull("not signed", UpdateRules.refuses(good.copy(signers = emptySet()), own.copy(signers = emptySet()), 11))
        assertNotNull("another app", UpdateRules.refuses(good.copy(name = "dev.other"), own, 11))
        assertNotNull("not the version its name says", UpdateRules.refuses(good.copy(code = 12), own, 11))
        assertNotNull("older", UpdateRules.refuses(own.copy(code = 9), own, 9))
        assertNotNull("the same", UpdateRules.refuses(own, own, 10))
    }

    @Test
    fun aGameOpenedDuringTheDownloadIsLeftAlone() {
        var asked = 0
        val phone = Fake().apply { holding = { if (++asked > 1) "a game is open" else null } }
        assertEquals("the file stays for the next day", listOf("download", "abandon"), phone.run())
        assertNull(phone.last)
        assertEquals("open from the start", emptyList<String>(), Fake().apply { holding = { "a game is open" } }.run())
    }

    @Test
    fun anInstallThatFailsIsTriedOnceADayAndThreeTimes() {
        val phone = Fake()
        assertEquals(installed, phone.run())
        phone.now += day - 1
        assertEquals("the same day", emptyList<String>(), phone.run())
        phone.now += 1
        phone.commits = { throw IOException("no space") }
        assertTrue(runCatching { phone.run() }.isFailure)
        assertEquals("the session goes", listOf("download", "abandon"), phone.done)
        assertEquals(UpdateRules.Try(11, phone.now, 2), phone.last)
        phone.commits = {}
        phone.now += day
        assertEquals(installed, phone.run())
        phone.now += 30 * day
        assertEquals("never a fourth time", emptyList<String>(), phone.run())

        // The next version starts afresh.
        phone.page.clear()
        phone.page += Updates.Status.Available(next.copy(code = 12, published = phone.now - day))
        assertEquals(installed, phone.run())
        assertEquals(1, phone.last?.count)
    }

    @Test
    fun homeOffersATapWhenTheInstallDidNotHappen() {
        assertFalse(UpdateRules.overdue(next, null, out))
        assertFalse(UpdateRules.overdue(next, UpdateRules.Try(10, out, 1), out + 2 * day))
        assertTrue("tried", UpdateRules.overdue(next, UpdateRules.Try(11, out + day, 1), out + day))
        assertTrue("never idle on Wi-Fi", UpdateRules.overdue(next, null, out + 3 * day))
        assertTrue("the phone's clock is behind", UpdateRules.overdue(next, null, out - 1))
        assertTrue("no date", UpdateRules.overdue(next.copy(published = 0), null, out))
        // This build's package does not update itself, so all it can do is offer.
        assertTrue(SelfUpdate.byTap(context, next))
    }

    private fun page(published: String?, updated: String?, name: String = next.assetName) = JSONObject()
        .put("tag_name", "v0.1.10")
        .put("published_at", published)
        .put(
            "assets",
            JSONArray()
                .put(JSONObject().put("name", "throwback32-0.2.7.zip").put("updated_at", "2027-02-01T00:00:00Z"))
                .put(
                    JSONObject().put("name", name).put("size", 3).put("digest", "sha256:00")
                        .put("browser_download_url", next.url).put("updated_at", updated),
                ),
        ).toString()

    @Test
    fun theDayCountsFromWhenThePlayersFileWentOut() {
        fun published(page: String) = (Updates.read(page) as Updates.Status.Available).update.published
        // A draft gets its files first and is published later.
        assertEquals(Updates.Status.Available(next), Updates.read(page("2027-01-10T12:00:00Z", "2027-01-10T11:00:00Z")))
        assertEquals("the file was replaced", out + day, published(page("2027-01-10T12:00:00Z", "2027-01-11T12:00:00Z")))
        assertEquals(0, published(page(null, "2027-01-10T12:00:00Z")))
        assertEquals(Updates.Status.UpToDate, Updates.read(page("2027-01-10T12:00:00Z", null, "armbat-0.1.9-${BuildConfig.VERSION_CODE}.apk")))
    }

    // The phone's side: ThisPhone and SelfUpdate.

    private val connectivity = context.getSystemService(ConnectivityManager::class.java)

    private fun network(transport: Int, metered: Boolean) {
        val now = ShadowNetworkCapabilities.newInstance()
        shadowOf(now).addTransportType(transport)
        if (metered) {
            shadowOf(now).removeCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
        } else {
            shadowOf(now).addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED)
        }
        shadowOf(connectivity).setNetworkCapabilities(connectivity.activeNetwork, now)
    }

    private fun processes(vararg others: Pair<String, Int>) {
        val own = ActivityManager.RunningAppProcessInfo("${context.packageName}:report", Process.myPid(), null)
        val rest = others.mapIndexed { index, (name, importance) ->
            ActivityManager.RunningAppProcessInfo(context.packageName + name, 90_000 + index, null).also { it.importance = importance }
        }
        shadowOf(context.getSystemService(ActivityManager::class.java)).setProcesses(rest + own)
    }

    private var stopped = false
    private val phone = ThisPhone(context, null) { stopped }

    @Before
    fun aPhoneThatMayInstall() {
        network(NetworkCapabilities.TRANSPORT_WIFI, metered = false)
        processes()
        shadowOf(context.packageManager).setCanRequestPackageInstalls(true)
    }

    @Test
    fun theSwitchesThePermissionAndTheNetworkEachHoldIt() {
        assertNull(phone.holds())
        // What 0.1.8 stored: only the switch it had.
        Updates.setAuto(context, false)
        assertTrue(SelfUpdate.on(context))
        assertEquals("turned off", phone.holds())
        Updates.setAuto(context, true)
        assertNull(phone.holds())
        SelfUpdate.setOn(context, false)
        assertEquals("turned off", phone.holds())
        SelfUpdate.setOn(context, true)

        shadowOf(context.packageManager).setCanRequestPackageInstalls(false)
        assertEquals("the player has not allowed installs", phone.holds())
        shadowOf(context.packageManager).setCanRequestPackageInstalls(true)

        network(NetworkCapabilities.TRANSPORT_CELLULAR, metered = false)
        assertEquals("no Wi-Fi", phone.holds())
        network(NetworkCapabilities.TRANSPORT_WIFI, metered = true)
        assertEquals("another phone's hotspot", "no Wi-Fi", phone.holds())
        network(NetworkCapabilities.TRANSPORT_WIFI, metered = false)

        stopped = true
        assertEquals("Android stopped the job", phone.holds())
    }

    /** The main process as another process sees it. */
    class Main : ContentProvider() {
        override fun onCreate() = true
        override fun call(method: String, arg: String?, extras: Bundle?): Bundle? = answer
        override fun query(uri: Uri, a: Array<String>?, b: String?, c: Array<String>?, d: String?): Cursor? = null
        override fun getType(uri: Uri): String? = null
        override fun insert(uri: Uri, values: ContentValues?): Uri? = null
        override fun delete(uri: Uri, a: String?, b: Array<String>?) = 0
        override fun update(uri: Uri, values: ContentValues?, a: String?, b: Array<String>?) = 0

        companion object {
            var answer: Bundle? = null
        }
    }

    private val cached = ActivityManager.RunningAppProcessInfo.IMPORTANCE_CACHED

    @Test
    fun aGameInAnyOfOurProcessesHoldsIt() {
        Robolectric.setupContentProvider(Main::class.java, GuestProviderBroker.AUTHORITY)
        Main.answer = Bundle().apply { putBoolean("busy", true) }
        assertNull("the main process does not run", SelfUpdate.inUse(context))
        processes("" to cached)
        assertEquals("a game is open", SelfUpdate.inUse(context))
        Main.answer = null
        assertEquals("no answer", "a game is open", SelfUpdate.inUse(context))
        Main.answer = Bundle().apply { putBoolean("busy", false) }
        assertNull("only the library", SelfUpdate.inUse(context))

        processes("" to ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND)
        assertNotNull("the library is on screen", SelfUpdate.inUse(context))
        processes("" to ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND_SERVICE)
        assertNotNull("a game waits in the background", SelfUpdate.inUse(context))
        processes(":slot3" to ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE)
        assertNotNull("a game's service", SelfUpdate.inUse(context))
        processes(":slot3" to cached, ":dexstore" to cached)
        assertNull("what a game left behind", SelfUpdate.inUse(context))
        shadowOf(context.getSystemService(ActivityManager::class.java)).setProcesses(emptyList())
        assertNotNull("Android tells nothing", SelfUpdate.inUse(context))
    }

    @Test
    fun theMainProcessAnswersForItself() {
        Robolectric.setupContentProvider(GuestProviderBroker::class.java, GuestProviderBroker.AUTHORITY)
        assertFalse("no game was started here", GuestProviderBroker.busy(context))
    }

    @Test
    fun theJobRunsOnWiFiWhileThePhoneIsIdle() {
        val scheduler = context.getSystemService(JobScheduler::class.java)
        SelfUpdate.sync(context, works = true)
        val job = scheduler.getPendingJob(SelfUpdate.JOB)!!
        assertTrue(job.isPeriodic && job.isPersisted && job.isRequireDeviceIdle)
        assertEquals(day, job.intervalMillis)
        assertTrue(job.requiredNetwork!!.hasTransport(NetworkCapabilities.TRANSPORT_WIFI))
        assertTrue(job.requiredNetwork!!.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED))
        assertFalse("a VPN over Wi-Fi is fine", job.requiredNetwork!!.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN))
        assertEquals("scheduled again only when it changed", job, SelfUpdate.job(context))
        SelfUpdate.sync(context, works = false)
        assertNull(scheduler.getPendingJob(SelfUpdate.JOB))
    }

    /** A debug build under another package name, as this one is. */
    @Test
    fun anotherPackageNeverSchedulesIt() {
        assertFalse(SelfUpdate.supported)
        SelfUpdate.sync(context)
        assertNull(context.getSystemService(JobScheduler::class.java).getPendingJob(SelfUpdate.JOB))
    }

    @Test
    fun homeSaysOnceThatItWasUpdated() {
        assertFalse("installed by hand", SelfUpdate.arrived(context))
        SelfUpdate.setLastTry(context, UpdateRules.Try(BuildConfig.VERSION_CODE + 1, out, 1))
        assertFalse("tried, and not here", SelfUpdate.arrived(context))
        SelfUpdate.setLastTry(context, UpdateRules.Try(BuildConfig.VERSION_CODE, out, 1))
        assertEquals(UpdateRules.Try(BuildConfig.VERSION_CODE, out, 1), SelfUpdate.lastTry(context))
        assertTrue(SelfUpdate.arrived(context))
        SelfUpdate.setSeen(context)
        assertFalse(SelfUpdate.arrived(context))
        assertNull(UpdateRules.Try.read("11 5"))
        assertNull(UpdateRules.Try.read(""))
    }

    @Test
    fun aSessionThatIsNotUsedIsGivenBack() {
        val installer = context.packageManager.packageInstaller
        val file = File(Updates.directory(context).apply { mkdirs() }, "a.apk").apply { writeText("apk") }
        phone.stage(file)
        assertEquals(1, installer.mySessions.size)
        // The run was killed before it gave the first one back.
        val second = phone.stage(file)
        assertEquals(1, installer.mySessions.size)
        second.abandon()
        assertEquals(0, installer.mySessions.size)
        phone.clear()
        assertFalse(file.exists())
    }
}
