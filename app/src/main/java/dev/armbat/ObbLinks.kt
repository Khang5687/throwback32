// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.concurrent.atomic.AtomicLong

/**
 * Expansion files (.obb) added by reference: a game has them at once, and
 * they are copied into its expansion folder behind it.
 *
 * [GameLinks] does this for APKs with symbolic links and paths of its own. A
 * game puts the path of an expansion file together itself, though, and that
 * folder is on the shared storage, which has no links. So a linked file is a
 * record here, `<package>/<name>`, and [LinkedFiles] makes the game's file
 * calls answer for it. The record's first three lines (size, time, path) are
 * what those calls read; runtime/include/armbat/linked_files.h has the rules.
 *
 * The picked file is only ever read. The copy takes its place by a rename,
 * and then the record goes: the game finds one or the other at any moment. A
 * record the game took away (it deleted or replaced the file) ends the copy.
 */
internal class ObbLinks(
    private val records: File,
    private val root: File,
    private val freeBytes: () -> Long = { root.usableSpace },
    private val rename: (File, File) -> Boolean = File::renameTo,
    /** Called between chunks of a copy. */
    private val step: () -> Unit = {},
) {
    /** [copied]: the copy is complete, and in place or only to be moved there. */
    data class Link(
        val packageName: String,
        val name: String,
        val source: GameLinks.Source,
        val id: Long,
        val note: GameNote = GameNote.COPYING,
        val copied: Boolean = false,
    ) {
        val key: String get() = "$packageName-$name-$id"

        /** Why the game does not have the file now, or null. */
        fun problem(): GameNote? = if (copied) null else source.problem()
    }

    private class Failed(val note: GameNote) : Exception()

    /** The game was deleted, or it deleted or replaced the file. */
    private class Stopped : Exception()

    // ---- What is linked -------------------------------------------------

    fun all(): List<Link> = records.list().orEmpty().flatMap(::of)

    fun of(packageName: String): List<Link> =
        File(records, packageName).listFiles { file -> !file.name.startsWith(".") }.orEmpty().sorted().mapNotNull(::load)

    /** Whether the game has this file by a link. */
    fun has(packageName: String, name: String, size: Long): Boolean =
        load(record(packageName, name))?.let { it.source.size == size && it.problem() == null } == true

    /** What to say about the game's expansion files: the worst of it. */
    fun note(packageName: String): GameNote? = of(packageName).map { it.note }.maxByOrNull { if (it.blocks) 2 else if (it == GameNote.COPYING) 0 else 1 }

    /** Bytes the copies that are still to be made will take. */
    fun outstanding(): Long = all().filter { it.note.retries && it.note != GameNote.GONE && !it.copied }
        .sumOf { (it.source.size - staged(it).length()).coerceAtLeast(0) }

    // ---- Linking --------------------------------------------------------

    /** Gives the game [sources] by name, in place of earlier links with these names; all of them, or none. */
    fun add(packageName: String, sources: Map<String, GameLinks.Source>) {
        try {
            for ((name, source) in sources) {
                save(Link(packageName, name, source, NEXT.updateAndGet { maxOf(it + 1, System.currentTimeMillis()) }))
            }
        } catch (error: IOException) {
            sources.keys.forEach { drop(packageName, it) }
            throw error
        }
    }

    /** Ends the links of the game, or the one of its file [name]. A copy that runs stops. */
    fun drop(packageName: String, name: String? = null): Unit = synchronized(RECORDS) {
        val folder = File(records, packageName)
        if (name != null) File(folder, name).delete() else folder.listFiles()?.forEach { it.delete() }
        folder.delete()
    }

    /** Removes copies nobody waits for. Only while nothing is added. */
    fun sweep() {
        val wanted = all().mapTo(HashSet()) { it.id.toString() }
        val copies = File(root, STAGING)
        copies.listFiles()?.filter { it.name !in wanted }?.forEach { it.delete() }
        copies.delete()
        for (folder in records.listFiles().orEmpty()) {
            folder.listFiles { file -> file.name.startsWith(".") }?.forEach { it.delete() }
            folder.delete()
        }
    }

    // ---- Copying --------------------------------------------------------

    /**
     * Copies the picked file of [link] and puts the copy into the game's
     * expansion folder. Answers why it could not, or null when it is done or
     * is not wanted any more.
     */
    fun settle(link: Link): GameNote? {
        val staged = staged(link)
        val target = File(root, "$FOLDER/${link.packageName}/${link.name}")
        val times = ImportTimes()
        var whole = link.copied
        try {
            if (!whole) {
                times.measure(ImportTimes.Part.COPY) { copy(link, staged) }
                ifCurrent(link) { save(link.copy(note = GameNote.COPYING, copied = true)) }
                whole = true
            }
            ifCurrent(link) {
                // Not there when the process ended between the rename and the record's end.
                if (staged.exists()) {
                    target.parentFile?.mkdirs()
                    if (!times.measure(ImportTimes.Part.RENAME) { rename(staged, target) }) {
                        throw Failed(GameNote.NOT_SAVED)
                    }
                }
                drop(link.packageName, link.name)
            }
            ArmbatLog.i(TAG, "import times: ${link.name} copied: $times, ${link.source.size} bytes")
            whole = false
            return null
        } catch (_: Stopped) {
            whole = false
            return null
        } catch (failed: Failed) {
            return failed(link, failed.note, whole)
        } catch (error: IOException) {
            ArmbatLog.e(TAG, "import: ${link.name} is not copied", error)
            return failed(link, GameNote.NOT_SAVED, whole)
        } finally {
            if (!whole) {
                staged.delete()
                // Only when no other copy is in it.
                staged.parentFile?.delete()
            }
        }
    }

    private fun failed(link: Link, note: GameNote, copied: Boolean): GameNote {
        ArmbatLog.w(TAG, "import: ${link.name} is not copied: $note")
        try {
            ifCurrent(link) { save(link.copy(note = note, copied = copied)) }
        } catch (_: Stopped) {
        } catch (error: IOException) {
            // The record still says "copying", and the next try finds the same.
            ArmbatLog.e(TAG, "import: cannot write why", error)
        }
        return note
    }

    private fun copy(link: Link, staged: File) {
        val source = link.source
        source.problem()?.let { throw Failed(it) }
        if (freeBytes() - GameImport.RESERVE < source.size) {
            throw Failed(GameNote.NO_ROOM)
        }
        staged.parentFile?.mkdirs()
        val buffer = ByteArray(1 shl 20)
        reading(source) { FileInputStream(source.file) }.use { input ->
            writing { staged.outputStream() }.use { output ->
                var copied = 0L
                while (true) {
                    step()
                    ifCurrent(link) {}
                    val count = reading(source) { input.read(buffer) }
                    // Each time, as it may be changed and then deleted. One that
                    // is only deleted can still be read to its end.
                    if (source.problem() == GameNote.CHANGED) {
                        throw Failed(GameNote.CHANGED)
                    }
                    if (count < 0) {
                        break
                    }
                    writing { output.write(buffer, 0, count) }
                    copied += count
                }
                if (copied != source.size) {
                    throw Failed(source.problem() ?: GameNote.CHANGED)
                }
                // Only a copy that is on the disk may take the place of the picked file.
                writing { output.fd.sync() }
            }
        }
    }

    private inline fun <T> reading(source: GameLinks.Source, action: () -> T): T = try {
        action()
    } catch (error: IOException) {
        ArmbatLog.e(TAG, "import: cannot read ${source.file}", error)
        throw Failed(source.problem() ?: GameNote.DAMAGED)
    }

    private inline fun <T> writing(action: () -> T): T = try {
        action()
    } catch (error: IOException) {
        ArmbatLog.e(TAG, "import: writing failed", error)
        throw Failed(if (freeBytes() < GameImport.RESERVE) GameNote.NO_ROOM else GameNote.NOT_SAVED)
    }

    // ---- The record -----------------------------------------------------

    private fun staged(link: Link): File = File(root, "$STAGING/${link.id}")

    private fun record(packageName: String, name: String): File = File(records, "$packageName/$name")

    /** Runs [action] unless the link ended or was replaced since [link] was read. */
    private inline fun ifCurrent(link: Link, action: () -> Unit) = synchronized(RECORDS) {
        if (load(record(link.packageName, link.name))?.id != link.id) {
            throw Stopped()
        }
        action()
    }

    private fun save(link: Link) {
        val source = link.source
        val text = listOf(source.size, source.time, source.file.path, link.id, link.note, link.copied)
            .joinToString("\n", postfix = "\n")
        val record = record(link.packageName, link.name)
        synchronized(RECORDS) {
            record.parentFile?.mkdirs()
            val fresh = File(record.parentFile, ".${record.name}")
            fresh.outputStream().use {
                it.write(text.toByteArray())
                it.fd.sync()
            }
            Files.move(fresh.toPath(), record.toPath(), StandardCopyOption.ATOMIC_MOVE)
        }
    }

    private fun load(record: File): Link? = try {
        val lines = record.readLines()
        Link(
            record.parentFile!!.name,
            record.name,
            GameLinks.Source(File(lines[2]), null, lines[0].toLong(), lines[1].toLong()),
            lines[3].toLong(),
            GameNote.valueOf(lines[4]),
            lines[5].toBoolean(),
        )
    } catch (_: IOException) {
        // Ended since the folder was listed.
        null
    } catch (error: IndexOutOfBoundsException) {
        ArmbatLog.w(TAG, "import: cannot read $record: $error")
        null
    } catch (error: IllegalArgumentException) {
        ArmbatLog.w(TAG, "import: cannot read $record: $error")
        null
    }

    companion object {
        private const val TAG = "Armbat"

        /** Inside the library: every game's expansion folder ([GuestStorage.obbDir]). */
        const val FOLDER = "Android/obb"

        /** Inside the library: copies on their way in, named by their link's id. */
        const val STAGING = ".incoming-obb"

        /** Held while a record is replaced, or trusted to be the current one. */
        private val RECORDS = Any()

        private val NEXT = AtomicLong()

        /** Whether a record can hold it: a plain name, with room for the dot of a record on its way in. */
        fun fits(name: String, source: GameLinks.Source): Boolean =
            '/' !in name && !name.startsWith(".") && name.toByteArray().size < 255 &&
                '\n' !in name && '\n' !in source.file.path && '\r' !in source.file.path && source.file.isAbsolute
    }
}
