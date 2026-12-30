// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import android.content.Context
import android.os.Build
import android.os.Process
import dev.armbat.TestedSettings.By
import dev.armbat.TestedSettings.Decision
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment
import org.robolectric.util.ReflectionHelpers
import java.io.File

/** Sets what [FastPhone] reads. */
internal fun phone(performanceClass: Int = 0, chip: String = "unknown") {
    ReflectionHelpers.setStaticField(Build.VERSION::class.java, "MEDIA_PERFORMANCE_CLASS", performanceClass)
    ReflectionHelpers.setStaticField(Build::class.java, "SOC_MODEL", chip)
}

/** Which settings a game starts with: the player's choice, then the phone, then the list ([TestedGames]). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class TestedSettingsTest {
    private val context = RuntimeEnvironment.getApplication()

    @Before
    fun fastPhone() = phone(performanceClass = 35)

    private fun sharp(game: String = BATMAN, version: Long = BATMAN_VERSION) = GuestScreen.sharp(context, game, version)

    private fun offline(game: String = BATMAN, version: Long = BATMAN_VERSION) = GuestOffline.decide(context, game, version)

    private fun sixtyFps(version: Long = ASPHALT_VERSION) = GuestFpsLimit.decide(context, FpsLimit.PACKAGE, version)

    private fun file(folder: File, path: String, text: String = "x") = File(folder, path).apply {
        parentFile!!.mkdirs()
        writeText(text)
    }

    private fun batmansData() = file(GuestStorage.obbDir(BATMAN), "main.3030.$BATMAN.obb")

    // --- The player

    @Test
    fun thePlayersChoiceWinsOnAndOff() {
        batmansData()
        assertTrue(sharp().tested)
        assertTrue(offline().tested)
        assertTrue(sixtyFps().tested)

        GuestScreen.setSharp(context, BATMAN, false)
        GuestOffline.store(context, BATMAN, false)
        GuestFpsLimit.store(context, FpsLimit.PACKAGE, false)
        for (decided in listOf(sharp(), offline(), sixtyFps())) {
            assertEquals(Decision(false, By.PLAYER), decided)
        }

        GuestScreen.setSharp(context, BATMAN, true)
        GuestOffline.store(context, BATMAN, true)
        GuestFpsLimit.store(context, FpsLimit.PACKAGE, true)
        for (decided in listOf(sharp(), offline(), sixtyFps())) {
            assertEquals(Decision(true, By.PLAYER), decided)
            assertFalse("not ours any more", decided.tested)
        }
    }

    @Test
    fun whatAPlayerPickedBeforeTheListStays() {
        // As app 0.1.8 stored them.
        context.getSharedPreferences("armbat.sharp", Context.MODE_PRIVATE).edit().putBoolean(BATMAN, true).commit()
        context.getSharedPreferences("armbat.offline", Context.MODE_PRIVATE).edit().putBoolean(FpsLimit.PACKAGE, true).commit()
        context.getSharedPreferences("armbat.fps_limit", Context.MODE_PRIVATE).edit().putInt(FpsLimit.PACKAGE, 30).commit()

        assertEquals(Decision(true, By.PLAYER), sharp())
        assertEquals(Decision(true, By.PLAYER), offline(FpsLimit.PACKAGE, ASPHALT_VERSION))
        assertEquals(Decision(false, By.PLAYER), sixtyFps())
    }

    // --- The list

    @Test
    fun aGameOrVersionThatIsNotOnTheListKeepsTheDefault() {
        batmansData()
        val untouched = Decision(false, By.NOBODY)
        for (version in listOf(0L, BATMAN_VERSION - 1, BATMAN_VERSION + 1)) {
            assertEquals(untouched, sharp(version = version))
            assertEquals(untouched, offline(version = version))
        }
        assertEquals(untouched, sixtyFps(ASPHALT_VERSION + 1))
        assertEquals(untouched, sharp("com.example.game"))
        assertEquals(untouched, offline("com.example.game"))
        // On the list, but not with this setting.
        assertEquals(untouched, sharp(FpsLimit.PACKAGE, ASPHALT_VERSION))
    }

    // --- The phone

    @Test
    fun onlyAFastPhoneGetsTheHeavySettings() {
        batmansData()
        phone(performanceClass = 31)
        assertFalse(sharp().on)
        assertFalse(sixtyFps().on)
        assertTrue("not heavy", offline().on)
        // The player may still try.
        GuestScreen.setSharp(context, BATMAN, true)
        assertTrue(sharp().on)
    }

    @Test
    fun theChipDecidesWhereTheMakerSaysNothing() {
        assertTrue(FastPhone.isFast(33, "unknown"))
        assertTrue(FastPhone.isFast(0, "SM8650"))
        assertTrue(FastPhone.isFast(0, "MT6989W"))
        for ((performanceClass, chip) in listOf(0 to "unknown", 0 to "SM6375", 0 to "", 30 to "SM8650", 32 to "SM8650", 1 to "SM8650", 20 to "")) {
            assertFalse("$performanceClass $chip", FastPhone.isFast(performanceClass, chip))
        }
    }

    @Test
    fun aHeavySettingThatWasTooSlowStaysOffUntilThePlayerWantsIt() {
        batmansData()
        TestedSettings.tooSlow(context, TestedSetting.SHARP, BATMAN)

        assertEquals(Decision(false, By.TOO_SLOW), sharp())
        assertTrue("only that setting", offline().on)
        assertTrue("only that game", sharp("com.glu.prt", 103).on)

        GuestScreen.setSharp(context, BATMAN, true)
        assertEquals(Decision(true, By.PLAYER), sharp())
        // And one step back later does not take it from him.
        TestedSettings.tooSlow(context, TestedSetting.SHARP, BATMAN)
        assertTrue(sharp().on)
    }

    // --- Play offline waits for the files

    @Test
    fun offlineComesOnceTheDataFileOfThisVersionIsThere() {
        assertFalse(offline().on)
        file(GuestStorage.obbDir(BATMAN), "main.3029.$BATMAN.obb")
        assertFalse("another version's", offline().on)
        batmansData()
        assertTrue(offline().on)
    }

    @Test
    fun asphaltsDownloadIsNeverCutInHalf() {
        fun now() = offline(FpsLimit.PACKAGE, ASPHALT_VERSION).on
        // The download makes every file first, this one among them.
        file(GuestStorage.externalFilesDir(FpsLimit.PACKAGE), FpsLimit.FILE)
        assertFalse(now())
        val inside = File(GuestStorage.dataDir(FpsLimit.PACKAGE), "files")
        file(inside, "prefs/gl_ver", "32000")
        assertFalse("an older version's download", now())
        file(inside, "prefs/gl_ver", "39029")
        assertTrue(now())
        // The player deleted the files outside; they must come again.
        File(GuestStorage.externalFilesDir(FpsLimit.PACKAGE), FpsLimit.FILE).delete()
        assertFalse(now())
    }

    /** A game that builds the path of its outside folder itself has its data beside its private files in the earlier layout. */
    @Test
    fun offlineFindsTheDataInBothLayouts() {
        val game = "com.glu.modwarsniper"
        val row = TestedGames.all.single { it.packageName == game }
        // Without all files access the storage decides nothing.
        ShadowEnvironment.addExternalDir(GuestStorage.root().parent)
        val uid = Process.myUid()
        shadowOf(context.packageManager).setPackagesForUid(uid, context.packageName)
        shadowOf(context.getSystemService(AppOpsManager::class.java)).setMode(
            "android:manage_external_storage", uid, context.packageName, AppOpsManager.MODE_ALLOWED,
        )
        for (earlier in listOf(false, true)) {
            File(GuestStorage.root(), "Android").deleteRecursively()
            if (earlier) file(GuestStorage.sharedDir(game), "shared_prefs/save.xml")
            GuestStorage.ensure(game)
            assertFalse(offline(game, 111).on)
            for (data in row.files) file(File(GuestStorage.sharedDir(game), "files"), data.path)
            assertEquals(earlier, GuestStorage.dataDir(game) == GuestStorage.sharedDir(game))
            assertTrue("earlier layout: $earlier", offline(game, 111).on)
        }
    }

    // --- The list's own shape

    @Test
    fun everyEntryIsOneTheAppCanFollow() {
        val games = TestedGames.all
        for (game in games) {
            val name = game.packageName
            assertFalse(name, game.versions.isEmpty())
            assertTrue(name, game.versions.first > 0)
            assertTrue("$name: an entry that changes nothing", game.settings.isNotEmpty() || game.oldUnityCache)
            if (TestedSetting.SIXTY_FPS in game.settings) {
                assertEquals("only its file has the limit", FpsLimit.PACKAGE, name)
            }
            assertTrue("$name: files without \"Play offline\"", game.files.isEmpty() || TestedSetting.OFFLINE in game.settings)
            for (file in game.files) {
                assertFalse("$name: ${file.path}", file.path.startsWith("/") || ".." in file.path || '\'' in file.path)
                assertTrue("$name: ${file.path}", file.place != GameFile.Place.OBB || file.path.endsWith(".$name.obb"))
            }
            for (other in games.filter { it !== game && it.packageName == name }) {
                assertTrue("$name: a version stands twice", game.versions.none { it in other.versions })
            }
        }
    }

    private companion object {
        const val BATMAN = "com.wb.goog.batman.brawler2013"
        const val BATMAN_VERSION = 3030L
        const val ASPHALT_VERSION = 39029L
    }
}
