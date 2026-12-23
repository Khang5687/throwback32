// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.util.concurrent.TimeUnit
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** The root script, run by this machine's shell with a `pm` that keeps what it is given. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class RootInstallTest {
    @get:Rule
    val folder = TemporaryFolder()

    private lateinit var root: File
    private lateinit var data: File
    private val log get() = File(folder.root, "pm.log").takeIf { it.exists() }?.readLines().orEmpty()

    @Before
    fun phone() {
        root = folder.newFolder("import")
        data = folder.newFolder("data")
        tool(
            "pm",
            """
            echo "${'$'}*" >> '${folder.root}/pm.log'
            case "${'$'}1" in
              install-create) echo "Success: created install session [77]" ;;
              install-write) cat > '${folder.root}'/written-${'$'}5; echo "Success: streamed ${'$'}3 bytes" ;;
              install-commit)
                [ -e '${folder.root}/refuse' ] && { echo "Failure [INSTALL_FAILED_UPDATE_INCOMPATIBLE: signatures]"; exit 1; }
                mkdir -p '$data/user/0/$GAME'; echo Success ;;
            esac
            """,
        )
        // Not root here: what the phone does with them is not this test's.
        tool("chown", "echo \"chown ${'$'}*\" >> '${folder.root}/pm.log'")
        tool("restorecon", "true")
    }

    @Test
    fun aSplitGameWithItsFilesIsInstalled() {
        val base = apk("base code")
        File(ApkSplits.directory(base.path), "config.armeabi_v7a.apk").apply { parentFile!!.mkdirs() }.writeText("libraries")
        expansion("main.1.$GAME.obb", "levels")

        val result = install(ImportResult.Added(info(base)))

        assertTrue("$result $log", result is ImportResult.Added)
        assertTrue(log.first(), "--bypass-low-target-sdk-block" in log.first())
        assertEquals("base code", File(folder.root, "written-0.apk").readText())
        assertEquals("libraries", File(folder.root, "written-1.apk").readText())
        assertEquals("levels", File(data, "media/0/Android/obb/$GAME/main.1.$GAME.obb").readText())
        assertFalse(log.toString(), log.any { it.startsWith("install-abandon") })
    }

    @Test
    fun aRefusalSaysWhyAndLeavesNoSession() {
        File(folder.root, "refuse").writeText("")
        expansion("main.1.$GAME.obb", "levels")

        val result = install(ImportResult.Added(info(apk("base code"))))

        val problem = (result as ImportResult.Refused).problem as ImportProblem.NotInstalled
        assertTrue(problem.reason, "UPDATE_INCOMPATIBLE" in problem.reason)
        assertEquals("install-abandon 77", log.last())
        assertFalse(File(data, "media").exists())
    }

    @Test
    fun filesWithoutTheirGameAreRefused() {
        expansion("main.1.$GAME.obb", "levels")

        val result = install(ImportResult.Expansions(GAME, null))

        assertEquals(ImportProblem.NotInstalled(RootInstall.NO_GAME), (result as ImportResult.Refused).problem)
        assertFalse(File(data, "media").exists())
    }

    @Test
    fun aGamesFrameRateIsKeptInItsOwnFolder() {
        tool("chcon", "echo \"chcon ${'$'}2\" >> '${folder.root}/pm.log'")
        val own = File(data, "user/0/$GAME").apply { mkdirs() }

        run(RootModule.frameRateScript(own.path, 120f))

        val file = File(own, "files/throwback32/switches/debug.armbat.framerate")
        assertEquals("120", file.readText().trim())
        // Each new folder gets the game's label too, or the game cannot get to the file.
        assertEquals(
            listOf("files/throwback32/switches/debug.armbat.framerate", "files/throwback32/switches", "files/throwback32", "files"),
            log.filter { it.startsWith("chcon ") }.map { it.removePrefix("chcon ") },
        )
        run(RootModule.frameRateScript(own.path, FrameRates.RATE))
        assertFalse(file.exists())
    }

    @Test
    fun theSixtyFpsSwitchIsKeptOnAndOff() {
        tool("chcon", "true")
        val own = File(data, "user/0/$GAME").apply { mkdirs() }
        val file = File(own, "files/throwback32/switches/debug.armbat.fpslimit")

        run(RootModule.sixtyFpsScript(own.path, true))
        assertEquals("60", file.readText().trim())
        // Off stays in the file: the game's next start puts its own limit back.
        run(RootModule.sixtyFpsScript(own.path, false))
        assertEquals("30", file.readText().trim())
    }

    @Test
    fun noRoomForAndroidsCopyIsSaidBeforeInstalling() {
        val result = install(ImportResult.Added(info(apk("base code"))), free = GameImport.RESERVE)

        assertTrue("$result", (result as ImportResult.Refused).problem is ImportProblem.NoRoom)
        assertEquals(emptyList<String>(), log)
    }

    private fun install(result: ImportResult, free: Long = Long.MAX_VALUE) =
        RootInstall.install(root, result, user = 0, free = free) { script -> run(script.replace("/data/", "$data/")) }

    private fun run(script: String): String {
        val process = ProcessBuilder("sh").redirectErrorStream(true).apply {
            environment()["PATH"] = "${folder.root}/bin:" + environment()["PATH"]
        }.start()
        // As RootShell does: the script is the shell's own input.
        process.outputStream.bufferedWriter().use { it.write(script + "\nexit\n") }
        val output = process.inputStream.bufferedReader().readText()
        assertTrue(process.waitFor(20, TimeUnit.SECONDS))
        assertEquals(output, 0, process.exitValue())
        return output
    }

    private fun tool(name: String, script: String) {
        File(folder.root, "bin/$name").apply {
            parentFile!!.mkdirs()
            writeText("#!/bin/sh\n${script.trimIndent()}\n")
            setExecutable(true)
        }
    }

    private fun apk(bytes: String) = File(root, "$GAME-1.0.apk").apply { writeText(bytes) }

    private fun expansion(name: String, bytes: String) =
        File(root, "obb/$GAME/$name").apply { parentFile!!.mkdirs() }.writeText(bytes)

    private fun info(apk: File) = ApkInfo(apk.path, "Game", GAME, "1.0", apk.length(), emptyList(), emptyList(), null)

    private companion object {
        const val GAME = "com.example.game"
    }
}
