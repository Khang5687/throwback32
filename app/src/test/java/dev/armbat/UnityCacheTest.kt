// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment

/** The last-use date in an old Unity game's data: set before the game starts, and nothing else touched. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class UnityCacheTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val context = RuntimeEnvironment.getApplication()

    @Before
    fun storage() {
        ShadowEnvironment.addExternalDir(folder.root.path)
        ShadowEnvironment.setExternalStorageDirectory(folder.root.toPath())
        val uid = android.os.Process.myUid()
        shadowOf(context.packageManager).setPackagesForUid(uid, context.packageName)
        shadowOf(context.getSystemService(AppOpsManager::class.java))
            .setMode("android:manage_external_storage", uid, context.packageName, AppOpsManager.MODE_ALLOWED)
    }

    /** The data as the 2012 copy has it, with [info] as the hash folder's list. */
    private fun data(info: String = info(COPIED), files: File = GuestStorage.externalFilesDir(GAME)): File {
        val cache = File(files, "UnityCache")
        val hash = File(cache, "Shared/$HASH").apply { mkdirs() }
        File(files, "intro.3gp").writeText("film")
        File(files, "editor_menu.bytes").writeText("menu")
        File(cache, "__info").writeText("1345729834\n1\n0\n")
        File(cache, "Shared/__info").writeText("1345650159\n1\n1332766168\n")
        File(hash, "BuildPlayer-menu").writeText("scene")
        return File(hash, "__info").apply { writeText(info) }
    }

    private fun info(date: Any) = "-1\n$date\n2\nBuildPlayer-menu.sharedAssets\nBuildPlayer-menu\n"

    private fun start(game: String = GAME, version: Long = VERSION, now: Long = NOW) = UnityCache.start(game, version, now)

    /** Every file and link of the storage with its bytes and its time. */
    private fun everything(): Map<String, String> = Files.walk(folder.root.toPath()).use { paths ->
        paths.filter { !Files.isDirectory(it) }.toList().associate {
            it.toString() to "${Files.readAllBytes(it).toString(Charsets.ISO_8859_1)} ${Files.getLastModifiedTime(it)}"
        }
    }

    private fun assertLeft(why: String, launch: () -> Unit = { start() }) {
        val before = everything()
        launch()
        assertEquals(why, before, everything())
    }

    @Test
    fun anOldDateBecomesTodayAndNothingElseChanges() {
        val file = data()
        val before = everything()

        start()

        assertEquals(info(NOW), file.readText())
        assertEquals(before - file.path, everything() - file.path)
        assertLeft("a second start") { start(now = NOW + 3 * DAY) }
        start(now = NOW + 150 * DAY)
        assertEquals("not played for months", info(NOW + 150 * DAY), file.readText())
    }

    /** Unity deletes at 150 days, so nothing it would delete may be left alone. */
    @Test
    fun aDateIsLeftAloneOnlyFarFromUnitysLimit() {
        for (days in listOf(0L, 1L, 30L, 99L)) {
            data(info(NOW - days * DAY))
            assertLeft("$days days")
        }
        for (days in listOf(101L, 149L, 150L, 151L)) {
            val file = data(info(NOW - days * DAY))
            start()
            assertEquals("$days days", info(NOW), file.readText())
        }
    }

    @Test
    fun aFutureDateIsLeftAlone() {
        for (date in listOf(NOW + 1, NOW + 1000 * DAY, 9_999_999_999)) {
            data(info(date))
            assertLeft("$date")
        }
    }

    @Test
    fun aFileOfAnotherShapeIsLeftAlone() {
        val good = info(COPIED)
        for (text in listOf(
            "", "\n", "-1", "-1\n$COPIED", "-1\n$COPIED\n",
            info(""), info("abc"), info("-5"), info("+5"), info(" $COPIED"), info("$COPIED "), info("1332769834.5"), info("12345678901"),
            // The list of a whole cache, whose dates mean something else.
            "1345650159\n1\n1332766168\n",
            "x" + good, good.drop(1), good + "one more\n", good.dropLast(1), good.replace("\n2\n", "\n3\n"),
            good.replace("\n", "\r\n"), good.replace("BuildPlayer-menu\n", "\n"),
        )) {
            data(text)
            assertLeft("<$text>")
        }
        data(good + "x".repeat(2 shl 20))
        assertLeft("too large")
    }

    @Test
    fun missingPartsAreNoTrouble() {
        assertLeft("no folders at all")
        GuestStorage.ensure(GAME)
        assertLeft("no data")
        val file = data()
        assertTrue(file.delete())
        assertLeft("no list in the folder")
        file.parentFile!!.deleteRecursively()
        assertLeft("no folder")
        file.parentFile!!.writeText("a file in its place")
        assertLeft("a file in the folder's place")
        assertTrue(file.parentFile!!.delete() && file.mkdirs())
        assertLeft("a folder in the list's place")
    }

    /** A game added with this app, one played in an earlier one, and data copied in after the first start. */
    @Test
    fun bothLayoutsAndLateDataWork() {
        for (old in listOf(false, true)) {
            val game = File(folder.root, "armbat/Android/data/$GAME")
            GuestStorage.clear(GAME)
            File(folder.root, "armbat/Android/private").deleteRecursively()
            if (old) {
                File(game, "shared_prefs/save.xml").apply { parentFile!!.mkdirs() }.writeText("7")
            }
            GuestStorage.ensure(GAME)
            start()

            // Unity builds this path itself.
            val file = data(files = File(game, "files"))
            assertEquals("old layout: $old", old, GuestStorage.dataDir(GAME) == game)
            start()
            assertEquals("old layout: $old", info(NOW), file.readText())
        }
    }

    /** Whatever part of the way is a link, what it points at stays as it is. */
    @Test
    fun noLinkIsFollowed() {
        val outside = folder.newFolder("outside")
        val steps = generateSequence(data()) { it.parentFile }.takeWhile { it.name != "data" }.toList()
        assertEquals(listOf("__info", HASH, "Shared", "UnityCache", "files", GAME), steps.map { it.name })
        for (step in steps) {
            GuestStorage.clear(GAME)
            data()
            val moved = File(outside, step.name)
            assertTrue(step.renameTo(moved))
            Files.createSymbolicLink(step.toPath(), moved.toPath())
            assertLeft(step.name)
            Files.delete(step.toPath())
            moved.deleteRecursively()
        }
    }

    @Test
    fun otherGamesAndVersionsStayAsTheyAre() {
        val game = data()
        val other = data(files = GuestStorage.externalFilesDir("com.glu.flcn_new"))
        assertLeft("another version") { start(version = VERSION + 1) }
        for (tested in TestedGames.all.filter { !it.oldUnityCache }) {
            data(files = GuestStorage.externalFilesDir(tested.packageName))
            assertLeft(tested.packageName) { start(tested.packageName, tested.versions.first) }
        }
        assertLeft("not on the list") { start("com.example.game", 1) }

        start()
        assertEquals(info(NOW), game.readText())
        assertEquals(info(COPIED), other.readText())
    }

    @Test
    fun aFolderThatCannotBeWrittenStopsNothing() {
        val hash = data().parentFile!!
        assertTrue(hash.setWritable(false))
        try {
            assertLeft("read-only")
        } finally {
            hash.setWritable(true)
        }
        assertNull(hash.list()!!.find { it.endsWith(".tb32") })
    }

    /** What the data needs to survive the start: a screen the small film fits, and no network. */
    @Test
    fun aFreshGameHasTheScreenItsFilmIsMadeFor() {
        phone(performanceClass = 35)
        val sharp = GuestScreen.sharp(context, GAME, VERSION).on
        assertEquals(800 to 480, GuestScreen.size(context, targetSdk = 11, sharp = sharp, landscape = true))

        assertEquals(false, GuestOffline.decide(context, GAME, VERSION).on)
        data()
        start()
        assertTrue(GuestOffline.decide(context, GAME, VERSION).tested)
    }

    private companion object {
        const val GAME = "com.glu.modwarsniper"
        const val VERSION = 111L
        const val HASH = "9adc6b8601869fd8ba405487d670c3af561925f6"
        const val DAY = 24 * 60 * 60L

        /** The date in the copy that is around: March 2012. */
        const val COPIED = 1_332_769_834L
        const val NOW = 1_798_550_000L
    }
}
