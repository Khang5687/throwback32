// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.util.zip.ZipFile
import kotlin.random.Random
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Expansion files a game has from the moment they are picked, while everything around the copy goes wrong. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ObbLinksPropertyTest {
    /**
     * Whatever the user, the game, the disk and the end of the process do, and
     * in whatever order, also between two chunks of a copy: the picked files
     * stay as the user left them, and the game finds a whole expansion file or
     * none. It finds the one picked last as long as that can be read, and once
     * it is copied also after that.
     */
    @Test
    fun theGameFindsAWholeExpansionFileOrNone() = forAll(cases = 1500) { random ->
        World(random).use { world ->
            repeat(random.nextInt(3, 25)) {
                world.event()
                world.look()
            }
            world.finish()
        }
    }

    private class Killed : Error()

    /** A file the user has, as he left it. */
    private class Own(val content: ByteArray, val time: Long, val readable: Boolean = true)

    /** What the game must find under one name. */
    private class Expected {
        /** In the expansion folder: a finished copy, or a file the game wrote. */
        var placed: ByteArray? = null

        /** The picked file, while it is not copied. */
        var linked: File? = null
        var picked: Own? = null
    }

    private class World(private val random: Random) : AutoCloseable {
        private val memory = File("/dev/shm").takeIf { it.isDirectory && it.canWrite() }
        private val folder = File.createTempFile("tb32-obb", "", memory).apply { delete(); mkdirs() }
        private val root = File(folder, "library").apply { mkdirs() }
        private val records = File(folder, "linked-obb")
        private val downloads = File(folder, "Download").apply { mkdirs() }
        private val obbFolder = File(root, "Android/obb/$GAME")

        private val own = HashMap<File, Own>()
        private val expected = NAMES.associateWith { Expected() }
        private var there = false
        private var clock = 1_600_000_000_000L
        private var version = 0
        private val log = ArrayList<String>()

        private var room = true
        private var moves = true
        private var left = Int.MAX_VALUE
        private var nested = false
        private var quiet = false

        private val shelf = object : GameImport.Shelf {
            override fun inspect(path: String): ApkInfo? = ZipFile(path).use { zip ->
                val header = ApkManifest.header(zip.getInputStream(zip.getEntry(ApkManifest.FILE)).readBytes()) ?: return null
                val code = header.versionCode?.toLong() ?: 0
                ApkInfo(path, "Game", header.packageName, header.versionName.orEmpty(), 0, emptyList(), emptyList(), null, versionCode = code)
            }

            override fun installed(packageName: String): List<ApkInfo> =
                root.listFiles { file -> file.isFile }.orEmpty().mapNotNull { inspect(it.path) }

            override fun expansionFolder(packageName: String) = File(root, "Android/obb/$packageName")

            override fun prepare(packageName: String) {
                expansionFolder(packageName).mkdirs()
            }
        }

        private fun free(): Long = if (room) Long.MAX_VALUE / 2 else 0

        private fun point() {
            if (left-- <= 0) throw Killed()
        }

        private fun links() = GameLinks(File(folder, "linked"), root, freeBytes = ::free)

        private fun obbs() = ObbLinks(records, root, ::free, ::move, ::between)

        private fun move(from: File, to: File): Boolean {
            point()
            if (!moves || !from.renameTo(to)) return false
            // In a process whose file calls are changed, the rename itself ends the link.
            if (random.nextBoolean()) File(records, "$GAME/${to.name}").delete()
            look(copied = to.name)
            point()
            return true
        }

        /** Between two chunks of a copy. */
        private fun between() {
            point()
            look()
            if (!nested && !quiet && random.nextInt(3) == 0) {
                nested = true
                event()
                look()
                nested = false
            }
        }

        fun event() {
            when (random.nextInt(if (nested) 8 else 12)) {
                0, 1 -> pick()
                2 -> own.keys.randomOrNull(random)?.let(::userDeletes)
                3 -> own.keys.randomOrNull(random)?.let(::userChanges)
                4 -> own.keys.randomOrNull(random)?.let(::userLocks)
                5 -> gameDeletes(NAMES.random(random))
                6 -> gameWrites(NAMES.random(random))
                7 -> if (random.nextInt(3) == 0) remove()
                8 -> restart()
                else -> settle()
            }
        }

        // ---- The user -------------------------------------------------------

        private fun write(file: File, content: ByteArray) {
            clock += 5000
            file.setReadable(true)
            file.writeBytes(content)
            file.setLastModified(clock)
            own[file] = Own(content, clock)
        }

        /** No two are of one length, which a name and a length would call the same file. */
        private fun content(): ByteArray = random.nextBytes(1000 + 7 * version++)

        /** One or both expansion files, with the game or alone. */
        private fun pick() {
            val files = NAMES.shuffled(random).take(random.nextInt(1, 3)).associateWith { name ->
                File(downloads, "${version++}").apply { mkdirs() }.let { File(it, name) }.also { write(it, content()) }
            }
            val apk = File(downloads, "game.apk")
            val withGame = !there || random.nextInt(3) == 0
            if (withGame) apk.writeBytes(APK)
            log += "pick ${files.keys} game=$withGame room=$room"
            val picked = (files.values + listOf(apk).filter { withGame }).shuffled(random).map(PickedFile::of)
            val result = GameImport(root, 35, shelf, ::free, links = links(), obbs = obbs()).run(picked).single()
            if (result is ImportResult.Refused) {
                assertFalse("$result", room)
                return
            }
            if (room) assertTrue("$result", result is ImportResult.Added || result is ImportResult.Expansions)
            assertFalse("something was copied first", File(root, GameImport.STAGING).exists())
            there = true
            for ((name, file) in files) {
                expected.getValue(name).linked = file
                expected.getValue(name).picked = own[file]
            }
        }

        private fun userDeletes(file: File) {
            log += "user deletes $file"
            file.delete()
            own.remove(file)
        }

        private fun userChanges(file: File) {
            log += "user changes $file"
            write(file, if (random.nextBoolean()) content() else random.nextBytes(own.getValue(file).content.size))
        }

        /** Takes the access to a file away, or gives it back. */
        private fun userLocks(file: File) {
            val old = own.getValue(file)
            log += "user locks $file: ${old.readable}"
            file.setReadable(!old.readable)
            // Root reads everything.
            own[file] = Own(old.content, old.time, file.canRead())
        }

        private fun remove() {
            log += "remove"
            links().drop(GAME)
            obbs().drop(GAME)
            root.listFiles { file -> file.isFile }?.forEach { it.delete() }
            links().sweep()
            there = false
            expected.values.forEach { it.linked = null }
        }

        // ---- The game, by the rules of linked_files.h -----------------------

        /** The picked file the record of [name] gives, or null. */
        private fun given(name: String): File? {
            val lines = File(records, "$GAME/$name").takeIf { it.isFile }?.readLines() ?: return null
            return File(lines[2]).takeIf {
                it.isFile && it.length() == lines[0].toLong() && it.lastModified() / 1000 == lines[1].toLong() / 1000 && it.canRead()
            }
        }

        private fun seen(name: String): ByteArray? = (given(name) ?: File(obbFolder, name).takeIf { it.isFile })?.readBytes()

        private fun gameDeletes(name: String) {
            log += "game deletes $name"
            // Also of a copy that moved in when the process ended before the record did.
            val sound = given(name) != null
            val placed = File(obbFolder, name)
            // Deleting a file it does not find fails, and changes nothing.
            if (!placed.delete() && !sound) return
            if (sound) File(records, "$GAME/$name").delete()
            expected.getValue(name).let {
                it.placed = null
                if (sound) it.linked = null
            }
        }

        private fun gameWrites(name: String) {
            log += "game writes $name"
            val content = content()
            obbFolder.mkdirs()
            File(obbFolder, name).writeBytes(content)
            File(records, "$GAME/$name").delete()
            expected.getValue(name).let {
                it.placed = content
                it.linked = null
            }
        }

        // ---- The app --------------------------------------------------------

        private fun settle() {
            val link = obbs().all().filter { it.note.retries }.randomOrNull(random) ?: return
            room = random.nextInt(5) != 0
            moves = random.nextInt(5) != 0
            left = if (random.nextInt(3) == 0) random.nextInt(8) else Int.MAX_VALUE
            log += "settle ${link.name} copied=${link.copied} room=$room moves=$moves left=$left"
            try {
                val note = obbs().settle(link)
                log += "settled: $note"
                left = Int.MAX_VALUE
            } catch (_: Killed) {
                log += "killed"
                nested = false
                left = Int.MAX_VALUE
                room = true
                restart()
            }
            room = true
            moves = true
        }

        private fun restart() {
            log += "restart"
            GameImport.clean(root)
            links().sweep()
            obbs().sweep()
        }

        /** With nothing in the way any more, every copy is made, and nothing else is left. */
        fun finish() {
            quiet = true
            restart()
            for (link in obbs().all()) {
                val problem = link.problem()
                if (link.note.retries) {
                    assertEquals("$link, $log", problem, obbs().settle(link))
                } else {
                    // Said to have changed; it may be gone since.
                    assertTrue("$link, $log", problem != null)
                }
                look()
            }
            obbs().sweep()
            assertFalse("$log", File(root, ObbLinks.STAGING).exists())
            for (link in obbs().all()) assertTrue("$log: $link", link.problem() != null)
        }

        // ---- The rule -------------------------------------------------------

        private fun sound(name: String): Boolean = expected.getValue(name).let { what ->
            // Every write of a file has a time of its own.
            own[what.linked]?.let { it.readable && it.time == what.picked?.time } == true
        }

        /** [copied]: the copy of this one was just moved into place. */
        fun look(copied: String? = null) {
            copied?.let { name -> expected.getValue(name).let { it.placed = it.picked!!.content; it.linked = null } }
            for ((file, kept) in own) {
                assertEquals("$log: $file", kept.time, file.lastModified())
                if (kept.readable) assertArrayEquals("$log: $file", kept.content, file.readBytes())
            }
            assertEquals("$log", own.keys, downloads.walk().filter { it.isFile && it.name != "game.apk" }.toSet())
            for ((name, what) in expected) {
                val want = if (sound(name)) what.picked!!.content else what.placed
                val found = seen(name)
                assertTrue("$log: $name: ${found?.size} bytes found, not ${want?.size}", want.contentEquals(found))
            }
        }

        override fun close() {
            folder.walk().forEach { it.setReadable(true) }
            folder.deleteRecursively()
        }
    }

    private companion object {
        const val GAME = "com.example.game"
        val NAMES = listOf("main.1.$GAME.obb", "patch.1.$GAME.obb")
        val APK = packed(
            listOf(
                Packed(
                    ApkManifest.FILE,
                    compiled(Tag("manifest", listOf(Attr("package", GAME), android("versionCode", 1), android("versionName", "1.0")), listOf(Tag("application")))),
                ),
                Packed("lib/armeabi-v7a/libgame.so", ByteArray(40)),
            ),
        )
    }
}
