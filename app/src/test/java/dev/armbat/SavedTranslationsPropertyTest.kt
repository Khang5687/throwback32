// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Test

class SavedTranslationsPropertyTest {
    /** Clearing a game frees its own files, as many bytes as the page said, and no other game's. */
    @Test
    fun aClearTakesOneGamesFiles() = forAll(cases = 200) { random ->
        val folder = File.createTempFile("translations", "").apply { delete(); mkdirs() }
        try {
            // Names that begin alike: com.a, com.a.b, com.ab.
            val games = List(4) { "com.a" + listOf("", ".b", "b", ".b.c", "_b").random(random) }.distinct()
            val sizes = games.associateWith { game ->
                List(random.nextInt(3)) { kind ->
                    ByteArray(random.nextInt(2000)).also { File(folder, "$game-f${kind}l1n0c0.tb32code").writeBytes(it) }.size.toLong()
                }.sum()
            }
            val game = games.random(random)
            val others = folder.list().orEmpty().filter { it.substringBefore('-') != game }.toSet()
            assertEquals(sizes[game], SavedTranslations.size(folder, game))
            assertEquals(sizes[game], SavedTranslations.clear(folder, game))
            assertEquals(others, folder.list().orEmpty().toSet())
        } finally {
            folder.deleteRecursively()
        }
    }
}
