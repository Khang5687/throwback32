// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import android.app.Application
import java.io.File
import java.nio.file.Files
import java.util.concurrent.Executors
import kotlin.random.Random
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

/** The tree the games' files live in: which one it is, where in it a game's folders are, and that nothing in it is lost. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestStoragePropertyTest {
    private val app: Application = RuntimeEnvironment.getApplication()

    @Before
    fun volume() {
        ShadowEnvironment.addExternalDir(File(app.cacheDir, "external").path)
    }

    /** "Clear data" takes all of one game's data and nothing else, whatever links lie in it; its obb files stay. */
    @Test
    fun clearTakesOneGamesDataAndFollowsNoLink() = forAll(cases = 100) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            grant(true)
            val games = listOf("com.a", "com.a.b", "com.ab")
            val game = games.random(random)
            for (each in games) {
                // Some are from an earlier build.
                if (random.nextBoolean()) save(external, each)
                random.tree(GuestStorage.dataDir(each))
                random.tree(GuestStorage.externalFilesDir(each))
                random.tree(GuestStorage.obbDir(each))
            }
            val data = GuestStorage.dataDir(game)
            random.tree(File(external, "Pictures"))
            val folders = data.walk().filter { it.isDirectory }.toList()
            val targets = external.walk().toList()
            repeat(random.nextInt(4)) { index ->
                Files.createSymbolicLink(File(folders.random(random), "link$index").toPath(), targets.random(random).toPath())
            }
            val expected = files(external).withoutAnswers().filterKeys {
                !it.startsWith("armbat/Android/data/$game/") && !it.startsWith("armbat/Android/private/$game/")
            }

            assertTrue(GuestStorage.clear(game))
            assertFalse(data.exists() || GuestStorage.externalFilesDir(game).exists())
            assertEquals(expected, files(external).withoutAnswers())
            assertFalse("no game named", GuestStorage.clear(""))
            assertEquals(expected, files(external).withoutAnswers())
        }
    }

    /** Folders an older build spelled in lower case come over whole, unless the game has already written to the new one. */
    @Test
    fun oldFoldersMoveToTheSpellingGamesUse() = forAll(cases = 200) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            val root = File(external, "armbat")
            grant(random.nextBoolean())
            val present = listOf("android/data", "android/obb", "Android/data", "Android/obb").filter { random.nextBoolean() }
            for (path in present) random.tree(File(root, "$path/com.a"))
            if (random.nextBoolean()) random.tree(File(root, "android/data/com.other"))
            val before = files(root)

            repeat(random.nextInt(1, 3)) { GuestStorage.ensure("com.a") }

            val expected = before.mapKeys { (path, _) ->
                val moves = listOf("data", "obb").any { path.startsWith("android/$it/com.a/") && "Android/$it" !in present }
                if (moves) "A" + path.drop(1) else path
            }
            assertEquals(expected, files(root).filterKeys { !it.startsWith("Android/private/") })
            // Where games look on a device, letter for letter.
            assertTrue(File(GuestEnvironment.getExternalStorageDirectory(), "Android/obb/com.a").isDirectory)
            assertTrue(File(GuestEnvironment.getExternalStorageDirectory(), "Android/data/com.a/files").isDirectory)
        }
    }

    /**
     * A game with files from an earlier build keeps their folder as its private one, and a game with none gets one
     * apart from Android/data: whatever the game, the player or a kill does then, and no file moves or changes.
     */
    @Test
    fun aGameKeepsItsFoldersForGood() = forAll(cases = 300) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            grant(true)
            val root = File(external, "armbat")
            val shared = File(root, "Android/data/$GAME")
            val apart = File(root, "Android/private/$GAME")
            // Another game's folders, and expansion files put there first, say nothing about this one.
            random.tree(File(root, "Android/data/$GAME.two"))
            if (random.nextBoolean()) random.tree(GuestStorage.obbDir(GAME))
            val earlier = if (random.nextBoolean()) shared else File(root, "android/data/$GAME")
            // It may be all empty folders: added once, and never played.
            if (random.nextInt(3) != 0) random.tree(earlier)
            val old = files(earlier).isNotEmpty()
            // A kill between the steps: the answer is there and no folder yet, or a folder without the answer.
            if (!old && random.nextInt(4) == 0) {
                if (random.nextBoolean()) File(root, "Android/private/$GAME-apart").apply { parentFile!!.mkdirs() }.createNewFile()
                else random.tree(apart)
            }
            if (random.nextInt(4) == 0) {
                // The app starts before it may see the storage: nothing is decided by that.
                grant(false)
                val before = files(external)
                GuestStorage.dataDir(GAME)
                GuestStorage.externalFilesDir(GAME)
                assertEquals(before, files(external))
                grant(true)
            }
            val before = files(external)

            fun check() {
                val steps = listOf(
                    { assertEquals(if (old) shared else apart, GuestStorage.dataDir(GAME)) },
                    { assertEquals(File(shared, if (old) "external/files" else "files"), GuestStorage.externalFilesDir(GAME)) },
                    { assertEquals(File(shared, if (old) "external/cache" else "cache"), GuestStorage.externalCacheDir(GAME)) },
                    { GuestStorage.ensure(GAME) },
                )
                steps.shuffled(random).forEach { it() }
            }
            check()
            assertEquals(
                before.filterValues { it.isNotEmpty() }
                    .mapKeys { (path, _) -> path.replace("armbat/android/data/$GAME/", "armbat/Android/data/$GAME/") },
                files(external).withoutAnswers().filterValues { it.isNotEmpty() },
            )
            repeat(random.nextInt(6)) {
                when (random.nextInt(6)) {
                    0 -> GuestStorage.clear(GAME)
                    1 -> shared.deleteRecursively()
                    2 -> GuestStorage.dataDir(GAME).deleteRecursively()
                    3 -> random.tree(shared)
                    4 -> random.tree(GuestStorage.dataDir(GAME))
                    // The game writes its folder in small letters, and the phone's storage keeps them apart.
                    else -> random.tree(File(root, "android/data/$GAME"))
                }
                check()
            }
            // Its files go; how they lie does not.
            GuestStorage.clear(GAME)
            assertFalse(shared.exists() || apart.exists())
            check()
        }
    }

    /**
     * A save of an earlier build that is copied in after the game was added is the game's save, in any order of adding,
     * looking, copying, starting and kills in between, unless the game has a save of its own by then. That one stays.
     */
    @Test
    fun aSaveCopiedInLateIsNotHidden() = forAll(cases = 500) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            grant(true)
            val root = File(external, "armbat")
            val shared = File(root, "Android/data/$GAME")
            val apart = File(root, "Android/private/$GAME")
            val processes = ReflectionHelpers.getField<MutableMap<*, *>>(GuestStorage, "playing")
            processes.clear()
            var answer: File? = null
            var final = false
            var played = false
            var early: File? = null
            var own: File? = null
            var runs = false

            fun look(ask: () -> Unit = {}) {
                if (!runs && !final) {
                    final = played || early != null || answer == null && files(shared).isNotEmpty()
                    answer = if (final && !played) shared else apart
                }
                ask()
                assertEquals(answer, GuestStorage.dataDir(GAME))
                assertEquals(File(shared, if (answer == shared) "external/files" else "files"), GuestStorage.externalFilesDir(GAME))
                own?.let { assertTrue("the game's own save", it.isFile && it.startsWith(GuestStorage.dataDir(GAME))) }
                if (!played && !runs) early?.let { assertEquals("7", File(GuestStorage.dataDir(GAME), it.relativeTo(shared).path).readText()) }
            }
            repeat(random.nextInt(1, 12)) {
                when (random.nextInt(7)) {
                    0, 1 -> look { GuestStorage.ensure(GAME) }
                    // What 0.1.8 left, its empty folders too.
                    2 -> {
                        listOf("files", "cache", "databases", "shared_prefs", "external/files").forEach { File(shared, it).mkdirs() }
                        early = File(shared, listOf("databases/a.db", "shared_prefs/a.xml", "external/files/a").random(random))
                            .apply { writeText("7") }
                    }
                    // Only the empty folders, or a game's data for its outside folder: no save.
                    3 -> if (random.nextBoolean()) File(shared, "shared_prefs").mkdirs() else random.tree(shared)
                    4 -> if (!runs) look { GuestStorage.start(GAME) }.also { runs = true }
                    5 -> if (runs) {
                        own = File(GuestStorage.dataDir(GAME), "files/own").apply { parentFile!!.mkdirs() }.apply { writeText("1") }
                        if (answer == apart) played = true
                    }
                    else -> {
                        // The process ends, maybe between the two files of a changed answer.
                        processes.clear()
                        runs = false
                        val open = File(root, "Android/private/$GAME-apart")
                        if (!final && !played && early != null && open.exists()) {
                            File(root, "Android/private/$GAME-together").createNewFile()
                        }
                    }
                }
            }
            look()
            processes.clear()
            runs = false
            look()
            look()
        }
    }

    /** A game that builds its external folder's path itself reaches the one it is given, and may delete it. */
    @Test
    fun aPathBuiltByHandIsTheExternalFolder() = forAll(cases = 60) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            grant(true)
            val old = random.nextBoolean()
            if (old) save(external)
            GuestStorage.ensure(GAME)
            val kind = listOf("files", "cache").random(random)
            val built = File(GuestEnvironment.getExternalStorageDirectory(), "Android/data/$GAME/$kind")
            val given = if (kind == "files") GuestStorage.externalFilesDir(GAME) else GuestStorage.externalCacheDir(GAME)
            val private = File(GuestStorage.dataDir(GAME), kind)
            assertEquals("as an earlier build had it", old, built == private)
            assertEquals(!old, built == given)
            if (!old) {
                random.tree(GuestStorage.dataDir(GAME))
                val before = files(GuestStorage.dataDir(GAME))
                assertTrue(built.deleteRecursively())
                assertTrue(private.isDirectory)
                assertEquals(before, files(GuestStorage.dataDir(GAME)))
            }
        }
    }

    /** The app and a game's service process ask at the same time, for a game nobody asked about yet. */
    @Test
    fun allAskersGetOneAnswer() = forAll(cases = 100) { random ->
        inFolder { external ->
            ShadowEnvironment.setExternalStorageDirectory(external.toPath())
            grant(true)
            val old = random.nextBoolean()
            if (old) save(external)
            val folder = File(external, "armbat/Android/${if (old) "data" else "private"}/$GAME")
            val pool = Executors.newFixedThreadPool(4)
            try {
                val answers = List(4) { pool.submit<File> { GuestStorage.ensure(GAME); GuestStorage.dataDir(GAME) } }.map { it.get() }
                assertEquals(List(4) { folder }, answers)
            } finally {
                pool.shutdownNow()
            }
        }
    }

    /** What a game played in an earlier build left. */
    private fun save(external: File, game: String = GAME) = File(external, "armbat/Android/data/$game/shared_prefs/save.xml").run {
        parentFile!!.mkdirs()
        writeText("7")
    }

    private fun grant(all: Boolean) {
        val uid = android.os.Process.myUid()
        shadowOf(app.packageManager).setPackagesForUid(uid, app.packageName)
        shadowOf(app.getSystemService(AppOpsManager::class.java)).setMode(
            "android:manage_external_storage", uid, app.packageName, if (all) AppOpsManager.MODE_ALLOWED else AppOpsManager.MODE_ERRORED,
        )
    }

    /** All files access or not, folder there or not, in any order: one tree, and the guest is told the same as we are. */
    @Test
    fun everyoneSeesTheSameTree() {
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

    /** Without what [GuestStorage] writes down about where a game's private folder is. */
    private fun Map<String, String>.withoutAnswers() = filterKeys { !it.endsWith("-apart") }

    private fun Random.tree(top: File) {
        top.mkdirs()
        repeat(nextInt(4)) {
            val file = File(top, listOf("files", "files/deep/er", "cache", "main", ".hidden").random(this) + "/f" + nextInt(5))
            file.parentFile!!.mkdirs()
            file.writeText("$nextInt")
        }
    }

    private val Random.nextInt: Int get() = nextInt()

    private companion object {
        const val GAME = "com.a"
    }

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
