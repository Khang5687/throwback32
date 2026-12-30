// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.util.zip.ZipFile
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** What a pick with expansion files says and leaves on the disk; ObbLinksPropertyTest has what goes wrong. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ObbLinksTest {
    @get:Rule
    val folder = TemporaryFolder()

    private lateinit var root: File
    private lateinit var downloads: File
    private var freeBytes = Long.MAX_VALUE / 2
    private var step = {}

    @Before
    fun folders() {
        root = folder.newFolder("library")
        downloads = folder.newFolder("Download")
    }

    @Test
    fun aGameWithBothExpansionFilesIsThereBeforeAByteIsCopied() {
        val result = import(picked("game.apk", apk(1)), picked(MAIN, OBB), picked(PATCH, OBB + 1))

        assertEquals(GameNote.COPYING, (result as ImportResult.Added).app.note)
        assertEquals(listOf(MAIN, PATCH), obbs().of(GAME).map { it.name })
        assertEquals(emptyList<String>(), files())
        assertEquals(2L * OBB.size + 1, obbs().outstanding())

        obbs().all().forEach { assertNull(obbs().settle(it)) }
        assertEquals(listOf("Android/obb/$GAME/$MAIN", "Android/obb/$GAME/$PATCH"), files())
        assertArrayEquals(OBB, File(root, "Android/obb/$GAME/$MAIN").readBytes())
        assertEquals(0L, obbs().outstanding())
        assertNull(obbs().note(GAME))
        obbs().sweep()
        assertEquals(emptyList<String>(), File(folder.root, "linked-obb").list().orEmpty().toList())
    }

    @Test
    fun anExpansionFilePickedLaterIsLinkedToTheGameThatIsThere() {
        import(picked("game.apk", apk(1)))
        val obb = picked(MAIN, OBB)

        val result = import(obb) as ImportResult.Expansions
        assertEquals(GameNote.COPYING, result.app?.note)
        assertTrue(obbs().has(GAME, MAIN, OBB.size.toLong()))
        // The same two again: nothing is new.
        assertTrue(import(File(downloads, "game.apk"), obb) is ImportResult.Duplicate)
    }

    /** Nobody would see that the picked file has to stay. */
    @Test
    fun anExpansionFileOfNoGameIsCopiedFirst() {
        assertEquals(ImportResult.Expansions(GAME, null), import(picked(MAIN, OBB)))
        assertEquals(listOf("Android/obb/$GAME/$MAIN"), files())
        assertEquals(emptyList<ObbLinks.Link>(), obbs().all())
    }

    /** The caller deletes what it had copied (a developer's update), so nothing may point there. */
    @Test
    fun aReplacedBuildIsCopiedFirst() {
        import(picked("game.apk", apk(1)))
        import(picked(MAIN, OBB), replaceChanged = true)
        assertEquals(listOf("Android/obb/$GAME/$MAIN"), files())
        assertEquals(emptyList<ObbLinks.Link>(), obbs().all())
    }

    @Test
    fun aPairThatDoesNotFitIsRefused() {
        freeBytes = GameImport.RESERVE + OBB.size
        val result = import(picked("game.apk", apk(1)), picked(MAIN, OBB)) as ImportResult.Refused
        assertTrue("$result", result.problem is ImportProblem.NoRoom)
        assertEquals(emptyList<ObbLinks.Link>(), obbs().all())
        assertNull(links().find(GAME))
    }

    /** A provider that streams has no file to point to; it takes the place of one that was linked. */
    @Test
    fun aStreamedFileEndsTheLink() {
        import(picked("game.apk", apk(1)), picked(MAIN, OBB))
        val fresh = OBB + 7
        val streamed = PickedFile(MAIN) { PickedFile.Opened(null, -1, fresh.inputStream()) }
        run(listOf(streamed), false)
        assertEquals(emptyList<ObbLinks.Link>(), obbs().all())
        assertArrayEquals(fresh, File(root, "Android/obb/$GAME/$MAIN").readBytes())
    }

    /** The user hears about a file he moved away too early, and can put it back. */
    @Test
    fun aMissingFileIsSaidAndFoundAgain() {
        val obb = picked(MAIN, OBB)
        import(picked("game.apk", apk(1)), obb)
        val away = File(downloads, "away")
        assertTrue(obb.renameTo(away))
        assertEquals(GameNote.GONE, obbs().settle(obbs().all().single()))
        assertEquals(GameNote.GONE, obbs().note(GAME))

        assertTrue(away.renameTo(obb))
        assertNull(obbs().settle(obbs().all().single()))
        assertEquals(listOf("Android/obb/$GAME/$MAIN"), files())
    }

    /** A start of a game reads the same storage. */
    @Test
    fun theCopyWaitsWhileAGameStarts() {
        import(picked("game.apk", apk(1)), picked(MAIN, OBB))
        var time = 0L
        val before = CopyBreak.now
        // Each look at the clock is a second later.
        CopyBreak.now = { time += 1000; time }
        try {
            CopyBreak.stage(LaunchStage.SURFACE)
            CopyBreak.stage(LaunchStage.READY)
            step = CopyBreak::await
            assertNull(obbs().settle(obbs().all().single()))
            assertTrue("$time", time in 11_000..20_000)
        } finally {
            CopyBreak.now = before
            CopyBreak.stage(LaunchStage.READY)
        }
        assertFalse(obbs().has(GAME, MAIN, OBB.size.toLong()))
    }

    // ---- Fixtures -------------------------------------------------------

    private val shelf = object : GameImport.Shelf {
        override fun inspect(path: String): ApkInfo? = ZipFile(path).use { zip ->
            val header = ApkManifest.header(zip.getInputStream(zip.getEntry(ApkManifest.FILE)).readBytes()) ?: return null
            val code = header.versionCode?.toLong() ?: 0
            ApkInfo(path, "Game", header.packageName, header.versionName.orEmpty(), 0, emptyList(), emptyList(), null, versionCode = code)
        }

        override fun installed(packageName: String): List<ApkInfo> =
            root.listFiles { file -> file.isFile }.orEmpty().mapNotNull { inspect(it.path) }

        override fun expansionFolder(packageName: String) = File(root, "Android/obb/$packageName")

        override fun prepare(packageName: String) = Unit
    }

    private fun links() = GameLinks(File(folder.root, "linked"), root, freeBytes = { freeBytes })

    private fun obbs() = ObbLinks(File(folder.root, "linked-obb"), root, { freeBytes }, step = { step() })

    private fun import(vararg picked: File, replaceChanged: Boolean = false): ImportResult =
        run(picked.map(PickedFile::of), replaceChanged)

    private fun run(picked: List<PickedFile>, replaceChanged: Boolean): ImportResult =
        GameImport(root, 35, shelf, { freeBytes }, links = links(), obbs = obbs()).run(picked, replaceChanged).single()

    private fun picked(name: String, content: ByteArray): File = File(downloads, name).apply { writeBytes(content) }

    private fun files(): List<String> =
        root.walk().filter { it.isFile }.map { it.relativeTo(root).path }.sorted().toList()

    private fun apk(code: Int): ByteArray {
        val top = listOf(Attr("package", GAME), android("versionCode", code), android("versionName", "$code.0"))
        return packed(
            listOf(
                Packed(ApkManifest.FILE, compiled(Tag("manifest", top, listOf(Tag("application"))))),
                Packed("lib/armeabi-v7a/libgame.so", ByteArray(40)),
            ),
        )
    }

    private companion object {
        const val GAME = "com.example.game"
        const val MAIN = "main.1.$GAME.obb"
        const val PATCH = "patch.1.$GAME.obb"
        val OBB = ByteArray(5000) { (it * 31 + it / 256).toByte() }
    }
}
