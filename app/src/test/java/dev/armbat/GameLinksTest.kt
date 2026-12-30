// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream
import org.junit.After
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
import org.json.JSONObject
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Games added by reference: playable from the picked file, copied behind it, swapped in. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GameLinksTest {
    @get:Rule
    val folder = TemporaryFolder()

    private lateinit var root: File
    private lateinit var private: File
    private lateinit var downloads: File
    private var freeBytes = Long.MAX_VALUE / 2
    private var step: () -> Unit = {}
    private var rename: (File, File) -> Boolean = File::renameTo

    /** What the user's own files must still be at the end of every test. */
    private val own = HashMap<File, ByteArray?>()

    @Before
    fun folders() {
        root = File(folder.root, "armbat").apply { mkdirs() }
        private = File(folder.root, "private")
        downloads = folder.newFolder("Download")
    }

    @After
    fun theUsersFilesAreUntouched() {
        for ((file, content) in own) {
            if (content == null) {
                assertFalse(file.exists())
            } else {
                assertArrayEquals(file.name, content, file.readBytes())
            }
        }
        assertEquals(own.filterValues { it != null }.keys, downloads.listFiles()!!.toSet())
    }

    // ---- The way it should go -------------------------------------------

    @Test
    fun theGameIsThereBeforeAByteIsCopied() {
        val apk = picked("game.apk", apk())
        val app = added(import(apk))

        assertEquals(GameNote.COPYING, app.note)
        assertArrayEquals(own[apk], File(app.path).readBytes())
        assertEquals(emptyList<String>(), files())
        assertEquals(listOf(app), shown())
    }

    @Test
    fun theCopyIsSwappedInUnderTheSamePath() {
        val apk = picked("game.apk", apk())
        val app = added(import(apk))
        val open = RandomAccessFile(app.path, "r")

        assertNull(settle())

        // The game keeps the path it was given, now the library's own file, and what it had open.
        assertEquals(listOf("$GAME-1.0.apk"), files())
        assertEquals(File(root, "$GAME-1.0.apk"), File(app.path).canonicalFile)
        assertArrayEquals(own[apk], File(app.path).readBytes())
        val read = ByteArray(open.length().toInt()).also(open::readFully)
        assertArrayEquals(own[apk], read)
        open.close()
        val after = shown().single()
        assertEquals(app.path, after.path)
        assertNull(after.note)
        // The picked file is the user's to delete now.
        delete(apk)
        assertEquals(app.path, shown().single().path)
        assertTrue(File(app.path).isFile)
    }

    @Test
    fun splitsAreFoundNextToTheLink() {
        val base = picked("base.apk", apk(abis = emptyList(), splitRequired = true))
        val abi = picked("split_config.armeabi_v7a.apk", split("config.armeabi_v7a", "armeabi-v7a"))
        val other = picked("split_config.arm64_v8a.apk", split("config.arm64_v8a", "arm64-v8a"))
        val app = added(import(other, abi, base))

        assertEquals(listOf("config.armeabi_v7a.apk"), ApkSplits.paths(app.path).map { File(it).name })
        assertArrayEquals(own[abi], File(ApkSplits.paths(app.path).single()).readBytes())
        assertNull(settle())
        assertEquals(listOf("$GAME-1.0.apk", "$GAME-1.0.splits/config.armeabi_v7a.apk"), files())
        assertArrayEquals(own[abi], File(ApkSplits.paths(app.path).single()).readBytes())
    }

    /** Records of app 0.1.8 have no version code; the game's page and its settings need it. */
    @Test
    fun aRecordWithoutAVersionCodeAsksTheArchive() {
        val apk = picked("game.apk", apk(code = 7))
        val app = added(import(apk))
        val record = File(private, "$GAME.json")
        val json = JSONObject(record.readText())
        assertEquals(7, json.remove("versionCode"))
        record.writeText(json.toString())

        assertEquals(app, links().find(GAME)!!.app)
        // The card is out: the game is still listed, and right again when the card is back.
        val aside = File(folder.root, "aside")
        assertTrue(apk.renameTo(aside))
        assertEquals(0L, links().find(GAME)!!.app.versionCode)
        assertTrue(aside.renameTo(apk))
        assertEquals(7L, links().find(GAME)!!.app.versionCode)
    }

    @Test
    fun theSameGameIsNotAddedTwice() {
        val apk = picked("game.apk", apk())
        added(import(apk))
        assertTrue(import(apk).single() is ImportResult.Duplicate)
        settle()
        assertTrue(import(apk).single() is ImportResult.Duplicate)
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun anUpdateTakesThePlaceOfTheOldVersionWhenItIsCopied() {
        old()
        val app = added(import(picked("new.apk", apk(code = 2, name = "2.0"))))

        assertEquals(listOf("$GAME-1.0.apk"), files())
        assertEquals(listOf(app), shown())
        assertNull(settle())
        assertEquals(listOf("$GAME-2.0.apk"), files())
        assertEquals(listOf("2.0"), shown().map { it.version })
    }

    @Test
    fun archivesAndExpansionFilesAreStillCopiedFirst() {
        val inside = picked("game.xapk", zip("game.apk" to apk()))
        assertNull(added(import(inside)).note)
        val apk = picked("other.apk", apk("org.other.game"))
        val obb = picked("main.1.org.other.game.obb", ByteArray(5000))
        assertNull(added(import(apk, obb)).note)
        assertNull(links().find("org.other.game"))
    }

    @Test
    fun aFileThatDoesNotFitIsRefusedAsBefore() {
        val apk = picked("game.apk", apk())
        freeBytes = GameImport.RESERVE + apk.length() - 1
        assertEquals(
            ImportResult.Refused("game.apk", ImportProblem.NoRoom(GameImport.RESERVE + apk.length(), freeBytes)),
            import(apk).single(),
        )
        assertEquals(emptyList<ApkInfo>(), shown())
        nothingIsLeft()
    }

    // ---- The ways it fails ----------------------------------------------

    @Test
    fun aFileThatIsGoneIsSaidSo() {
        val apk = picked("game.apk", apk())
        val app = added(import(apk))
        delete(apk)

        assertEquals(GameNote.GONE, settle())
        assertEquals(listOf(app.copy(note = GameNote.GONE)), shown())
        nothingIsLeft()
        // It is back (a card that was out): the copy goes on.
        val content = apk()
        apk.writeBytes(content)
        apk.setLastModified(TIME)
        own[apk] = content
        assertNull(settle())
        assertNull(shown().single().note)
    }

    @Test
    fun aFileDeletedDuringTheCopyIsStillCopied() {
        val apk = picked("game.apk", apk())
        added(import(apk))
        step = { if (apk.exists()) delete(apk) }

        // The first step comes with the file open.
        assertNull(settle())
        assertNull(shown().single().note)
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun aFileThatChangedIsSaidSo() {
        val apk = picked("game.apk", apk())
        val app = added(import(apk))
        change(apk, apk(code = 3))

        assertEquals(GameNote.CHANGED, settle())
        assertEquals(listOf(app.copy(note = GameNote.CHANGED)), shown())
        nothingIsLeft()
    }

    @Test
    fun aFileThatChangesDuringTheCopyIsSaidSo() {
        val apk = picked("game.apk", apk())
        added(import(apk))
        var first = true
        step = {
            if (first) {
                first = false
                change(apk, own[apk]!!.copyOf().also { it[100]++ })
            }
        }

        assertEquals(GameNote.CHANGED, settle())
        assertEquals(GameNote.CHANGED, shown().single().note)
        nothingIsLeft()
    }

    @Test
    fun aFileThatIsDamagedInsideIsSaidSo() {
        val content = apk(extra = "some game data that is stored as it is")
        content[String(content, Charsets.ISO_8859_1).indexOf("some game data")]++
        val app = added(import(picked("game.apk", content)))

        assertEquals(GameNote.DAMAGED, settle())
        assertEquals(listOf(app.copy(note = GameNote.DAMAGED)), shown())
        nothingIsLeft()
        // It stays that way until the user adds it again.
        assertNull(links().sound(GAME))
        added(import(picked("good.apk", apk())))
        assertNull(settle())
        assertNull(shown().single().note)
    }

    @Test
    fun aFailedUpdateLeavesTheOldVersion() {
        val old = old()
        val apk = picked("new.apk", apk(code = 2, name = "2.0"))
        added(import(apk))
        change(apk, apk(code = 3))

        assertEquals(GameNote.CHANGED, settle())
        assertEquals(listOf(old.copy(note = GameNote.CHANGED)), shown())
        assertEquals(listOf("$GAME-1.0.apk"), files())
        links().drop(GAME)
        links().sweep()
        assertEquals(listOf(old), shown())
        nothingIsLeft("$GAME-1.0.apk")
        assertEquals(emptyList<String>(), private.list()!!.toList())
    }

    @Test
    fun aDiskThatFillsUpIsSaidSoAndTriedAgain() {
        val apk = picked("game.apk", apk())
        val app = added(import(apk))
        freeBytes = GameImport.RESERVE

        assertEquals(GameNote.NO_ROOM, settle())
        assertEquals(listOf(app.copy(note = GameNote.NO_ROOM)), shown())
        nothingIsLeft()
        // The game still starts from the picked file.
        assertArrayEquals(own[apk], File(app.path).readBytes())
        freeBytes = Long.MAX_VALUE / 2
        assertNull(settle())
        assertEquals(listOf("$GAME-1.0.apk"), files())
    }

    @Test
    fun aCopyThatCannotBeMovedInIsKeptAndTriedAgain() {
        old()
        val apk = picked("new.apk", apk(code = 2, name = "2.0"))
        added(import(apk))
        var made = 0
        // The old version goes aside, the new one cannot take its place.
        rename = { from, to -> made++ != 1 && from.renameTo(to) }

        assertEquals(GameNote.NOT_SAVED, settle())
        assertTrue("$GAME-1.0.apk" in files())
        rename = File::renameTo
        // The copy is complete: it no longer needs the picked file.
        delete(apk)
        assertNull(settle())
        assertEquals(listOf("$GAME-2.0.apk"), files())
        assertEquals("2.0", shown().single().version)
    }

    // ---- The process ends -----------------------------------------------

    private class Killed : Error()

    /** Ends the process at each chunk, and before each rename, then starts the app again. */
    @Test
    fun aKilledAppFinishesTheCopyAtItsNextStart() {
        var points = 0
        while (true) {
            root.deleteRecursively()
            private.deleteRecursively()
            downloads.listFiles()!!.forEach { it.delete() }
            own.clear()
            root.mkdirs()
            old()
            picked("base.apk", apk(abis = emptyList(), splitRequired = true, code = 2, name = "2.0"))
            picked("abi.apk", split("config.armeabi_v7a", "armeabi-v7a", code = 2))
            val app = added(import(*own.keys.toTypedArray()))
            var left = points
            var dead = false
            val point = {
                if (dead || left-- == 0) {
                    dead = true
                    throw Killed()
                }
            }
            step = point
            rename = { from, to -> point(); from.renameTo(to) }
            try {
                assertNull(settle())
                break
            } catch (_: Killed) {
            }
            step = {}
            rename = File::renameTo

            // What the next start does.
            assertTrue(GameImport.clean(root))
            links().sweep()
            assertEquals("killed at $points", listOf(app.path to GameNote.COPYING), shown().map { it.path to it.note })
            assertNull("killed at $points", settle())
            assertEquals("killed at $points", UPDATED, files())
            assertEquals(listOf(app.path to null), shown().map { it.path to it.note })
            points++
        }
        assertTrue("$points points: chunks of two copies and two checks, and the renames", points >= 7)
        step = {}
        rename = File::renameTo
    }

    /** The swap is done, and the process ends before that is written down. */
    @Test
    fun aSwapThatWasNotWrittenDownIsRecognised() {
        val apk = picked("game.apk", apk())
        val app = added(import(apk))
        val record = File(private, "$GAME.json")
        var copied = ""
        rename = { from, to ->
            copied = record.readText()
            from.renameTo(to)
        }
        assertNull(settle())
        rename = File::renameTo
        record.writeText(copied)
        delete(apk)
        File(app.path).delete()

        assertNull(settle())
        assertEquals(listOf(app.path to null), shown().map { it.path to it.note })
        assertArrayEquals(apk(), File(app.path).readBytes())
    }

    @Test
    fun aGameDeletedDuringTheCopyIsGone() {
        added(import(picked("game.apk", apk())))
        step = { links().drop(GAME) }

        assertNull(settle())
        links().sweep()
        assertEquals(emptyList<ApkInfo>(), shown())
        nothingIsLeft()
        assertEquals(emptyList<String>(), private.list()!!.toList())
    }

    @Test
    fun leftoversOfAnImportThatWasNeverFinishedAreSwept() {
        val apk = picked("game.apk", apk())
        val source = GameLinks.Source(apk, null, apk.length(), apk.lastModified())
        links().draft(GAME, listOf(source))
        File(root, "${GameLinks.STAGING}/$GAME-1/base.apk").apply { parentFile!!.mkdirs() }.writeText("half")

        links().sweep()
        nothingIsLeft()
        assertEquals(emptyList<String>(), private.list()!!.toList())
    }

    @Test
    fun aGameTakenOutOfTheLibraryByHandLeavesNoLink() {
        added(import(picked("game.apk", apk())))
        settle()
        File(root, "$GAME-1.0.apk").delete()
        links().sweep()
        assertEquals(emptyList<ApkInfo>(), shown())
        assertEquals(emptyList<String>(), private.list()!!.toList())
    }

    /** Astro Party 2.0.3: the game resolves the path of its APK, and must get the same path back. */
    @Test
    fun noFolderAboveAGameIsALink() {
        val real = File(folder.root, "data/data/app/files").apply { mkdirs() }
        val named = File(folder.root, "data/user/0/app/files")
        File(folder.root, "data/user").mkdirs()
        Files.createSymbolicLink(File(folder.root, "data/user/0").toPath(), File(folder.root, "data/data").toPath())
        // As app 0.1.8 added it, with the copy still to be made.
        private = File(named, "linked")
        val old = added(import(picked("game.apk", apk())))
        assertEquals(File(named, "linked/$GAME-1.0.apk").path, old.path)

        private = GameLinks.folder(named)
        val path = File(real.canonicalFile, "linked/$GAME-1.0.apk").path
        assertEquals(path, shown().single().path)
        assertEquals(File(root, "$GAME-1.0.apk"), links().placed(path))
        assertNull(settle())
        assertEquals(path, shown().single().path)
        assertEquals(File(root, "$GAME-1.0.apk"), File(path).canonicalFile)
    }

    @Test
    fun namesOfAnOpenDescriptor() {
        val file = "/storage/emulated/0/Download/a.apk"
        for (open in listOf(file, "/mnt/user/0/emulated/0/Download/a.apk", "/data/media/0/Download/a.apk",
            "/mnt/pass_through/0/emulated/0/Download/a.apk", "/mnt/runtime/full/emulated/0/Download/a.apk")) {
            assertEquals(listOf(file), Library.plainPaths(open, null, null))
        }
        assertEquals(listOf("/storage/12AB-34CD/a.apk"), Library.plainPaths("/mnt/media_rw/12AB-34CD/a.apk", null, null))
        val provider = "com.android.externalstorage.documents"
        assertEquals(listOf("/storage/12AB-34CD/x/a.apk"), Library.plainPaths(null, provider, "12AB-34CD:x/a.apk"))
        assertEquals(listOf(file), Library.plainPaths(null, "com.android.providers.downloads.documents", "raw:$file"))
        assertEquals(emptyList<String>(), Library.plainPaths(null, "org.cloud", "primary:a.apk"))
    }

    // ---- Fixtures -------------------------------------------------------

    private val shelf = object : GameImport.Shelf {
        override fun inspect(path: String): ApkInfo? = ZipFile(path).use { zip ->
            val header = zip.getInputStream(zip.getEntry(ApkManifest.FILE)).use { ApkManifest.header(it.readBytes()) }
                ?: return null
            val size = ApkSplits.all(path).sumOf { File(it).length() }
            val code = header.versionCode?.toLong() ?: 0
            ApkInfo(
                path, "Game", header.packageName, header.versionName.orEmpty(), size, emptyList(), emptyList(), null,
                targetSdk = 19, versionCode = code,
            )
        }

        override fun installed(packageName: String): List<ApkInfo> = placed().filter { it.packageName == packageName }

        override fun expansionFolder(packageName: String) = File(root, "Android/obb/$packageName")

        override fun prepare(packageName: String) = Unit
    }

    private fun links() = GameLinks(private, root, freeBytes = { freeBytes }, rename = { a, b -> rename(a, b) }, step = { step() })

    private fun placed(): List<ApkInfo> = root.listFiles { file -> file.isFile }.orEmpty().mapNotNull { shelf.inspect(it.path) }

    private fun shown(): List<ApkInfo> = links().let { it.merge(it.all(), placed()) }

    /** Copies the one game that waits for it. */
    private fun settle(): GameNote? = links().let { it.settle(it.all().single(), shelf::installed) }

    private fun import(vararg picked: File): List<ImportResult> =
        GameImport(root, SDK, shelf, { freeBytes }, links = links()).run(picked.map(PickedFile::of)).also {
            assertFalse("staging is left", File(root, GameImport.STAGING).exists())
        }

    private fun added(result: List<ImportResult>): ApkInfo = (result.single() as ImportResult.Added).app

    /** Version 1.0, copied into the library the plain way. */
    private fun old(): ApkInfo {
        val file = File(folder.root, "old.apk").apply { writeBytes(apk()) }
        return added(GameImport(root, SDK, shelf, { freeBytes }).run(listOf(PickedFile.of(file))))
    }

    private fun picked(name: String, content: ByteArray): File = File(downloads, name).also {
        it.writeBytes(content)
        it.setLastModified(TIME)
        own[it] = content
    }

    private fun change(file: File, content: ByteArray) {
        file.writeBytes(content)
        file.setLastModified(TIME + 5000)
        own[file] = content
    }

    private fun delete(file: File) {
        assertTrue(file.delete())
        own[file] = null
    }

    private fun files(): List<String> =
        root.walk().filter { it.isFile }.map { it.relativeTo(root).path }.sorted().toList()

    /** The library holds [kept] and no folder of an import. */
    private fun nothingIsLeft(vararg kept: String) {
        assertEquals(kept.toList(), files())
        assertEquals(kept.toList(), root.list()!!.toList())
    }

    private fun apk(
        packageName: String = GAME,
        abis: List<String> = listOf("armeabi-v7a"),
        code: Int = 1,
        name: String? = "1.0",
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
            element("manifest", attributes, element("uses-sdk", mapOf("minSdkVersion" to 9)), element("application")),
        )
        val entries = listOf(ApkManifest.FILE to manifest, "assets/extra" to extra.toByteArray()) +
            abis.map { "lib/$it/libgame.so" to ByteArray(16) }
        return zip(*entries.toTypedArray())
    }

    private fun split(name: String, vararg abis: String, code: Int = 1) =
        apk(abis = abis.toList(), split = name, name = null, code = code)

    private fun zip(vararg entries: Pair<String, ByteArray>): ByteArray {
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip ->
            for ((name, content) in entries) {
                val entry = ZipEntry(name)
                entry.time = 0
                entry.method = ZipEntry.STORED
                entry.size = content.size.toLong()
                entry.crc = CRC32().apply { update(content) }.value
                zip.putNextEntry(entry)
                zip.write(content)
                zip.closeEntry()
            }
        }
        return out.toByteArray()
    }

    private companion object {
        const val SDK = 35
        const val GAME = "com.example.game"
        const val TIME = 1_600_000_000_000L
        val UPDATED = listOf("$GAME-2.0.apk", "$GAME-2.0.splits/config.armeabi_v7a.apk")
    }
}
