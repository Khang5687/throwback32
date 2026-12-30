// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.concurrent.locks.Lock
import java.util.concurrent.locks.ReentrantLock
import java.util.zip.ZipFile
import kotlin.concurrent.withLock
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject

/** What the library says about a game whose copy is not in the library yet. */
enum class GameNote(
    /** The game cannot start. */
    val blocks: Boolean,
    /** Worth another try later. */
    val retries: Boolean,
) {
    COPYING(blocks = false, retries = true),
    NO_ROOM(blocks = false, retries = true),
    NOT_SAVED(blocks = false, retries = true),

    /** Also a card that was taken out, so it may come back. */
    GONE(blocks = true, retries = true),
    CHANGED(blocks = true, retries = false),
    DAMAGED(blocks = true, retries = false),
}

/**
 * Games added by reference: they start from the file the user picked while
 * that file is copied into the library behind them.
 *
 * Everything finds a game by the path of its APK, and its splits next to that
 * path (ApkSplits). So such a game gets a path of its own in the container's
 * private [folder], `<name>.apk`, which is a symbolic link: first to the
 * picked file, and to the library's copy once that is complete. Moving the
 * link is one rename, so a game that runs keeps a path that works; what it
 * has open or mapped stays the picked file. The game keeps this path for as
 * long as the library has the copy. (The shared storage itself has no links.)
 * No folder above it is a link ([folder]): the runtime hides the last link
 * from the game, not one on the way to it.
 *
 * `<package>.json` next to the link says what is still to be copied. It is
 * written before the copy starts and deleted after the link has moved, so an
 * import whose process ends is taken up again by the next [settle].
 *
 * The picked files are only ever read. A copy that cannot be finished leaves
 * its reason there, and nothing in the library.
 */
