// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import dev.armbat.ImportTimes.Part
import java.io.Closeable
import java.io.DataInputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject

/** What an import did with one game, or with the files that were picked. */
sealed interface ImportResult {
    /** [replaced] is true when a same-version archive was swapped out. */
    data class Added(val app: ApkInfo, val replaced: Boolean = false) : ImportResult
    data class Duplicate(val app: ApkInfo) : ImportResult

    /** Expansion files are in place for a game; [app] is null while the game itself is not in the library. */
    data class Expansions(val packageName: String, val app: ApkInfo?) : ImportResult

    /** Nothing was added; [name] is the file it is about. */
    data class Refused(val name: String, val problem: ImportProblem) : ImportResult
}

/** Why an import was refused. */
sealed interface ImportProblem {
    data object Unreadable : ImportProblem
    data object Encrypted : ImportProblem

    /** Split APKs without their base, or a base without the splits it needs. */
    data object Incomplete : ImportProblem

    /** An expansion file whose name does not say which game it belongs to. */
    data object UnnamedExpansion : ImportProblem
    data object Only64Bit : ImportProblem
    data class OtherProcessor(val abis: List<String>) : ImportProblem
    data class NewerAndroid(val sdk: Int) : ImportProblem
    data class NoRoom(val needed: Long, val free: Long) : ImportProblem
    data object NotSaved : ImportProblem

    /** Root mode: Android refused the game; [reason] is what its installer said. */
    data class NotInstalled(val reason: String) : ImportProblem
}

/** A file handed to an import; [open] is called once. */
internal class PickedFile(val name: String, val open: () -> Opened) {
    /**
     * [data] is the file when it can be read at any position, and null for a
     * provider that only streams (a cloud drive); [size] is -1 when unknown.
     * [file] is set when the container can open the same file by its path.
     */
    class Opened(val data: Slice?, val size: Long, val stream: InputStream, val file: File? = null) : Closeable {
        override fun close() = stream.close()
    }

    companion object {
        fun of(file: File) = PickedFile(file.name) {
            val stream = FileInputStream(file)
            Opened(Slice(stream.channel, 0, file.length()), file.length(), stream, file)
        }
    }
}

/**
 * One import: from picked files, in whatever shape a game comes, to the
 * library.
 *
 * It takes plain APKs, a base with its splits, and archives that hold either:
 * `.apks` (bundletool and SAI), `.xapk`, `.apkm`, or a plain zip, each with or
 * without expansion files. What an archive is follows from its content, not
 * from its extension. Loose `.obb` files go to the game their name says. What
 * an archive has in `Android/data/<package>` of a game it brings goes to that
 * game's external folder, where nothing that is there already is touched.
 *
 * Everything is written to a hidden folder inside the library first, and moved
 * into place by renames once it is complete, so a full disk, a damaged archive
 * or a cancel leaves the library as it was. Each rename is written down before
 * it is made, so an import that dies between two of them is taken back by the
 * next [clean]. An archive's own paths are never
 * trusted: APKs are stored under their package and split names, the other
 * files below the game's own folders, and both are checked.
 *
 * With [links], a game that is nothing but plain APK files is not copied here:
 * it is added by reference, and [GameLinks.settle] makes the copy later. With
 * [obbs] the same goes for loose expansion files, of any game that is there.
 */
