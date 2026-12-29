// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import java.io.File

/** The list in root mode: what the module is told, and that it never touches what the player chose. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class RootTestedTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val context = RuntimeEnvironment.getApplication()

    // The module: what it keeps, and what it was told.
    private var offline = setOf<String>()
    private var sixtyFps: Boolean? = null
    private val told = mutableListOf<String>()
    private var accepts = true

    private val asphalt = TestedGames.find(FpsLimit.PACKAGE, 39029)!!
    private val installed = mapOf(FpsLimit.PACKAGE to 39029L, "com.example.game" to 1L)

    @Before
    fun fastPhone() = phone(performanceClass = 35)

    private fun facts(files: Boolean = true, tooSlow: Boolean = false, oldLimit: Boolean = false) =
        mapOf(FpsLimit.PACKAGE to RootTested.Facts(if (files) asphalt.files.toSet() else emptySet(), tooSlow, oldLimit))

    private fun apply(facts: Map<String, RootTested.Facts> = facts(), apps: Map<String, Long> = installed): Boolean {
        told.clear()
        val state = RootModule.State("0.2.7", 27, true, true, false, null, offline, sixtyFps)
        return RootTested.apply(context, state, apps, { facts }) { setting, name, on ->
            told += "${setting.key} $name $on"
            if (accepts) {
                if (setting == TestedSetting.SIXTY_FPS) sixtyFps = on else offline = if (on) offline + name else offline - name
            }
            accepts
        }
    }

    private fun tested(setting: TestedSetting) = RootTested.tested(context, setting, FpsLimit.PACKAGE)

    @Test
    fun theListReachesTheModuleOnce() {
        assertTrue(apply())
        assertEquals(true, sixtyFps)
        assertEquals(setOf(FpsLimit.PACKAGE), offline)
        assertTrue(tested(TestedSetting.SIXTY_FPS) && tested(TestedSetting.OFFLINE))
        assertFalse(apply())
        assertEquals(emptyList<String>(), told)
    }

    @Test
    fun offlineWaitsForTheDownloadAndGoesWithIt() {
        apply(facts(files = false))
        assertEquals(emptySet<String>(), offline)
        apply()
        assertEquals(setOf(FpsLimit.PACKAGE), offline)
        // Its data was cleared: the game needs the network for them again.
        apply(facts(files = false))
        assertEquals(emptySet<String>(), offline)
    }

    @Test
    fun whatThePlayerHadBeforeIsHis() {
        sixtyFps = false
        offline = setOf(FpsLimit.PACKAGE)
        assertFalse(apply(facts(files = false)))
        assertEquals(emptyList<String>(), told)
        assertFalse(tested(TestedSetting.OFFLINE))
    }

    @Test
    fun aSwitchFromAnOldAppIsThePlayersToo() {
        apply(facts(oldLimit = true))
        assertEquals(null, sixtyFps)
    }

    @Test
    fun thePlayersTapWinsOverTheList() {
        apply()
        // As the menu does it.
        sixtyFps = false
        RootTested.picked(context, TestedSetting.SIXTY_FPS, FpsLimit.PACKAGE)
        offline = emptySet()
        RootTested.picked(context, TestedSetting.OFFLINE, FpsLimit.PACKAGE)
        assertFalse(apply())
        assertEquals(false, sixtyFps)
        assertEquals(emptySet<String>(), offline)
    }

    @Test
    fun aSlowPhoneGoesBackToThirtyUnlessThePlayerPickedSixty() {
        apply()
        assertTrue(apply(facts(tooSlow = true)))
        assertEquals(false, sixtyFps)
        assertFalse("for good", apply(facts(tooSlow = true)))
        assertFalse(tested(TestedSetting.SIXTY_FPS) && sixtyFps == true)

        sixtyFps = true
        RootTested.picked(context, TestedSetting.SIXTY_FPS, FpsLimit.PACKAGE)
        assertFalse(apply(facts(tooSlow = true)))
        assertEquals(true, sixtyFps)
    }

    @Test
    fun anotherVersionGetsItsDefaultsBack() {
        apply()
        assertTrue(apply(apps = mapOf(FpsLimit.PACKAGE to 40000L)))
        assertEquals(false, sixtyFps)
        assertEquals(emptySet<String>(), offline)
    }

    @Test
    fun withoutRootsAnswerNothingChanges() {
        apply()
        assertFalse(apply(facts = emptyMap()))
        assertEquals(true, sixtyFps)
        assertEquals(setOf(FpsLimit.PACKAGE), offline)
    }

    /** The script's own shell lines, on a folder that looks like the phone's /data. */
    @Test
    fun theScriptFindsWhatIsThere() {
        val data = folder.root
        fun put(path: String, text: String) = File(data, path).apply { parentFile!!.mkdirs() }.writeText(text)
        fun ask(): RootTested.Facts {
            val shell = ProcessBuilder("sh", "-c", RootTested.script(listOf(asphalt), 10, data.path)).start()
            val answer = shell.inputStream.bufferedReader().readText()
            assertEquals(0, shell.waitFor())
            return RootTested.parse(listOf(asphalt), answer).getValue(FpsLimit.PACKAGE)
        }
        val own = "user/10/${FpsLimit.PACKAGE}/files"

        assertEquals(emptySet<GameFile>(), ask().files)
        put("$own/prefs/gl_ver", "390291")
        put("media/10/Android/data/${FpsLimit.PACKAGE}/files/GameOptions.jpk", "x")
        assertEquals(setOf(asphalt.files[1]), ask().files)
        put("$own/prefs/gl_ver", "39029")
        val ready = ask()
        assertEquals(asphalt.files.toSet(), ready.files)
        assertFalse(ready.tooSlow || ready.oldLimit)

        put("$own/throwback32/too_slow", "")
        put("$own/throwback32/switches/debug.armbat.fpslimit", "30")
        assertTrue(ask().run { tooSlow && oldLimit })
        // A game's folder in place of the file, or a pipe, must not hold root up.
        File(data, "$own/prefs/gl_ver").delete()
        ProcessBuilder("mkfifo", File(data, "$own/prefs/gl_ver").path).start().waitFor()
        assertEquals(setOf(asphalt.files[1]), ask().files)
    }
}