internal class GameLinks(
    private val folder: File,
    private val root: File,
    /** Held while files move inside the library; see [GameImport]. */
    private val moving: Lock = ReentrantLock(),
    private val freeBytes: () -> Long = { root.usableSpace },
    private val rename: (File, File) -> Boolean = File::renameTo,
    /** Called between chunks of a copy. */
    private val step: () -> Unit = {},
) {
    /** A picked file as it was when it was looked at. [split] is null for the base. */
    data class Source(val file: File, val split: String?, val size: Long, val time: Long) {
        fun problem(): GameNote? = when {
            // Unreadable: the card it is on is out, or the access was taken back.
            !file.isFile || !file.canRead() -> GameNote.GONE
            file.length() != size || file.lastModified() != time -> GameNote.CHANGED
            else -> null
        }
    }

    /** [copied]: the copy is complete and checked, and only has to be moved into place. */
    data class Link(
        val id: Long,
        val app: ApkInfo,
        val sources: List<Source>,
        val note: GameNote = GameNote.COPYING,
        val copied: Boolean = false,
    ) {
        val key: String get() = "${app.packageName}-$id"
        val size: Long get() = sources.sumOf { it.size }
        fun problem(): GameNote? = sources.firstNotNullOfOrNull { it.problem() }
    }

    /** [keep]: the copy itself is good, and the next try only has to move it. */
    private class Failed(val note: GameNote, val keep: Boolean = false) : Exception()

    /** The game was deleted or replaced while it was copied. */
    private class Stopped : Exception()

    // ---- What is linked -------------------------------------------------

    fun all(): List<Link> = folder.listFiles { file -> file.extension == "json" }.orEmpty().mapNotNull(::load)

    fun find(packageName: String): Link? = record(packageName).takeIf { it.isFile }?.let(::load)

    /** The game when it can be started from what was picked. */
    fun sound(packageName: String): ApkInfo? =
        find(packageName)?.takeIf { !it.note.blocks && (it.copied || it.problem() == null) }?.app

    /** Bytes the copies that are still to be made will take. */
    fun outstanding(): Long = all().filter { it.note.retries && it.note != GameNote.GONE }.sumOf { link ->
        (link.size - stage(link).walk().filter { it.isFile }.sumOf { it.length() }).coerceAtLeast(0)
    }

    /**
     * The library as it is shown, newest first and one entry per package:
     * [placed] is what the library folder holds, in that order, and [links]
     * was read before it, or a copy that is finished in between would be in
     * neither.
     */
    fun merge(links: List<Link>, placed: List<ApkInfo>): List<ApkInfo> {
        val inLibrary = placed.distinctBy { it.packageName }.associateBy { it.packageName }
        val linked = links.associateBy { it.app.packageName }
        val shown = ArrayList<Pair<Long, ApkInfo>>()
        for ((name, link) in linked) {
            val older = inLibrary[name]
            // An update that failed leaves the version that was there, and says so on it.
            val app = if (link.note.blocks && older != null) older.copy(path = shownPath(older.path)) else link.app
            shown += link.id to app.copy(note = link.note)
        }
        for ((name, app) in inLibrary) {
            if (name !in linked) {
                shown += File(app.path).lastModified() to app.copy(path = shownPath(app.path))
            }
        }
        return shown.sortedByDescending { it.first }.map { it.second }
    }

    /** The path a game in the library is started from: its link when it was added by one. */
    private fun shownPath(path: String): String {
        val link = File(folder, File(path).name)
        return if (target(link) == File(path)) link.path else path
    }

    /** The library's own file of a game shown at [path]; never a picked file. */
    fun placed(path: String): File = if (File(path).parentFile == folder) File(root, File(path).name) else File(path)

    // ---- Linking --------------------------------------------------------

    /**
     * Links to [sources] under a name of its own, for the platform to read the
     * game through; [add] or [discard] follows. Null when this storage has no
     * links.
     */
    fun draft(packageName: String, sources: List<Source>): File? {
        val draft = File(folder, DRAFT + packageName)
        val base = File(draft, "base.apk")
        return try {
            discard(base)
            point(base, sources) { it.file }
            base
        } catch (error: IOException) {
            ArmbatLog.w(TAG, "import: cannot link: $error")
            discard(base)
            null
        } catch (error: UnsupportedOperationException) {
            ArmbatLog.w(TAG, "import: cannot link: $error")
            null
        }
    }

    /** Removes the links of [draft]. */
    fun discard(draft: File) {
        unlink(draft)
        draft.parentFile?.delete()
    }

    /** Makes the game [info], read through [draft], one of the library, in place of an earlier link of it. */
    fun add(draft: File, info: ApkInfo, sources: List<Source>): ApkInfo {
        drop(info.packageName)
        val base = File(folder, GameImport.fileName(info.packageName, info.version))
        point(base, sources) { it.file }
        discard(draft)
        val app = info.copy(path = base.path, sizeBytes = sources.sumOf { it.size }, note = GameNote.COPYING)
        save(Link(System.currentTimeMillis(), app, sources))
        return app
    }

    /** Forgets that [packageName] was to be copied. A copy that runs stops and removes what it wrote. */
    fun drop(packageName: String) {
        val link = find(packageName)
        record(packageName).delete()
        if (link != null && !leadsIntoLibrary(File(link.app.path))) {
            unlink(File(link.app.path))
        }
    }

    /** Removes links to nothing and unfinished copies nobody waits for. Only while nothing is added. */
    fun sweep() {
        val links = all()
        val keys = links.mapTo(HashSet()) { it.key }
        val copies = File(root, STAGING)
        copies.listFiles()?.filter { it.name !in keys }?.forEach { it.deleteRecursively() }
        if (links.isEmpty()) {
            copies.delete()
        }
        if (!root.isDirectory) {
            return
        }
        val wanted = links.mapTo(HashSet()) { File(it.app.path) }
        for (file in folder.listFiles().orEmpty()) {
            if (file.name.startsWith(DRAFT)) {
                discard(File(file, "base.apk"))
            } else if (file.name.startsWith(".")) {
                file.delete()
            } else if (file.extension == "apk" && file !in wanted && !(leadsIntoLibrary(file) && file.isFile)) {
                unlink(file)
            }
        }
    }

    private fun leadsIntoLibrary(link: File): Boolean = target(link) == File(root, link.name)

    private fun target(link: File): File? = try {
        Files.readSymbolicLink(link.toPath()).toFile()
    } catch (_: IOException) {
        null
    } catch (_: UnsupportedOperationException) {
        null
    }

    /** Removes the links themselves, one by one: nothing here may walk into what a link leads to. */
    private fun unlink(base: File) {
        base.delete()
        val splits = ApkSplits.directory(base.path)
        splits.listFiles()?.forEach { it.delete() }
        splits.delete()
    }

    /** Points [base] and the split links next to it at what [to] answers, each in one step. */
    private fun point(base: File, sources: List<Source>, to: (Source) -> File) {
        for (source in sources.sortedBy { it.split == null }) {
            val link = part(base, source)
            link.parentFile?.mkdirs()
            val fresh = File(link.parentFile, ".${link.name}.new")
            fresh.delete()
            Files.createSymbolicLink(fresh.toPath(), to(source).toPath())
            Files.move(fresh.toPath(), link.toPath(), StandardCopyOption.ATOMIC_MOVE)
        }
    }

    /** Where [source] belongs when its game's base is [base]. */
    private fun part(base: File, source: Source): File =
        if (source.split == null) base else File(ApkSplits.directory(base.path), "${source.split}.apk")

    // ---- Copying --------------------------------------------------------

    /**
     * Copies the picked files of [link] into the library, checks the copy and
     * swaps it in; [installed] lists the versions it replaces. Answers why it
     * could not, or null when it is done or was dropped meanwhile.
     */
    fun settle(link: Link, installed: (String) -> List<ApkInfo>): GameNote? {
        val stage = stage(link)
        val base = File(stage, "base.apk")
        val times = ImportTimes()
        var keep = false
        try {
            // A swap that was cut off is taken back first, which puts the copy here again.
            if (link.copied && !moving.withLock { GameImport.clean(root, rename) }) {
                throw Failed(GameNote.NOT_SAVED, keep = true)
            }
            val target = File(root, File(link.app.path).name)
            val swapped = link.copied && !base.exists() && link.sources.all { part(target, it).length() == it.size }
            if (!swapped && !(link.copied && base.exists())) {
                times.measure(ImportTimes.Part.COPY) { copy(link, stage, base) }
                times.measure(ImportTimes.Part.CHECK) { check(link, base) }
                ifCurrent(link) { save(link.copy(note = GameNote.COPYING, copied = true)) }
            }
            moving.withLock {
                times.measure(ImportTimes.Part.RENAME) {
                    if (find(link.app.packageName)?.id != link.id) {
                        throw Stopped()
                    }
                    if (!swapped) {
                        val old = installed(link.app.packageName)
                        if (!GameImport.place(root, base, target, old.map { File(it.path) }, rename)) {
                            throw Failed(GameNote.NOT_SAVED, keep = true)
                        }
                        old.mapNotNull { it.iconPath }.filter { it != link.app.iconPath }.forEach { File(it).delete() }
                    }
                    point(File(link.app.path), link.sources) { part(target, it) }
                    record(link.app.packageName).delete()
                }
            }
            ArmbatLog.i(TAG, "import times: ${link.app.packageName} swapped in: $times, ${link.size} bytes")
            return null
        } catch (_: Stopped) {
            return null
        } catch (failed: Failed) {
            keep = failed.keep
            return failed(link, failed.note, keep)
        } catch (error: IOException) {
            ArmbatLog.e(TAG, "import: ${link.app.packageName} is not copied", error)
            return failed(link, GameNote.NOT_SAVED, copied = false)
        } finally {
            if (!keep) {
                stage.deleteRecursively()
                // Only when no other copy is in it.
                File(root, STAGING).delete()
            }
        }
    }

    private fun failed(link: Link, note: GameNote, copied: Boolean): GameNote {
        ArmbatLog.w(TAG, "import: ${link.app.packageName} is not copied: $note")
        try {
            ifCurrent(link) { save(link.copy(note = note, copied = copied)) }
        } catch (_: Stopped) {
        } catch (error: IOException) {
            // The record still says "copying", and the next try finds the same.
            ArmbatLog.e(TAG, "import: cannot write why", error)
        }
        return note
    }

    private fun copy(link: Link, stage: File, base: File) {
        link.problem()?.let { throw Failed(it) }
        if (freeBytes() - GameImport.RESERVE < link.size) {
            throw Failed(GameNote.NO_ROOM)
        }
        stage.deleteRecursively()
        val buffer = ByteArray(1 shl 20)
        for (source in link.sources) {
            val target = part(base, source)
            target.parentFile?.mkdirs()
            reading(source) { FileInputStream(source.file) }.use { input ->
                writing { target.outputStream() }.use { output ->
                    var copied = 0L
                    while (true) {
                        step()
                        ifCurrent(link) {}
                        val count = reading(source) { input.read(buffer) }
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
            // A file deleted meanwhile was still read to its end.
            if (source.problem() == GameNote.CHANGED) {
                throw Failed(GameNote.CHANGED)
            }
        }
    }

    private fun check(link: Link, base: File) {
        for (source in link.sources) {
            val damaged = FileInputStream(part(base, source)).use { input ->
                val zip = ZipIndex.open(Slice(input.channel, 0, source.size)) ?: throw Failed(GameNote.DAMAGED)
                zip.damaged {
                    step()
                    ifCurrent(link) {}
                }
            }
            if (damaged != null) {
                ArmbatLog.w(TAG, "import: ${source.file.name}: ${damaged.name} is damaged")
                throw Failed(GameNote.DAMAGED)
            }
        }
    }

    private inline fun <T> reading(source: Source, action: () -> T): T = try {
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

    private fun stage(link: Link): File = File(root, "$STAGING/${link.key}")

    private fun record(packageName: String): File = File(folder, "$packageName.json")

    /** Runs [action] unless the game was dropped or linked anew since [link] was read. */
    private inline fun ifCurrent(link: Link, action: () -> Unit) = synchronized(RECORDS) {
        if (find(link.app.packageName)?.id != link.id) {
            throw Stopped()
        }
        action()
    }

    private fun save(link: Link) {
        val app = link.app
        val text = JSONObject()
            .put("id", link.id)
            .put("note", link.note.name)
            .put("copied", link.copied)
            .put("path", app.path)
            .put("label", app.label)
            .put("package", app.packageName)
            .put("version", app.version)
            .put("arm32", JSONArray(app.arm32))
            .put("arm64", JSONArray(app.arm64))
            .putOpt("icon", app.iconPath)
            .putOpt("targetSdk", app.targetSdk)
            .put("versionCode", app.versionCode)
            .put(
                "sources",
                JSONArray(
                    link.sources.map {
                        JSONObject().put("file", it.file.path).putOpt("split", it.split)
                            .put("size", it.size).put("time", it.time)
                    },
                ),
            )
            .toString()
        synchronized(RECORDS) {
            folder.mkdirs()
            val fresh = File(folder, "${app.packageName}.new")
            fresh.outputStream().use {
                it.write(text.toByteArray())
                it.fd.sync()
            }
            Files.move(fresh.toPath(), record(app.packageName).toPath(), StandardCopyOption.ATOMIC_MOVE)
        }
    }

    private fun load(file: File): Link? = try {
        val json = JSONObject(file.readText())
        val sources = json.getJSONArray("sources").let { list ->
            (0 until list.length()).map { index ->
                val item = list.getJSONObject(index)
                Source(
                    File(item.getString("file")),
                    if (item.has("split")) item.getString("split") else null,
                    item.getLong("size"),
                    item.getLong("time"),
                )
            }
        }
        val note = GameNote.entries.first { it.name == json.getString("note") }
        val app = ApkInfo(
            // By name: up to app 0.1.8 the folder was written as the platform names it.
            path = File(folder, File(json.getString("path")).name).path,
            label = json.getString("label"),
            packageName = json.getString("package"),
            version = json.getString("version"),
            sizeBytes = sources.sumOf { it.size },
            arm32 = strings(json.getJSONArray("arm32")),
            arm64 = strings(json.getJSONArray("arm64")),
            iconPath = if (json.has("icon")) json.getString("icon") else null,
            note = note,
            targetSdk = if (json.has("targetSdk")) json.getInt("targetSdk") else null,
            // Up to app 0.1.8 a record did not say it.
            versionCode = json.optLong("versionCode").takeIf { it != 0L } ?: versionCode(json.getString("path")),
        )
        Link(json.getLong("id"), app, sources, note, json.getBoolean("copied"))
    } catch (_: IOException) {
        // Finished or dropped since the folder was listed.
        null
    } catch (error: JSONException) {
        ArmbatLog.w(TAG, "import: cannot read $file: $error")
        null
    } catch (error: NoSuchElementException) {
        ArmbatLog.w(TAG, "import: cannot read $file: $error")
        null
    }

    /** 0 when the archive cannot be read now. */
    private fun versionCode(apk: String): Long = runCatching {
        ZipFile(apk).use { zip ->
            zip.getInputStream(zip.getEntry(ApkManifest.FILE)).use { ApkManifest.header(it.readBytes()) }
        }?.versionCode?.toLong()
    }.getOrNull() ?: 0

    private fun strings(list: JSONArray): List<String> = (0 until list.length()).map(list::getString)

    companion object {
        private const val TAG = "Armbat"

        /** Inside the library: copies on their way in, one folder per game. */
        const val STAGING = ".incoming-copy"

        private const val DRAFT = "draft-"

        /**
         * The folder for the links in the app's [files]. Android names those
         * /data/user/0/<app>/files, and /data/user/0 is a link to /data/data.
         * An Apportable game (Astro Party) resolves every path before it looks
         * whether it leads into its own APK, so it did not find itself under
         * the first name.
         */
        fun folder(files: File): File = File(files.canonicalFile, "linked")

        /** Held while a record is replaced, or trusted to be the current one. */
        private val RECORDS = Any()
    }
}
