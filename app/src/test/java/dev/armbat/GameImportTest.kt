// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.CancellationException
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Every shape a game comes in, each as a small archive built here. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GameImportTest {
    @get:Rule
    val folder = TemporaryFolder()

    private lateinit var root: File
    private var freeBytes = Long.MAX_VALUE / 2
    private var check: () -> Unit = {}

    @Before
    fun library() {
        root = File(folder.root, "armbat")
    }

    // ---- Shapes that import ---------------------------------------------

    @Test
    fun plainApk() {
        val apk = apk()
        val app = added(run("game.apk" to apk))

        assertEquals(GAME, app.packageName)
        assertArrayEquals(apk, File(root, "$GAME-1.0.apk").readBytes())
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun apkWithAnyFileName() {
        added(run("download" to apk()))
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun apkWithOnlyArmeabi() {
        added(run("game.apk" to apk(abis = listOf("armeabi"))))
    }

    @Test
    fun apkWithOtherProcessorsToo() {
        added(run("game.apk" to apk(abis = listOf("arm64-v8a", "x86", "armeabi-v7a"))))
    }

    @Test
    fun apkWithoutNativeCode() {
        added(run("game.apk" to apk(abis = emptyList())))
    }

    @Test
    fun baseAndSplitsPickedTogether() {
        val result = run(
            "split_config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "split_config.xhdpi.apk" to split("config.xhdpi"),
            "base.apk" to base(),
        )

        added(result)
        // Named after the manifest's split names, which the platform reports.
        assertEquals(SPLIT_INSTALL, files())
    }

    @Test
    fun saiArchive() {
        val archive = zip(
            "base.apk" to base(),
            "split_config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "split_config.xhdpi.apk" to split("config.xhdpi"),
            "split_config.arm64_v8a.apk" to split("config.arm64_v8a", "arm64-v8a"),
            "meta.sai_v1.json" to "{}".toByteArray(),
            "icon.png" to ByteArray(4),
        )

        added(run("game.apks" to archive))
        assertEquals(SPLIT_INSTALL, files())
    }

    @Test
    fun compressedArchive() {
        val archive = zip(
            "base.apk" to base(),
            "split_config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "split_config.xhdpi.apk" to split("config.xhdpi"),
            stored = false,
        )

        added(run("game.apks" to archive))
        assertEquals(SPLIT_INSTALL, files())
    }

    @Test
    fun bundletoolArchive() {
        val master = base()
        val archive = zip(
            "toc.pb" to ByteArray(8),
            "splits/base-armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "splits/base-armeabi_v7a_2.apk" to split("config.armeabi_v7a", "armeabi-v7a", extra = "newer"),
            "splits/base-master_2.apk" to base(extra = "newer"),
            "splits/base-master.apk" to master,
            "splits/base-xhdpi.apk" to split("config.xhdpi"),
            "standalones/standalone-armeabi_v7a.apk" to apk(),
            "instant/instant-base-master.apk" to base(extra = "instant"),
        )

        added(run("game.apks" to archive))
        assertEquals(SPLIT_INSTALL, files())
        assertArrayEquals(master, File(root, "$GAME-1.0.apk").readBytes())
    }

    @Test
    fun bundletoolArchiveWithOnlyStandalones() {
        val arm = apk()
        val archive = zip(
            "standalones/standalone-arm64_v8a.apk" to apk(abis = listOf("arm64-v8a")),
            "standalones/standalone-armeabi_v7a.apk" to arm,
            "standalones/standalone-x86.apk" to apk(abis = listOf("x86")),
        )

        added(run("game.apks" to archive))
        assertArrayEquals(arm, File(root, "$GAME-1.0.apk").readBytes())
    }

    @Test
    fun xapkWithExpansionFile() {
        val manifest = """{"xapk_version":1,"package_name":"$GAME","expansions":[
            {"file":"data/first.bin","install_location":"EXTERNAL_STORAGE",
             "install_path":"Android/obb/$GAME/main.1.$GAME.obb"}]}"""
        val archive = zip(
            "manifest.json" to manifest.toByteArray(),
            "$GAME.apk" to apk(),
            "data/first.bin" to OBB,
            "Android/obb/$GAME/patch.1.$GAME.obb" to OBB,
        )

        added(run("game.xapk" to archive))
        assertEquals(
            listOf("Android/obb/$GAME/main.1.$GAME.obb", "Android/obb/$GAME/patch.1.$GAME.obb", "$GAME-1.0.apk"),
            files(),
        )
        assertArrayEquals(OBB, File(root, "Android/obb/$GAME/main.1.$GAME.obb").readBytes())
    }

    @Test
    fun xapkWithSplits() {
        val archive = zip(
            "manifest.json" to """{"xapk_version":2,"split_apks":[]}""".toByteArray(),
            "$GAME.apk" to base(),
            "config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "config.xhdpi.apk" to split("config.xhdpi"),
        )

        added(run("game.xapk" to archive))
        assertEquals(SPLIT_INSTALL, files())
    }

    @Test
    fun plainApkmArchive() {
        val archive = zip(
            "info.json" to "{}".toByteArray(),
            "base.apk" to base(),
            "split_config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "split_config.xhdpi.apk" to split("config.xhdpi"),
        )

        added(run("game.apkm" to archive))
        assertEquals(SPLIT_INSTALL, files())
    }

    @Test
    fun zipWithApkAndObbFolder() {
        val archive = zip(
            "Game v1/game.apk" to apk(),
            "Game v1/Android/obb/$GAME/main.1.$GAME.obb" to OBB,
            "Game v1/Android/obb/$GAME/more/extra.dat" to OBB,
            "Game v1/readme.txt" to ByteArray(3),
            "__MACOSX/Game v1/._game.apk" to ByteArray(3),
        )

        added(run("game.zip" to archive))
        assertEquals(
            listOf("Android/obb/$GAME/main.1.$GAME.obb", "Android/obb/$GAME/more/extra.dat", "$GAME-1.0.apk"),
            files(),
        )
    }

    @Test
    fun zipWithTheGamesDataFolder() {
        val archive = zip(
            "Game v1/game.apk" to apk(),
            "Game v1/Android/data/$GAME/files/data/level1.pak" to OBB,
            "Game v1/Android/data/$GAME/files/data/level2.pak" to OBB,
            "Game v1/Android/data/$GAME/files/save.dat" to OBB,
            "Game v1/Android/data/$GAME/databases/old.db" to OBB,
            "Game v1/Android/data/com.example.other/files/x.pak" to OBB,
        )
        added(run("game.zip" to archive))
        assertEquals(
            listOf(
                "Android/data/$GAME/files/data/level1.pak",
                "Android/data/$GAME/files/data/level2.pak",
                "Android/data/$GAME/files/save.dat",
                "$GAME-1.0.apk",
            ),
            files(),
        )

        // Played since: the save stays, and only what is gone comes back.
        val external = File(root, "Android/data/$GAME")
        File(external, "files/save.dat").writeText("level 9")
        File(external, "files/data/level2.pak").delete()
        assertTrue(run("game.zip" to archive).single() is ImportResult.Expansions)
        assertEquals("level 9", File(external, "files/save.dat").readText())
        assertArrayEquals(OBB, File(external, "files/data/level2.pak").readBytes())
        assertTrue(run("game.zip" to archive).single() is ImportResult.Duplicate)
    }

    @Test
    fun aDataFolderCannotLeaveItsGame() {
        refused(ImportProblem.Unreadable, "game.zip" to zip("game.apk" to apk(), "Android/data/$GAME/files/../../x" to OBB))
        refused(ImportProblem.Unreadable, "game.zip" to zip("game.apk" to apk(), "Android/data/$GAME/files//x" to OBB))
    }

    @Test
    fun aFailedMoveTakesTheDataBack() {
        run("game.apk" to apk())
        val before = contents()
        val archive = zip("game.apk" to apk(code = 2, name = "2.0"), "Android/data/$GAME/files/a/b.pak" to OBB)
        var broken = false
        val importer = GameImport(root, SDK, shelf, { freeBytes }, rename = { from, to ->
            // The game's own archive cannot be moved in, and all that can be taken back is.
            if (to.name.endsWith("2.0.apk")) broken = true
            !to.name.endsWith("2.0.apk") && from.renameTo(to)
        })
        val result = importer.run(listOf(picked("game.zip", archive))).single()

        assertEquals(ImportProblem.NotSaved, (result as ImportResult.Refused).problem)
        assertTrue(broken)
        assertEquals(before, contents())
    }

    @Test
    fun looseExpansionFile() {
        val result = run("main.12.$GAME (1).obb" to OBB)

        assertEquals(listOf(ImportResult.Expansions(GAME, null)), result)
        assertEquals(listOf("Android/obb/$GAME/main.12.$GAME.obb"), files())
    }

    @Test
    fun unnamedExpansionFileGoesToTheGamePickedWithIt() {
        added(run("data.obb" to OBB, "game.apk" to apk()))
        assertTrue(File(root, "Android/obb/$GAME/data.obb").isFile)
    }

    @Test
    fun fileFromAProviderThatOnlyStreams() {
        val apk = apk()
        val result = importer().run(
            listOf(PickedFile("game.apk") { PickedFile.Opened(null, -1, ByteArrayInputStream(apk)) }),
        )

        added(result)
        assertArrayEquals(apk, File(root, "$GAME-1.0.apk").readBytes())
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun twoGamesAtOnce() {
        val result = run("a.apk" to apk(), "b.apk" to apk("com.example.other"), "c.apk" to apk("com.example.x", abis = listOf("x86")))

        assertEquals(2, result.count { it is ImportResult.Added })
        assertEquals(ImportResult.Refused("c.apk", ImportProblem.OtherProcessor(listOf("x86"))), result.last())
        assertEquals(listOf("com.example.other-1.0.apk", "$GAME-1.0.apk").sorted(), files())
    }

    // ---- What is already there ------------------------------------------

    @Test
    fun sameVersionIsNotAddedTwice() {
        run("game.apk" to apk())
        val result = run("game.apk" to apk(extra = "rebuilt"))

        assertTrue(result.single() is ImportResult.Duplicate)
        assertArrayEquals(apk(), File(root, "$GAME-1.0.apk").readBytes())
    }

    @Test
    fun rebuiltTestArchiveReplaces() {
        run("game.apk" to apk())
        val rebuilt = apk(extra = "rebuilt")

        val replaced = run("game.apk" to rebuilt, replaceChanged = true).single()
        assertTrue((replaced as ImportResult.Added).replaced)
        assertArrayEquals(rebuilt, File(root, "$GAME-1.0.apk").readBytes())
        assertTrue(run("game.apk" to rebuilt, replaceChanged = true).single() is ImportResult.Duplicate)
    }

    @Test
    fun newVersionReplacesTheOldOneAndItsSplits() {
        run("base.apk" to base(), "s.apk" to split("config.armeabi_v7a", "armeabi-v7a"))
        added(run("game.apk" to apk(code = 2, name = "2.0")))

        assertEquals(listOf("$GAME-2.0.apk"), files())
    }

    @Test
    fun missingExpansionFileIsAddedToAGameThatIsThere() {
        run("game.apk" to apk())
        val archive = zip("game.apk" to apk(), "Android/obb/$GAME/main.1.$GAME.obb" to OBB)

        val first = run("game.xapk" to archive).single()
        assertEquals(GAME, (first as ImportResult.Expansions).app?.packageName)
        assertTrue(File(root, "Android/obb/$GAME/main.1.$GAME.obb").isFile)
        assertTrue(run("game.xapk" to archive).single() is ImportResult.Duplicate)
    }

    // ---- Why a game cannot run ------------------------------------------

    @Test
    fun only64Bit() {
        refused(ImportProblem.Only64Bit, "game.apk" to apk(abis = listOf("x86_64", "arm64-v8a")))
        refused(
            ImportProblem.Only64Bit,
            "game.apks" to zip("base.apk" to base(), "s.apk" to split("config.arm64_v8a", "arm64-v8a")),
        )
    }

    @Test
    fun onlyX86() {
        refused(ImportProblem.OtherProcessor(listOf("x86")), "game.apk" to apk(abis = listOf("x86")))
    }

    @Test
    fun newerAndroid() {
        refused(ImportProblem.NewerAndroid(36), "game.apk" to apk(minSdk = 36))
        added(run("game.apk" to apk(minSdk = SDK)))
    }

    @Test
    fun partsMissing() {
        refused(ImportProblem.Incomplete, "split.apk" to split("config.armeabi_v7a", "armeabi-v7a"))
        refused(ImportProblem.Incomplete, "base.apk" to base())
        // A split of another version is not a part of this game.
        refused(ImportProblem.Incomplete, "base.apk" to base(), "s.apk" to split("config.xhdpi", code = 2))
    }

    @Test
    fun encrypted() {
        refused(ImportProblem.Encrypted, "game.apkm" to ByteArray(64) { it.toByte() })
        refused(ImportProblem.Encrypted, "game.zip" to locked(zip("game.apk" to apk())))
    }

    @Test
    fun damaged() {
        refused(ImportProblem.Unreadable, "game.apk" to ByteArray(0))
        refused(ImportProblem.Unreadable, "game.apk" to apk().copyOf(200))
        refused(ImportProblem.Unreadable, "photos.zip" to zip("a.jpg" to ByteArray(9)))
        refused(ImportProblem.Unreadable, "game.apk" to zip("AndroidManifest.xml" to ByteArray(9)))

        // One flipped byte in the expansion file, which only its CRC tells.
        val archive = zip("game.apk" to apk(), "Android/obb/$GAME/main.1.$GAME.obb" to OBB)
        val at = String(archive, Charsets.ISO_8859_1).indexOf(String(OBB, Charsets.ISO_8859_1))
        archive[at + 10] = (archive[at + 10] + 1).toByte()
        refused(ImportProblem.Unreadable, "game.xapk" to archive)
    }

    @Test
    fun oneDamagedFileRefusesThePick() {
        refused(ImportProblem.Unreadable, "base.apk" to apk(), "split.apk" to ByteArray(5))
    }

    @Test
    fun expansionFileWithoutAGame() {
        refused(ImportProblem.UnnamedExpansion, "data.obb" to OBB)
    }

    // ---- Nothing outside, nothing half ----------------------------------

    @Test
    fun pathsThatLeaveTheLibraryAreRefused() {
        val slips = listOf(
            "../evil.apk",
            "Android/obb/$GAME/../../../../evil.obb",
            "Android\\obb\\$GAME\\..\\..\\evil.obb",
        )
        for (slip in slips) {
            refused(ImportProblem.Unreadable, "game.zip" to zip("game.apk" to apk(), slip to apk()))
        }
        val manifest = """{"expansions":[{"file":"a.bin","install_path":"Android/obb/$GAME/../../../evil.obb"}]}"""
        refused(
            ImportProblem.Unreadable,
            "game.xapk" to zip("manifest.json" to manifest.toByteArray(), "game.apk" to apk(), "a.bin" to OBB),
        )
        refused(ImportProblem.Unreadable, "game.apk" to apk("../../evil"))
        refused(ImportProblem.Unreadable, "base.apk" to apk(), "s.apk" to split("../evil", "armeabi-v7a"))
        assertEquals(listOf("armbat"), folder.root.list()?.toList())
    }

    @Test
    fun anArchiveBringsNoFilesForOtherGames() {
        added(run("game.zip" to zip("game.apk" to apk(), "Android/obb/com.example.other/main.1.com.example.other.obb" to OBB)))
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun lowSpaceIsSaidBeforeAnythingIsWritten() {
        val apk = apk()
        freeBytes = GameImport.RESERVE + apk.size - 1
        var written = false
        val result = GameImport(root, SDK, shelf, { freeBytes }, progress = { _, _ -> written = true }).run(listOf(picked("game.apk", apk)))

        val problem = ImportProblem.NoRoom(GameImport.RESERVE + apk.size, freeBytes)
        assertEquals(listOf(ImportResult.Refused("game.apk", problem)), result)
        assertFalse(written)
        assertEquals(emptyList<String>(), files())

        freeBytes++
        added(run("game.apk" to apk))
    }

    @Test
    fun cancelLeavesNothing() {
        run("game.apk" to apk())
        var calls = 0
        check = { if (++calls > 2) throw CancellationException() }
        try {
            run("game.xapk" to zip("game.apk" to apk(code = 2, name = "2.0"), "main.2.$GAME.obb" to OBB))
            fail("not cancelled")
        } catch (_: CancellationException) {
        }
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun aFailedMovePutsTheOldGameBack() {
        val old = apk()
        run("game.apk" to old, "main.1.$GAME.obb" to OBB)
        // A file where the game's obb subfolder would have to be.
        File(root, "Android/obb/$GAME/sub").writeText("in the way")
        val archive = zip(
            "game.apk" to apk(code = 2, name = "2.0"),
            "Android/obb/$GAME/main.1.$GAME.obb" to OBB + OBB,
            "Android/obb/$GAME/sub/file.dat" to OBB,
        )

        assertEquals(listOf(ImportResult.Refused("game.apk", ImportProblem.NotSaved)), run("game.zip" to archive))
        assertArrayEquals(old, File(root, "$GAME-1.0.apk").readBytes())
        assertArrayEquals(OBB, File(root, "Android/obb/$GAME/main.1.$GAME.obb").readBytes())
        assertEquals(3, files().size)
    }

    @Test
    fun anUpdateThatDiesBetweenTwoMovesLosesNothing() {
        class Killed : Error()

        val old = arrayOf(
            "base.apk" to base(),
            "split_config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a"),
            "main.1.$GAME.obb" to OBB,
        )
        val new = zip(
            "base.apk" to apk(abis = emptyList(), splitRequired = true, code = 2, name = "2.0"),
            "split_config.armeabi_v7a.apk" to split("config.armeabi_v7a", "armeabi-v7a", code = 2),
            "Android/obb/$GAME/main.1.$GAME.obb" to OBB + OBB,
        )
        var moves = 0
        while (true) {
            root.deleteRecursively()
            run(*old)
            val before = contents()
            // Once killed, the process moves nothing any more, not even to clean up.
            var made = 0
            val rename = { from: File, to: File -> if (made++ >= moves) throw Killed() else from.renameTo(to) }
            try {
                added(GameImport(root, SDK, shelf, { freeBytes }, rename = rename).run(listOf(picked("game.apks", new))))
                break
            } catch (_: Killed) {
            }
            GameImport.clean(root)
            assertEquals("killed at move $moves", before, contents())
            moves++
        }
        assertEquals("two for the expansion file, two asides, two into place", 6, moves)
    }

    @Test
    fun theOldGameIsKeptWhenItCannotBePutBack() {
        val old = apk()
        run("game.apk" to old)
        val before = contents()
        var made = 0
        // The storage fails for good after the old APK went aside.
        val importer = GameImport(root, SDK, shelf, { freeBytes }, rename = { from, to -> made++ == 0 && from.renameTo(to) })
        val pick = listOf(picked("game.apk", apk(code = 2, name = "2.0")), picked("other.apk", apk("org.other.game")))

        assertEquals(
            listOf("game.apk", "other.apk").map { ImportResult.Refused(it, ImportProblem.NotSaved) },
            importer.run(pick),
        )
        assertTrue(GameImport.clean(root))
        assertEquals(before, contents())
    }

    @Test
    fun sizesThatOverflowDoNotFit() {
        for (size in listOf(Long.MAX_VALUE, Long.MAX_VALUE - GameImport.RESERVE + 1)) {
            val archive = resized(zip("game.apk" to apk(), "main.1.$GAME.obb" to OBB), size)
            refused(ImportProblem.NoRoom(Long.MAX_VALUE, freeBytes), "game.xapk" to archive)
        }
        refused(ImportProblem.Unreadable, "game.xapk" to resized(zip("game.apk" to apk(), "main.1.$GAME.obb" to OBB), -1L shl 40))
    }

    // ---- Fixtures -------------------------------------------------------

    private val shelf = object : GameImport.Shelf {
        override fun inspect(path: String): ApkInfo? = ZipFile(path).use { zip ->
            val header = zip.getInputStream(zip.getEntry(ApkManifest.FILE)).use { ApkManifest.header(it.readBytes()) }
                ?: return null
            ApkInfo(path, "Game", header.packageName, header.versionName.orEmpty(), 0, emptyList(), emptyList(), null)
        }

        override fun installed(packageName: String): List<ApkInfo> =
            root.listFiles { file -> file.isFile }.orEmpty().mapNotNull { inspect(it.path) }
                .filter { it.packageName == packageName }

        override fun expansionFolder(packageName: String) = File(root, "Android/obb/$packageName")

        override fun dataFolder(packageName: String) = File(root, "Android/data/$packageName")

        override fun prepare(packageName: String) {
            expansionFolder(packageName).mkdirs()
            File(dataFolder(packageName), "files").mkdirs()
        }
    }

    private fun importer() = GameImport(root, SDK, shelf, { freeBytes }, { check() })

    private fun picked(name: String, content: ByteArray): PickedFile =
        PickedFile(name, PickedFile.of(folder.newFolder().let { File(it, "content").apply { writeBytes(content) } }).open)

    private fun run(vararg files: Pair<String, ByteArray>, replaceChanged: Boolean = false): List<ImportResult> {
        val picked = files.map { (name, content) -> picked(name, content) }
        val result = try {
            importer().run(picked, replaceChanged)
        } finally {
            assertFalse("staging is left", File(root, GameImport.STAGING).exists())
            folder.root.listFiles { file -> file != root }?.forEach { it.deleteRecursively() }
        }
        return result
    }

    private fun added(result: List<ImportResult>): ApkInfo = (result.single() as ImportResult.Added).app

    private fun refused(problem: ImportProblem, vararg files: Pair<String, ByteArray>) {
        assertEquals(problem, (run(*files).single() as ImportResult.Refused).problem)
        assertEquals(emptyList<String>(), files())
    }

    /** Every file in the library with what is in it. */
    private fun contents(): Map<String, List<Byte>> = files().associateWith { File(root, it).readBytes().toList() }

    /** [archive] with the size its table gives for the last entry replaced by [size], in a zip64 field. */
    private fun resized(archive: ByteArray, size: Long): ByteArray {
        val bytes = ByteBuffer.wrap(archive).order(ByteOrder.LITTLE_ENDIAN)
        val end = archive.size - 22
        var at = bytes.getInt(end + 16)
        repeat(bytes.getShort(end + 10) - 1) {
            at += 46 + bytes.getShort(at + 28) + bytes.getShort(at + 30) + bytes.getShort(at + 32)
        }
        val nameEnd = at + 46 + bytes.getShort(at + 28)
        val extra = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN).putShort(1).putShort(8).putLong(size).array()
        bytes.putInt(at + 24, -1)
        bytes.putShort(at + 30, (bytes.getShort(at + 30) + 12).toShort())
        bytes.putInt(end + 12, bytes.getInt(end + 12) + 12)
        return archive.copyOf(nameEnd) + extra + archive.copyOfRange(nameEnd, archive.size)
    }

    /** Every file in the library, by its path. */
    private fun files(): List<String> =
        root.walk().filter { it.isFile }.map { it.relativeTo(root).path }.sorted().toList()

    private fun apk(
        packageName: String = GAME,
        abis: List<String> = listOf("armeabi-v7a"),
        code: Int = 1,
        name: String? = "1.0",
        minSdk: Int = 9,
        split: String? = null,
        splitRequired: Boolean = false,
        extra: String = "",
    ): ByteArray {
        val attributes = LinkedHashMap<String, Any>()
        attributes["package"] = packageName
        attributes["versionCode"] = code
        name?.let { attributes["versionName"] = it }
        split?.let { attributes["split"] = it }
        if (splitRequired) {
            attributes["isSplitRequired"] = true
        }
        val manifest = document(
            element("manifest", attributes, element("uses-sdk", mapOf("minSdkVersion" to minSdk)), element("application")),
        )
        val entries = listOf(ApkManifest.FILE to manifest, "assets/extra" to extra.toByteArray()) +
            abis.map { "lib/$it/libgame.so" to ByteArray(16) }
        return zip(*entries.toTypedArray(), stored = false)
    }

    private fun base(extra: String = "") = apk(abis = emptyList(), splitRequired = true, extra = extra)

    private fun split(name: String, vararg abis: String, code: Int = 1, extra: String = "") =
        apk(abis = abis.toList(), split = name, name = null, code = code, extra = extra)

    private fun zip(vararg entries: Pair<String, ByteArray>, stored: Boolean = true): ByteArray {
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip ->
            for ((name, content) in entries) {
                val entry = ZipEntry(name)
                entry.time = 0
                if (stored) {
                    entry.method = ZipEntry.STORED
                    entry.size = content.size.toLong()
                    entry.crc = CRC32().apply { update(content) }.value
                }
                zip.putNextEntry(entry)
                zip.write(content)
                zip.closeEntry()
            }
        }
        return out.toByteArray()
    }

    /** [archive] with the "encrypted" flag on its last central directory entry, as a password sets it. */
    private fun locked(archive: ByteArray): ByteArray {
        val at = String(archive, Charsets.ISO_8859_1).lastIndexOf("PK\u0001\u0002")
        archive[at + 8] = (archive[at + 8].toInt() or 1).toByte()
        return archive
    }

    private companion object {
        const val SDK = 35
        const val GAME = "com.example.game"
        val OBB = ByteArray(5000) { (it * 31 + it / 256).toByte() }
        val SPLIT_INSTALL = listOf(
            "$GAME-1.0.apk",
            "$GAME-1.0.splits/config.armeabi_v7a.apk",
            "$GAME-1.0.splits/config.xhdpi.apk",
        )
    }
}
