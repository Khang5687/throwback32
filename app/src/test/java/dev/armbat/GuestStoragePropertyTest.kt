// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import android.app.Application
import java.io.File
import java.nio.file.Files
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment

/** The tree the games' files live in: which one it is, and that nothing in it is lost. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestStoragePropertyTest {
    private val app: Application = RuntimeEnvironment.getApplication()

    /** "Clear data" takes all of one game's data and nothing else, whatever links lie in it; its obb files stay. */
    @Test
    fun clearTakesOneGamesDataAndFollowsNoLink() = forAll(cases = 100) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            val games = listOf("com.a", "com.a.b", "com.ab")
            val game = games.random(random)
            val data = GuestStorage.dataDir(game)
            for (each in games) {
                random.tree(GuestStorage.dataDir(each))
                random.tree(GuestStorage.obbDir(each))
            }
            random.tree(File(external, "Pictures"))
            val folders = data.walk().filter { it.isDirectory }.toList()
            val targets = external.walk().toList()
            repeat(random.nextInt(4)) { index ->
                Files.createSymbolicLink(File(folders.random(random), "link$index").toPath(), targets.random(random).toPath())
            }
            val expected = files(external).filterKeys { !it.startsWith("armbat/Android/data/$game/") }

            assertTrue(GuestStorage.clear(game))
            assertFalse(data.exists())
            assertEquals(expected, files(external))
            assertFalse("no game named", GuestStorage.clear(""))
            assertEquals(expected, files(external))
        }
    }

    /** Folders an older build spelled in lower case come over whole, unless the game has already written to the new one. */
    @Test
    fun oldFoldersMoveToTheSpellingGamesUse() = forAll(cases = 200) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            val root = File(external, "armbat")
            val present = listOf("android/data", "android/obb", "Android/data", "Android/obb").filter { random.nextBoolean() }
            for (path in present) random.tree(File(root, "$path/com.a"))
            if (random.nextBoolean()) random.tree(File(root, "android/data/com.other"))
            val before = files(root)

            repeat(random.nextInt(1, 3)) { GuestStorage.ensure("com.a") }

            val expected = before.mapKeys { (path, _) ->
                val moves = listOf("data", "obb").any { path.startsWith("android/$it/com.a/") && "Android/$it" !in present }
                if (moves) "A" + path.drop(1) else path
            }
            assertEquals(expected, files(root))
            // Where games look on a device, letter for letter.
            assertTrue(File(GuestEnvironment.getExternalStorageDirectory(), "Android/obb/com.a").isDirectory)
            assertTrue(File(GuestEnvironment.getExternalStorageDirectory(), "Android/data/com.a/files").isDirectory)
        }
    }

    /** All files access or not, folder there or not, in any order: one tree, and the guest is told the same as we are. */
    @Test
    fun everyoneSeesTheSameTree() {
        ShadowEnvironment.addExternalDir(File(app.cacheDir, "external").path)
        val uid = android.os.Process.myUid()
        shadowOf(app.packageManager).setPackagesForUid(uid, app.packageName)
        val ops = shadowOf(app.getSystemService(AppOpsManager::class.java))
        GuestStorage.init(app)
        val own = File(app.getExternalFilesDir(null), "armbat")
        try {
            forAll(cases = 100) { random ->
                inFolder { external ->
                    ShadowEnvironment.setExternalStorageDirectory(external.toPath())
                    val shared = File(external, "armbat")
                    own.deleteRecursively()
                    var granted = false
                    var made = false
                    repeat(6) {
                        when (random.nextInt(3)) {
                            0 -> granted = random.nextBoolean()
                            1 -> {
                                assertTrue("the tree that needs no access is not made", GuestStorage.usePrivateTree())
                                made = true
                            }
                            else -> own.deleteRecursively().also { made = false }
                        }
                        val mode = if (granted) AppOpsManager.MODE_ALLOWED else AppOpsManager.MODE_ERRORED
                        ops.setMode("android:manage_external_storage", uid, app.packageName, mode)

                        assertEquals(if (!granted && made) own else shared, GuestStorage.root())
                        assertEquals(granted || made, GuestStorage.isAvailable())
                        assertEquals(GuestStorage.root(), GuestEnvironment.getExternalStorageDirectory())
                        assertEquals(GuestStorage.isAvailable(), GuestEnvironment.isExternalStorageManager())
                    }
                }
            }
        } finally {
            own.deleteRecursively()
        }
    }

    /** Two builds side by side never share a folder, nor keep one inside the other's. */
    @Test
    fun everyBuildHasAFolderOfItsOwn() = forAll { random ->
        val tags = List(2) { if (random.nextInt(4) == 0) "" else random.text(3, odd = "ab019") }
        val (one, two) = tags.map { File("/sdcard", GuestStorage.sharedFolder(it)) }
        assertEquals(tags[0] == tags[1], one == two)
        assertEquals(tags[0] == tags[1], one.startsWith(two) || two.startsWith(one))
        assertEquals(File("/sdcard"), one.parentFile)
    }

    private fun Random.tree(top: File) {
        top.mkdirs()
        repeat(nextInt(4)) {
            val file = File(top, listOf("files", "files/deep/er", "cache", "main", ".hidden").random(this) + "/f" + nextInt(5))
            file.parentFile!!.mkdirs()
            file.writeText("$nextInt")
        }
    }

    private val Random.nextInt: Int get() = nextInt()

    /** Every file below [root] with its text; links are not files here. */
    private fun files(root: File): Map<String, String> = HashMap<String, String>().also { found ->
        fun walk(folder: File) {
            for (file in folder.listFiles().orEmpty()) {
                if (Files.isSymbolicLink(file.toPath())) continue
                if (file.isDirectory) walk(file) else found[file.relativeTo(root).path] = file.readText()
            }
        }
        walk(root)
    }
}