internal class GameImport(
    private val root: File,
    private val sdk: Int,
    private val shelf: Shelf,
    /** Room on the storage [root] is on. */
    private val freeBytes: () -> Long = { root.usableSpace },
    /** Called between chunks; throws to cancel. */
    private val check: () -> Unit = {},
    /** Bytes written, and bytes to write or -1 when not known. */
    private val progress: (Long, Long) -> Unit = { _, _ -> },
    private val rename: (File, File) -> Boolean = File::renameTo,
    private val links: GameLinks? = null,
    private val obbs: ObbLinks? = null,
) {
    /** The library the import adds to. */
    interface Shelf {
        fun inspect(path: String): ApkInfo?
        fun installed(packageName: String): List<ApkInfo>

        /** Where the game looks for its expansion files. */
        fun expansionFolder(packageName: String): File

        /** The game's external folder, or null where an import brings nothing for it. */
        fun dataFolder(packageName: String): File? = null

        /** Creates the game's data folders. */
        fun prepare(packageName: String)
    }

    private class Refusal(val problem: ImportProblem) : Exception()

    private class Apk(
        val path: String,
        val size: Long,
        val header: ApkManifest.Header,
        val abis: Set<String>,
        /** Set when the APK had to be unpacked to be read. */
        val staged: File?,
        /** Set when the APK is a file of its own that was picked. */
        val picked: GameLinks.Source?,
        val open: () -> InputStream,
    )

    private class Expansion(
        val packageName: String?,
        val path: String,
        val size: Long,
        val packed: Boolean,
        /** Set when it is a file of its own that was picked. */
        val picked: GameLinks.Source?,
        val open: () -> InputStream,
    )

    /** One installable set: a base and the splits that go with it. */
    private class ApkSet(val base: Apk, val splits: List<Apk>) {
        val abis: Set<String> = (splits + base).flatMapTo(LinkedHashSet()) { it.abis }
        val splitNames: Set<String> = splits.mapTo(HashSet()) { it.header.split.orEmpty() }
    }

    private val staging = File(root, STAGING)
    private val journal = File(staging, JOURNAL)
    private val opened = ArrayList<Closeable>()
    private val apks = ArrayList<Apk>()
    private val expansions = ArrayList<Expansion>()

    /** What goes to a game's external folder. */
    private val data = ArrayList<Expansion>()
    private var written = 0L
    private var planned = 0L
    private var unpacked = 0
    private val times = ImportTimes()

    /**
     * Imports [files]. Files of one game (base, splits, obb) belong together
     * in any order; several games at once are several results. One unreadable
     * file refuses them all, since it may be the part a game needs.
     *
     * [replaceChanged] also replaces a same-version archive whose bytes
     * differ: a rebuilt test APK keeps its version, and keeping the old file
     * ran the old build.
     */
    fun run(files: List<PickedFile>, replaceChanged: Boolean = false): List<ImportResult> {
        val results = times.measure(Part.LOOK) { import(files, replaceChanged) }
        ArmbatLog.i(TAG, "import times: ${files.firstOrNull()?.name}: $times, $written bytes written")
        return results
    }

    private fun import(files: List<PickedFile>, replaceChanged: Boolean): List<ImportResult> {
        var name = files.firstOrNull()?.name.orEmpty()
        try {
            if (!clean(root, rename) || !staging.mkdirs()) {
                return listOf(ImportResult.Refused(name, ImportProblem.NotSaved))
            }
            for (file in files) {
                name = file.name
                collect(file)
            }
            val games = apks.mapTo(LinkedHashSet()) { it.header.packageName }
            if (games.size != 1 && expansions.any { it.packageName == null }) {
                throw Refusal(ImportProblem.UnnamedExpansion)
            }
            expansions.mapNotNullTo(games) { it.packageName }
            return games.map { game ->
                name = apks.firstOrNull { it.header.packageName == game }?.path?.substringAfterLast('/') ?: game
                try {
                    links?.takeIf { !replaceChanged }?.let { link(game, it) } ?: add(game, replaceChanged)
                } catch (refusal: Refusal) {
                    ImportResult.Refused(name, refusal.problem)
                } catch (error: IOException) {
                    ArmbatLog.e(TAG, "import: $name", error)
                    ImportResult.Refused(name, ImportProblem.Unreadable)
                }
            }
        } catch (refusal: Refusal) {
            return listOf(ImportResult.Refused(name, refusal.problem))
        } catch (error: IOException) {
            ArmbatLog.e(TAG, "import: $name", error)
            return listOf(ImportResult.Refused(name, ImportProblem.Unreadable))
        } finally {
            opened.forEach { runCatching { it.close() } }
            clean(root, rename)
        }
    }

    // ---- What was picked ------------------------------------------------

    private fun collect(file: PickedFile) {
        val source = file.open().also(opened::add)
        // Its time is taken before it is read: a file that changes from here on is seen to have changed.
        val time = source.file?.lastModified() ?: 0
        val data = source.data ?: spool(source)
        if (file.name.endsWith(".obb", true)) {
            val known = OBB_NAME.matchEntire(file.name)
            // A browser's second download is "main.1.com.x (1).obb"; the game
            // asks for the name without the number.
            val path = known?.let { it.groupValues[1] + ".obb" } ?: file.name
            val picked = source.file?.let { GameLinks.Source(it, null, data.size, time) }
            expansions += expansion(gameOf(file.name), path, data.size, packed = false, picked) { data.stream() }
            return
        }
        val zip = ZipIndex.open(data)
        if (zip == null) {
            // An older .apkm is a container only APKMirror's own installer opens.
            val encrypted = file.name.endsWith(".apkm", true)
            throw Refusal(if (encrypted) ImportProblem.Encrypted else ImportProblem.Unreadable)
        }
        if (zip.find(ApkManifest.FILE) != null) {
            val picked = source.file?.let { GameLinks.Source(it, null, data.size, time) }
            apks += apk(file.name, data, null, picked) { data.stream() }
        } else {
            collect(zip, file.name)
        }
    }

    /** The APKs and expansion files inside an archive. */
    private fun collect(zip: ZipIndex, name: String) {
        val install = xapkExpansions(zip)
        val inside = ArrayList<Apk>()
        val found = ArrayList<Expansion>()
        val external = ArrayList<Expansion>()
        for (entry in zip.entries) {
            val path = entry.name.replace('\\', '/')
            val segments = path.split('/')
            val file = segments.last()
            if (".." in segments) {
                ArmbatLog.w(TAG, "import: $name names a path outside itself: ${entry.name}")
                throw Refusal(ImportProblem.Unreadable)
            }
            // A folder, or the shadow files a Mac adds to a zip.
            if (file.isEmpty() || file.startsWith("._") || "__MACOSX" in segments) {
                continue
            }
            val target = expansionTarget(install[path] ?: path)
            val place = if (target == null) dataTarget(install[path] ?: path) else null
            if (target == null && place == null && !file.endsWith(".apk", true)) {
                continue
            }
            if (entry.encrypted) {
                throw Refusal(ImportProblem.Encrypted)
            }
            if (target != null) {
                found += expansion(target.first, target.second, entry.size, packed = true) { zip.open(entry) }
                continue
            }
            if (place != null) {
                if (place.second.substringBefore('/') !in GuestStorage.EARLIER_FOLDERS) {
                    external += expansion(place.first, place.second, entry.size, packed = true) { zip.open(entry) }
                }
                continue
            }
            val stored = zip.stored(entry)
            inside += if (stored != null) {
                apk(path, stored, null) { zip.open(entry) }
            } else {
                val staged = unpackedFile()
                plan(listOf(entry.size))
                write(zip.open(entry), staged, Part.UNPACK)
                val stream = FileInputStream(staged).also(opened::add)
                apk(path, Slice(stream.channel, 0, staged.length()), staged) { FileInputStream(staged) }
            }
        }
        if (inside.isEmpty() && found.isEmpty()) {
            ArmbatLog.w(TAG, "import: $name holds no APK and no expansion file")
            throw Refusal(ImportProblem.Unreadable)
        }
        apks += inside
        // An archive may only bring files for the games it brings.
        val games = inside.mapTo(HashSet()) { it.header.packageName }
        expansions += found.filter { games.isEmpty() || it.packageName == null || it.packageName in games }
        data += external.filter { it.packageName in games }
    }

    /** Where an .xapk's manifest.json wants its expansion files, by entry name. */
    private fun xapkExpansions(zip: ZipIndex): Map<String, String> {
        val entry = zip.find("manifest.json") ?: return emptyMap()
        return runCatching {
            val list = JSONObject(String(zip.readBytes(entry, MAX_JSON))).getJSONArray("expansions")
            (0 until list.length()).associate { index ->
                val item = list.getJSONObject(index)
                item.getString("file") to item.getString("install_path")
            }
        }.getOrDefault(emptyMap())
    }

    /**
     * The game and the path inside its obb folder an archive's file belongs
     * at, or null when it is no expansion file: anything below
     * `Android/obb/<package>/` at any depth, or any other `.obb`, which goes
     * by its name.
     */
    private fun expansionTarget(path: String): Pair<String?, String>? {
        below("obb", path)?.let { return it }
        val file = path.substringAfterLast('/')
        return if (file.endsWith(".obb", true)) gameOf(file) to file else null
    }

    /** The same for the game's external folder: anything below `Android/data/<package>/`. */
    private fun dataTarget(path: String): Pair<String, String>? = below("data", path)

    /** The package and the rest of [path] when it goes below `Android/<kind>/<package>/`, at any depth. */
    private fun below(kind: String, path: String): Pair<String, String>? {
        val segments = path.split('/')
        for (index in 1 until segments.size - 2) {
            if (segments[index].equals(kind, true) && segments[index - 1].equals("Android", true) &&
                isPackage(segments[index + 1])
            ) {
                return segments[index + 1] to segments.drop(index + 2).joinToString("/")
            }
        }
        return null
    }

    /** The game an expansion file's name says, or null when it says none: "main.3.data.obb" is as unnamed as "data.obb". */
    private fun gameOf(file: String): String? =
        OBB_NAME.matchEntire(file)?.groupValues?.get(2)?.takeIf(::isPackage)

    private fun expansion(
        packageName: String?,
        path: String,
        size: Long,
        packed: Boolean,
        picked: GameLinks.Source? = null,
        open: () -> InputStream,
    ): Expansion {
        val safe = path.split('/').none { it.isEmpty() || it == "." || it == ".." || '\u0000' in it }
        if (!safe || (packageName != null && !isPackage(packageName))) {
            ArmbatLog.w(TAG, "import: refused the expansion path $packageName: $path")
            throw Refusal(ImportProblem.Unreadable)
        }
        return Expansion(packageName, path, size, packed, picked, open)
    }

    private fun apk(
        path: String,
        data: Slice,
        staged: File?,
        picked: GameLinks.Source? = null,
        open: () -> InputStream,
    ): Apk {
        val zip = ZipIndex.open(data)
        val header = zip?.find(ApkManifest.FILE)?.let { ApkManifest.header(zip.readBytes(it, MAX_MANIFEST)) }
        // Both names become file names.
        if (header == null || !isPackage(header.packageName) ||
            (header.split != null && !SPLIT.matches(header.split))
        ) {
            ArmbatLog.w(TAG, "import: $path is not a readable APK")
            throw Refusal(ImportProblem.Unreadable)
        }
        val abis = LinkedHashSet<String>()
        for (entry in zip.entries) {
            val slash = entry.name.indexOf('/', 4)
            if (slash > 0 && entry.name.startsWith("lib/") && entry.name.endsWith(".so")) {
                abis += entry.name.substring(4, slash)
            }
        }
        return Apk(path, data.size, header, abis, staged, picked?.copy(split = header.split), open)
    }

    // ---- What fits this phone -------------------------------------------

    /**
     * The set to install out of everything given for one game. An archive may
     * hold more than one: a bundletool .apks has the splits next to ready-made
     * "standalone" APKs, and a zip may hold an ARM and an ARM64 build. A set
     * that runs beats one that does not, then the newer version.
     */
    private fun choose(candidates: List<Apk>): ApkSet {
        val splits = candidates.filter { it.header.split != null && !it.inFolder("instant") }
        return candidates.filter { it.header.split == null }
            .map { base ->
                val own = if (base.inFolder("standalones")) {
                    emptyList()
                } else {
                    // The platform takes a split only with a base of its
                    // version. A bundle made for several Android versions
                    // repeats a split as "<name>_2.apk"; the plain name is
                    // the oldest's, which every version runs.
                    splits.filter { it.header.versionCode == base.header.versionCode }
                        .groupBy { it.header.split }
                        .map { (_, same) -> same.minWith(SHORTEST) }
                }
                ApkSet(base, own)
            }
            .minWithOrNull(
                compareBy<ApkSet> { problem(it) != null }
                    .thenBy { it.base.inFolder("standalones") || it.base.inFolder("instant") }
                    .thenByDescending { it.base.header.versionCode ?: 0 }
                    .thenBy(SHORTEST) { it.base },
            )
            ?: throw Refusal(ImportProblem.Incomplete)
    }

    private fun Apk.inFolder(name: String): Boolean = name in path.split('/').dropLast(1)

    /** Why [set] cannot run here, or null when it can. */
    private fun problem(set: ApkSet): ImportProblem? {
        val header = set.base.header
        return when {
            header.minSdk != null && header.minSdk > sdk -> ImportProblem.NewerAndroid(header.minSdk)
            // It runs, or is Java only, unless the base says that something is missing.
            set.abis.isEmpty() || set.abis.any { it in ARM32 } ->
                if (header.splitsRequired && set.splits.all(::foreign)) ImportProblem.Incomplete else null
            "arm64-v8a" in set.abis -> ImportProblem.Only64Bit
            else -> ImportProblem.OtherProcessor(set.abis.toList())
        }
    }

    private fun foreign(split: Apk): Boolean = FOREIGN_SPLIT.containsMatchIn(split.header.split.orEmpty())

    /** The set of [candidates] to install, or a refusal that says why none runs here. */
    private fun fitting(candidates: List<Apk>): ApkSet {
        val chosen = choose(candidates)
        problem(chosen)?.let { throw Refusal(it) }
        return ApkSet(chosen.base, chosen.splits.filterNot(::foreign))
    }

    // ---- By reference ---------------------------------------------------

    /** The picked expansion files [game] does not have yet. */
    private fun wanted(game: String): List<Expansion> {
        val folder = shelf.expansionFolder(game)
        // One without a name goes to the game picked with it, not to one only another file names.
        val picked = apks.any { it.header.packageName == game }
        // The name carries the version, so a file of that name and size is
        // the same one.
        return expansions
            .filter { it.packageName == game || (it.packageName == null && picked) }
            .distinctBy { it.path }
            .filterNot { File(folder, it.path).let { file -> file.isFile && file.length() == it.size } }
            .filterNot { obbs?.has(game, it.path, it.size) == true }
    }

    private fun linkable(file: Expansion): Boolean =
        obbs != null && file.picked != null && ObbLinks.fits(file.path, file.picked)

    /** Gives [game] its picked [files] at once; [ObbLinks.settle] copies them later. */
    private fun linkFiles(game: String, files: List<Expansion>) {
        if (files.isNotEmpty()) {
            obbs?.add(game, files.associate { it.path to checkNotNull(it.picked) })
            ArmbatLog.i(TAG, "import linked: $game ${files.map { it.path }}")
        }
    }

    /**
     * Adds [game] without copying it, or answers null when it has to be
     * copied first: something of it is packed in an archive, or only streams.
     * Also null when only its expansion files are new.
     */
    private fun link(game: String, links: GameLinks): ImportResult? {
        val candidates = apks.filter { it.header.packageName == game }
        val files = wanted(game)
        if (candidates.isEmpty() || candidates.any { it.picked == null } || !files.all(::linkable)) {
            return null
        }
        val set = fitting(candidates)
        val there = listOfNotNull(links.sound(game)) + shelf.installed(game)
        there.firstOrNull { sameBuild(it, set, set.base.header.versionName) }
            ?.let { return if (files.isEmpty()) ImportResult.Duplicate(it) else null }
        // The copy that follows needs the room.
        plan((set.splits + set.base).map(Apk::size) + files.map { it.size })
        val sources = (set.splits + set.base).mapNotNull(Apk::picked)
        val draft = links.draft(game, sources) ?: return null
        try {
            val info = inspected(game, draft)
            there.firstOrNull { sameBuild(it, set, info.version) }
                ?.let { return if (files.isEmpty()) ImportResult.Duplicate(it) else null }
            shelf.prepare(game)
            val app = try {
                // First, so that the game is never there without them.
                linkFiles(game, files)
                links.add(draft, info, sources)
            } catch (error: IOException) {
                ArmbatLog.e(TAG, "import: cannot link $game", error)
                files.forEach { obbs?.drop(game, it.path) }
                throw Refusal(ImportProblem.NotSaved)
            }
            ArmbatLog.i(TAG, "import linked: $game base + ${set.splits.size} splits")
            return ImportResult.Added(app)
        } finally {
            links.discard(draft)
        }
    }

    private fun inspected(game: String, base: File): ApkInfo = times.measure(Part.CHECK) { shelf.inspect(base.path) }
        ?.takeIf { it.packageName == game }
        ?: run {
            ArmbatLog.w(TAG, "import: the platform does not read $game's base APK")
            throw Refusal(ImportProblem.Unreadable)
        }

    // ---- Into the library -----------------------------------------------

    private fun add(game: String, replaceChanged: Boolean): ImportResult {
        // The game before this one could not be put back. Its old files are
        // still in the staging folder, and nothing may go on top of that.
        if (journal.exists()) {
            throw Refusal(ImportProblem.NotSaved)
        }
        val candidates = apks.filter { it.header.packageName == game }
        var set = if (candidates.isEmpty()) null else fitting(candidates)
        val folder = shelf.expansionFolder(game)
        val wanted = wanted(game)

        val installed = shelf.installed(game)
        val there = listOfNotNull(links?.sound(game)) + installed
        val external = missing(game, there.isNotEmpty())
        // Without a game there is no tile to say "keep the file you picked".
        val mayLink = !replaceChanged && (set != null || there.isNotEmpty())
        val (linked, copied) = wanted.partition { mayLink && linkable(it) }
        var twin = set?.let { new -> there.firstOrNull { sameBuild(it, new, new.base.header.versionName) } }
        if (twin != null && !replaceChanged) {
            set = null
        }
        plan(
            (wanted + external).map { it.size } +
                set?.let { (it.splits + it.base).filter { apk -> apk.staged == null }.map(Apk::size) }.orEmpty(),
        )

        // ApkSplits finds the splits from the base's path, here as in the library.
        val base = File(staging, "$game/base.apk")
        var parsed: ApkInfo? = null
        set?.let { new ->
            stage(new.base, base)
            for (split in new.splits) {
                stage(split, File(ApkSplits.directory(base.path), "${split.header.split}.apk"))
            }
            val info = inspected(game, base)
            // The manifest may name its version by a resource, which only the
            // platform resolves.
            twin = there.firstOrNull { sameBuild(it, new, info.version) }
            if (twin?.let { !replaceChanged || times.measure(Part.CHECK) { sameBytes(it.path, base.path) } } != true) {
                parsed = info
            }
        }
        val files = File(staging, "$game/obb")
        for (expansion in copied) {
            write(expansion.open(), File(files, expansion.path), if (expansion.packed) Part.UNPACK else Part.COPY)
        }
        val fresh = File(staging, "$game/data")
        for (file in external) {
            write(file.open(), File(fresh, file.path), Part.UNPACK)
        }
        check()

        val target = parsed?.let { File(root, fileName(game, it.version)) }
        val moves = Moves(root, File(staging, "$game/old"), rename)
        try {
            times.measure(Part.RENAME) {
                shelf.prepare(game)
                linkFiles(game, linked)
                for (expansion in copied) {
                    obbs?.drop(game, expansion.path)
                    val place = File(folder, expansion.path)
                    checkInside(place, folder)
                    moves.replace(File(files, expansion.path), place)
                }
                if (external.isNotEmpty()) {
                    // Asked after prepare: where it is depends on what the game had before.
                    shelf.dataFolder(game)?.let { fill(fresh, it, it, moves) }
                }
                if (target != null) {
                    moves.install(base, target, installed.map { File(it.path) })
                }
                moves.commit()
            }
        } catch (error: IOException) {
            ArmbatLog.e(TAG, "import: could not move $game into place", error)
            rollBack(root, rename)
            linked.forEach { obbs?.drop(game, it.path) }
            throw Refusal(ImportProblem.NotSaved)
        }
        if (target == null) {
            val app = twin ?: there.firstOrNull()
            return if (candidates.isNotEmpty() && wanted.isEmpty() && external.isEmpty() && app != null) {
                ImportResult.Duplicate(app)
            } else {
                ImportResult.Expansions(game, if (linked.isEmpty()) app else app?.copy(note = GameNote.COPYING))
            }
        }
        links?.drop(game)
        for (old in installed) {
            old.iconPath?.let { File(it).delete() }
        }
        ArmbatLog.i(
            TAG,
            "import set: $game base + ${set?.splits?.size ?: 0} splits, ${wanted.size} expansion files, ${external.size} data files",
        )
        val app = shelf.inspect(target.path) ?: throw Refusal(ImportProblem.Unreadable)
        return ImportResult.Added(app, replaced = twin != null)
    }

    /**
     * The external files the archive brings for [game], less those a game that
     * is [there] has: a save, or a file of an earlier import. A new game is not
     * asked for its folder yet, since asking settles where that is
     * ([GuestStorage]); [fill] looks again.
     */
    private fun missing(game: String, there: Boolean): List<Expansion> {
        val files = data.filter { it.packageName == game }.distinctBy { it.path }
        if (files.isEmpty() || !there) {
            return files
        }
        val folder = shelf.dataFolder(game) ?: return emptyList()
        return files.filterNot { File(folder, it.path).exists() }
    }

    /** Moves what [to] does not have out of [from], a whole folder at once where it can: each move is synced. */
    private fun fill(from: File, to: File, folder: File, moves: Moves) {
        if (!to.exists()) {
            checkInside(to, folder)
            moves.replace(from, to)
        } else if (from.isDirectory && to.isDirectory) {
            from.listFiles().orEmpty().forEach { fill(it, File(to, it.name), folder, moves) }
        }
    }

    private fun checkInside(place: File, folder: File) {
        if (place != folder && !place.canonicalPath.startsWith(folder.canonicalPath + File.separator)) {
            throw IOException("$place leaves $folder")
        }
    }

    private fun sameBuild(stored: ApkInfo, new: ApkSet, version: String?): Boolean =
        version != null && stored.version == version &&
            ApkSplits.paths(stored.path).mapTo(HashSet()) { File(it).nameWithoutExtension } == new.splitNames

    /** Whether two installs with the same split names are the same, byte for byte. */
    private fun sameBytes(stored: String, new: String): Boolean =
        ApkSplits.all(stored).zip(ApkSplits.all(new)).all { (a, b) -> sameContent(File(a), File(b)) }

    private fun sameContent(a: File, b: File): Boolean {
        var remaining = a.length()
        if (remaining != b.length()) {
            return false
        }
        DataInputStream(a.inputStream()).use { left ->
            DataInputStream(b.inputStream()).use { right ->
                val one = ByteArray(CHUNK)
                val two = ByteArray(CHUNK)
                while (remaining > 0) {
                    check()
                    val count = minOf(remaining, CHUNK.toLong()).toInt()
                    left.readFully(one, 0, count)
                    right.readFully(two, 0, count)
                    if (!one.contentEquals(two)) {
                        return false
                    }
                    remaining -= count
                }
            }
        }
        return true
    }

    /** Renames inside [root], which [rollBack] takes back until [commit]. What they replace goes to [old]. */
    private class Moves(private val root: File, private val old: File, private val rename: (File, File) -> Boolean) {
        private val journal = File(root, "$STAGING/$JOURNAL")
        private var count = 0

        /** Puts a game's [base] and the splits next to it in place of [installed]. */
        fun install(base: File, target: File, installed: List<File>) {
            for (file in installed + target) {
                aside(file)
                aside(ApkSplits.directory(file.path))
            }
            val splits = ApkSplits.directory(base.path)
            if (splits.isDirectory) {
                replace(splits, ApkSplits.directory(target.path))
            }
            // The base goes last: until it exists the library shows nothing.
            replace(base, target)
        }

        fun replace(from: File, to: File) {
            aside(to)
            move(from, to)
        }

        /** Takes [file] out of the way; [clean] deletes it after the [commit]. */
        fun aside(file: File) {
            if (file.exists()) {
                move(file, File(old, count.toString()))
            }
        }

        private fun move(from: File, to: File) {
            to.parentFile?.mkdirs()
            val line = JSONArray(listOf(from.relativeTo(root).path, to.relativeTo(root).path))
            FileOutputStream(journal, true).use { output ->
                output.write("$line\n".toByteArray())
                output.fd.sync()
            }
            if (!rename(from, to)) {
                throw IOException("cannot move $from to $to")
            }
            count++
        }

        /** The new files stay from here on, and the old ones may go. */
        fun commit() {
            if (journal.exists() && !journal.delete()) {
                throw IOException("cannot delete $journal")
            }
        }
    }

    // ---- Writing --------------------------------------------------------

    private fun unpackedFile(): File = File(staging, "unpacked-${unpacked++}")

    /** A provider that only streams is copied once, so that it can be read like a file. */
    private fun spool(source: PickedFile.Opened): Slice {
        val file = unpackedFile()
        if (source.size >= 0) {
            plan(listOf(source.size))
        }
        write(source.stream, file, Part.COPY)
        val stream = FileInputStream(file).also(opened::add)
        return Slice(stream.channel, 0, file.length())
    }

    /**
     * Announces files of [sizes] about to be written, and refuses them when
     * they do not fit. An archive may claim any size, so the sum stops at the
     * largest number instead of wrapping around.
     */
    private fun plan(sizes: List<Long>) {
        if (sizes.any { it < 0 }) {
            throw Refusal(ImportProblem.Unreadable)
        }
        val needed = sizes.fold(RESERVE) { sum, size -> if (size > Long.MAX_VALUE - sum) Long.MAX_VALUE else sum + size }
        val free = freeBytes()
        if (needed > RESERVE && free < needed) {
            throw Refusal(ImportProblem.NoRoom(needed, free))
        }
        planned += needed - RESERVE
    }

    private fun stage(apk: Apk, target: File) {
        target.parentFile?.mkdirs()
        if (apk.staged == null) {
            write(apk.open(), target, if (apk.picked == null) Part.UNPACK else Part.COPY)
        } else if (!apk.staged.renameTo(target)) {
            throw Refusal(ImportProblem.NotSaved)
        }
    }

    private fun write(source: InputStream, target: File, part: Part) = times.measure(part) {
        val buffer = ByteArray(CHUNK)
        source.use { input ->
            target.parentFile?.mkdirs()
            saving { target.outputStream() }.use { output ->
                while (true) {
                    check()
                    val count = input.read(buffer)
                    if (count < 0) {
                        break
                    }
                    saving { output.write(buffer, 0, count) }
                    written += count
                    progress(written, if (written <= planned) planned else -1)
                }
            }
        }
    }

    /** Tells a full disk from a source that cannot be read. */
    private inline fun <T> saving(action: () -> T): T = try {
        action()
    } catch (error: IOException) {
        ArmbatLog.e(TAG, "import: writing failed", error)
        val free = freeBytes()
        throw Refusal(if (free < RESERVE) ImportProblem.NoRoom(RESERVE, free) else ImportProblem.NotSaved)
    }

    companion object {
        private const val TAG = "Armbat"

        /** The library's file for a game: its package and version. */
        fun fileName(packageName: String, version: String): String =
            "$packageName-${version.ifBlank { "app" }}".replace(Regex("[^A-Za-z0-9._-]"), "_") + ".apk"

        /**
         * Moves a finished copy, [base] and the splits next to it, to [target]
         * in the library at [root], and [installed] out of it. False when that
         * failed; everything is then where it was, or [clean] puts it back.
         */
        fun place(
            root: File,
            base: File,
            target: File,
            installed: List<File>,
            rename: (File, File) -> Boolean = File::renameTo,
        ): Boolean {
            val staging = File(root, STAGING)
            if (!clean(root, rename) || !staging.mkdirs()) {
                return false
            }
            try {
                val moves = Moves(root, File(staging, "old"), rename)
                moves.install(base, target, installed)
                moves.commit()
                return true
            } catch (error: IOException) {
                ArmbatLog.e(TAG, "import: could not move $base into place", error)
                return false
            } finally {
                clean(root, rename)
            }
        }

        /** What a folder is searched for; a picked file may have any name. */
        val EXTENSIONS = setOf("apk", "apks", "xapk", "apkm", "zip", "obb")

        /** Inside the library: a rename from here is instant, and a scan lists files only. */
        const val STAGING = ".incoming-set"

        /** In [STAGING]: the renames of the game being moved into place, a JSON array [from, to] per line. */
        private const val JOURNAL = "journal"

        /** Left free on top of the game: its first start writes its rebuilt dex and saved translations. */
        const val RESERVE = 64L shl 20

        private const val CHUNK = 1 shl 20
        private const val MAX_MANIFEST = 16 shl 20
        private const val MAX_JSON = 1 shl 20

        private val ARM32 = setOf("armeabi-v7a", "armeabi")
        private val PACKAGE = Regex("""[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+""")

        /** No file name is longer than 255, and the pattern runs out of stack on a name of thousands of parts. */
        private fun isPackage(name: String): Boolean = name.length <= 255 && PACKAGE.matches(name)

        private val SPLIT = Regex("""[A-Za-z0-9_][A-Za-z0-9_.-]*""")

        /** A split that only holds another processor's libraries, of the base or of a feature. */
        private val FOREIGN_SPLIT = Regex("""(^|\.)config\.(arm64_v8a|x86|x86_64|mips|mips64|riscv64)$""")

        /** The platform's expansion file name: group 1 without the extension, group 2 the package. */
        private val OBB_NAME = Regex("""((?:main|patch)\.\d+\.([A-Za-z0-9_.]+?))(?: ?\(\d+\))?\.obb""")

        private val SHORTEST = compareBy<Apk>({ it.path.length }, { it.path })

        /**
         * Removes what an import left in the library at [root], and first puts
         * the old game back when its files were still being moved. False when
         * that failed: the staging folder then holds the only copy of a game,
         * so it stays for the next try.
         */
        fun clean(root: File, rename: (File, File) -> Boolean = File::renameTo): Boolean =
            rollBack(root, rename) && File(root, STAGING).deleteRecursively()

        /**
         * Takes back the renames in the journal, the last one first. One that
         * was written down but never made, or is back already, still has its
         * file at the old place and is left alone.
         */
        private fun rollBack(root: File, rename: (File, File) -> Boolean): Boolean {
            val journal = File(root, "$STAGING/$JOURNAL")
            if (!journal.exists()) {
                return true
            }
            val lines = try {
                journal.readLines()
            } catch (error: IOException) {
                ArmbatLog.e(TAG, "import: cannot read $journal", error)
                return false
            }
            var whole = true
            for (line in lines.asReversed()) {
                val (from, to) = try {
                    JSONArray(line).let { it.getString(0) to it.getString(1) }
                } catch (_: JSONException) {
                    // Cut off while it was written: its rename never began.
                    continue
                }
                // Other applications can write here too; nothing outside the library moves.
                if (".." in from.split('/') || ".." in to.split('/')) {
                    continue
                }
                val old = File(root, from)
                val new = File(root, to)
                if (new.exists() && !old.exists()) {
                    old.parentFile?.mkdirs()
                    if (!rename(new, old)) {
                        ArmbatLog.w(TAG, "import: could not put $old back")
                        whole = false
                    }
                }
            }
            return whole && journal.delete()
        }
    }
}
