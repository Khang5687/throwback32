// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.nio.file.Files
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * "Clear saved translations" on a game's page: the files the runtime names
 * `<package>-f?l?n?c?.tb32code` in code_cache/translations (SaveTranslations in
 * runtime/src/cpu/a32_machine.cpp). A clear takes this game's files only.
 */
class SavedTranslationsTest {
    private val directory: File = Files.createTempDirectory("translations").toFile()

    @After
    fun cleanUp() {
        directory.deleteRecursively()
    }

    private fun file(name: String, bytes: Int): File =
        File(directory, name).apply { writeBytes(ByteArray(bytes)) }

    @Test
    fun clearDeletesEveryFileOfThisGameAndNothingElse() {
        val fastmem = file("com.kiloo.subwaysurf-f1l1n0c0.tb32code", 3000)
        val plain = file("com.kiloo.subwaysurf-f0l1n0c0.tb32code", 500)
        // A game whose package starts with this one's, and a file that is not saved code.
        val other = file("com.kiloo.subwaysurf2-f1l1n0c0.tb32code", 700)
        val notCode = file("com.kiloo.subwaysurf-f1l1n0c0.tb32code.log", 40)

        assertEquals(3500L, SavedTranslations.size(directory, "com.kiloo.subwaysurf"))
        assertEquals(3500L, SavedTranslations.clear(directory, "com.kiloo.subwaysurf"))

        assertFalse(fastmem.exists())
        assertFalse(plain.exists())
        assertTrue(other.exists())
        assertTrue(notCode.exists())
        assertEquals(0L, SavedTranslations.size(directory, "com.kiloo.subwaysurf"))
        assertEquals(700L, SavedTranslations.size(directory, "com.kiloo.subwaysurf2"))
    }

    @Test
    fun nothingSavedYetIsZero() {
        val missing = File(directory, "never-made")
        assertEquals(0L, SavedTranslations.size(missing, "com.kiloo.subwaysurf"))
        assertEquals(0L, SavedTranslations.clear(missing, "com.kiloo.subwaysurf"))
    }
}
