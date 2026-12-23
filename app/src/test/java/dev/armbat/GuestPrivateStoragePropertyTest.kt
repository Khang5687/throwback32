// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment

/** Files older builds kept in one folder for all guests, asked for by several guests in any order. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestPrivateStoragePropertyTest {

    /**
     * The first guest that asks for a name and has none of its own gets the
     * old file with what belongs to it; no file is lost, copied, mixed with
     * another guest's, or taken from the container.
     */
    @Test
    fun everyOldFileMovesOnceAndWhole() {
        var moved = 0
        forAll(cases = 200) { random ->
            inFolder { external ->
                // Half the time on another file system, as /data is to the shared storage.
                val old = File.createTempFile("tb32-old", "", if (random.nextBoolean()) null else external).apply { delete(); mkdirs() }
                try {
                    ShadowEnvironment.setExternalStorageDirectory(external.toPath())
                    val guests = listOf("com.a", "com.a.b", "org.c").map { GuestPrivateStorage(it, old) }
                    for (path in OLD) {
                        if (random.nextInt(3) > 0) File(old, path).fill("old $path")
                    }
                    for (guest in guests) {
                        for (path in OLD) {
                            if (random.nextInt(8) == 0) File(guest.root, path).fill("${guest.root.name} $path")
                        }
                    }
                    fun places(): Map<String, String> = (guests.map { it.root } + old).flatMap { root ->
                        root.walk().filter { it.isFile }.map { it.readText() to it.relativeTo(root.parentFile!!).path }
                    }.also { assertEquals("a file twice", it.size, it.toMap().size) }.toMap()

                    val first = places()
                    repeat(random.nextInt(1, 12)) {
                        val guest = guests.random(random)
                        val before = places()
                        val name = NAMES.random(random)
                        val path = when (random.nextInt(4)) {
                            0 -> "databases/$name".also { runCatching { guest.database(name) } }
                            1 -> "files/$name".also { runCatching { guest.file(name) } }
                            2 -> "shared_prefs/$name.xml".also { guest.preferences(name) }
                            else -> "app_$name".also { runCatching { guest.appDir(name) } }
                        }
                        val now = places()
                        assertEquals("$path: files lost or made", before.keys, now.keys)
                        val went = now.filter { before[it.key] != it.value }
                        if ('/' in name || CONTAINER.any { path.startsWith(it) }) {
                            assertEquals("$path is not a guest's to take", emptyMap<String, String>(), went)
                        }
                        for ((content, place) in went) {
                            moved++
                            assertTrue("$path took $content", content.startsWith("old "))
                            assertEquals("${guest.root.name}/${content.removePrefix("old ")}", place)
                            assertEquals("$path took $content", family(path), family(content.removePrefix("old ")))
                        }
                        val whole = before.keys.filter { it.startsWith("old ") && family(it.removePrefix("old ")) == family(path) }
                        if (went.isNotEmpty()) {
                            assertEquals("$path came apart", whole.filter { before[it]!!.startsWith(old.name) }.toSet(), went.keys)
                        } else if ("old $path" in before && before["old $path"]!!.startsWith(old.name) && path == family(path) &&
                            '/' !in name && CONTAINER.none { path.startsWith(it) }
                        ) {
                            val own = before.values.any { it.startsWith("${guest.root.name}/") && family(it.substringAfter('/')) == path }
                            assertTrue("$path stayed though ${guest.root.name} has none", own)
                        }
                    }
                    val last = places()
                    assertEquals(first.keys, last.keys)
                    // An old journal beside a database it does not belong to spoils it.
                    for (guest in guests) {
                        val here = last.filterValues { it.startsWith("${guest.root.name}/") }
                        for ((_, together) in here.entries.groupBy { family(it.value.substringAfter('/')) }) {
                            assertEquals("$together", 1, together.map { it.key.startsWith("old ") }.distinct().size)
                        }
                    }
                } finally {
                    old.deleteRecursively()
                }
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("$moved moved", moved > 100)
    }

    /** The name a file belongs to: a database for its journals, a settings file for its backup, a folder for what is in it. */
    private fun family(path: String): String = when {
        path.startsWith("app_") -> path.substringBefore('/')
        path.startsWith("databases/") -> path.replace(Regex("-(journal|wal|shm)$"), "")
        else -> path.removeSuffix(".bak")
    }

    private fun File.fill(text: String) {
        parentFile?.mkdirs()
        writeText(text)
    }

    private companion object {
        val OLD = listOf(
            "databases/saves", "databases/saves-journal", "databases/saves-wal", "databases/saves-shm", "databases/armbat",
            "shared_prefs/saves.xml", "shared_prefs/saves.xml.bak", "shared_prefs/armbat.screen.xml", "shared_prefs/WebViewChromiumPrefs.xml",
            "files/saves", "files/import.apk", "app_saves/a", "app_saves/b/c", "app_webview/Cookies", "app_textures/t",
        )
        val NAMES = listOf(
            "saves", "saves", "saves", "saves-journal", "saves-wal", "armbat.screen", "WebViewChromiumPrefs", "import.apk", "webview", "textures",
            "../shared_prefs/armbat.screen", "../shared_prefs/saves", "../files/saves",
        )

        /** What the container itself keeps in its folder. */
        val CONTAINER = listOf(
            "shared_prefs/armbat", "shared_prefs/WebViewChromiumPrefs", "files/import.apk", "app_webview", "app_textures",
        )
    }
}
