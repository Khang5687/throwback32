// Modified for Throwback32: scan() logs a library folder it cannot list; imports go through GameImport (split installs, .apks/.xapk/.apkm archives, expansion files; one at a time, staged in a hidden folder that read() clears after a killed import, putting a half-replaced game back first); delete, size and ABI lists cover the splits kept in <stem>.splits/; a picked plain file is added by reference (GameLinks) and copied behind the game; what an unchanged archive holds is read once per process; a game that was added is prepared for its first start (FirstStart).
// Also: a game's version code is read too (TestedGames).
package dev.armbat

import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.ParcelFileDescriptor
import android.os.Process
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.setValue
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.locks.ReentrantLock
import java.util.zip.ZipFile
import kotlin.concurrent.thread
import kotlin.concurrent.withLock

/** An imported archive and the metadata the launcher draws. */
data class ApkInfo(
    val path: String,
    val label: String,
    val packageName: String,
    val version: String,
    val sizeBytes: Long,
    val arm32: List<String>,
    val arm64: List<String>,
    val iconPath: String?,
    /** Set while the library has no copy of the game yet, or when an update of it failed. */
    val note: GameNote? = null,
    /** The Android version the game was made for, or null when nobody read it. */
    val targetSdk: Int? = null,
    /** 0 when nobody read it; then [TestedGames] knows nothing of the game. */
    val versionCode: Long = 0,
)

/**
 * The library on disk: armbat on the shared storage holds the archives, and a
 * game's data and expansion files live next to them under android/, so the
 * whole tree can be filled and copied with a file manager. Metadata is read
 * from the archives themselves.
 *
 * A library refresh runs on a worker thread and touches every archive, so the
 * only per-file work that can be cached is stored next to the data instead: the
 * icon PNG in files/icons.
 */
class Library(private val context: Context) {

    /**
     * Every application in the shared folder, newest first, one entry per
     * package.
     *
     * Two archives of the same package are the same application: the newest file
     * wins and the older one is left on disk untouched, so the library never
     * shows one game twice.
     */
    fun read(): List<ApkInfo> {
        val links = links()
        // What an import left behind when its process was ended.
        if (importing.tryLock()) {
            try {
                GameImport.clean(GuestStorage.root())
                links.sweep()
                obbs().sweep()
            } finally {
                importing.unlock()
            }
        }
        val linked = links.all()
        val apps = links.merge(linked, scan())
        if (waiting().isNotEmpty()) {
            settle()
        }
        val obbs = obbs()
        return apps.map { app ->
            // A game that cannot start says why first.
            val note = if (app.note?.blocks == true) null else obbs.note(app.packageName)
            if (note == null || (app.note != null && note == GameNote.COPYING)) app else app.copy(note = note)
        }
    }

    /** Goes on with what would make the first start of [apps] wait. */
    fun prepare(apps: List<ApkInfo>) = FirstStart.of(context).resume(apps)

    /** Removes [app] from the library. A file it was only linked to is the user's own and stays. */
    fun delete(app: ApkInfo) = importing.withLock {
        val links = links()
        val files = if (links.find(app.packageName) == null) {
            listOf(links.placed(app.path))
        } else {
            // An update on its way: the version it was to replace goes too.
            scan().filter { it.packageName == app.packageName }.map { File(it.path) }
        }
        links.drop(app.packageName)
        obbs().drop(app.packageName)
        for (file in files) {
            file.delete()
            ApkSplits.directory(file.path).deleteRecursively()
        }
        app.iconPath?.let { File(it).delete() }
        links.sweep()
        FirstStart.of(context).forget(app.packageName, listOf(app.path))
    }

    /**
     * Why [app] cannot be started now, or null. The file it was picked from may
     * be gone since the list was read. Starting the version that is there after
     * an update of it failed takes the note about that away.
     */
    fun hindrance(app: ApkInfo): GameNote? {
        if (app.note == null) {
            return null
        }
        val links = links()
        val link = links.find(app.packageName) ?: return missingFile(app.packageName)
        if (link.app.path != app.path) {
            if (link.note.blocks) {
                links.drop(app.packageName)
            }
            return missingFile(app.packageName)
        }
        val problem = if (link.copied) null else link.problem()
        return when {
            link.note.blocks -> link.note
            problem == null -> missingFile(app.packageName)
            // What is open is still read to its end.
            copying == link.key -> GameNote.COPYING
            else -> problem.also { retry() }
        }
    }

    /**
     * [hindrance] for the expansion files of a game. It is said once: a game
     * may do without them, or fetch its own, so the next try starts it.
     */
    private fun missingFile(packageName: String): GameNote? {
        val obbs = obbs()
        for (link in obbs.of(packageName)) {
            // Android may have been updated since the pick: then the game finds only the copy.
            val problem = link.problem() ?: if (LinkedFiles.works(context)) continue else link.note
            if (copying == link.key || problem == GameNote.COPYING) {
                return GameNote.COPYING
            }
            if (told.add(link.key)) {
                retry()
                return problem
            }
            obbs.drop(packageName, link.name)
            changes++
        }
        return null
    }

    // ---- Games added by reference ---------------------------------------

    private fun links() =
        GameLinks(GameLinks.folder(context.filesDir), GuestStorage.root(), importing, step = CopyBreak::await)

    private fun obbs() = ObbLinks(LinkedFiles.records(context), GuestStorage.root(), step = CopyBreak::await)

    /** A copy that is still to be made. */
    private class Waiting(val key: String, val id: Long, val note: GameNote, val settle: () -> GameNote?)

    private fun waiting(): List<Waiting> {
        val links = links()
        val obbs = obbs()
        val games = links.all().map { link ->
            Waiting(link.key, link.id, link.note) {
                links.settle(link) { name -> scan().filter { it.packageName == name } }
            }
        }
        val files = obbs.all().map { link -> Waiting(link.key, link.id, link.note) { obbs.settle(link) } }
        return (games + files).filter { it.note.retries }
    }

    /** Copies what was only linked so far, one game at a time, behind whatever the user does. */
    private fun settle() {
        synchronized(tried) {
            if (settling) {
                return
            }
            settling = true
        }
        thread(name = "armbat-import-copy", isDaemon = true) {
            // A game may be starting: it comes first.
            Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND)
            while (true) {
                val copy = synchronized(tried) {
                    val next = waiting().filter { it.key !in tried }.minByOrNull { it.id }
                    if (next == null) {
                        settling = false
                    } else {
                        tried += next.key
                    }
                    copying = next?.key
                    next
                } ?: break
                val note = copy.settle()
                if (note != copy.note) {
                    changes++
                }
            }
        }
    }

    /** Tries again to copy what could not be copied before: there may be room now, or the card is back. */
    fun retry() {
        if (waiting().isNotEmpty()) {
            synchronized(tried) { tried.clear() }
            settle()
        }
    }

    /**
     * Adds [files] to the library: see [GameImport] for the shapes a game may
     * come in. [check] is called between chunks and throws to cancel;
     * [progress] gets the bytes written and the bytes to write.
     *
     * The same build of the same package cannot be added twice: the library is
     * a list of applications, and two tiles of one game is a mistake. A
     * different version replaces the old file instead, which is how an
     * application is updated.
     */
    internal fun import(
        files: List<PickedFile>,
        replaceChanged: Boolean = false,
        check: () -> Unit = {},
        progress: (Long, Long) -> Unit = { _, _ -> },
    ): List<ImportResult> {
        val shelf = object : GameImport.Shelf {
            override fun inspect(path: String) = this@Library.inspect(path)
            override fun installed(packageName: String) = scan().filter { it.packageName == packageName }
            override fun expansionFolder(packageName: String) = GuestStorage.obbDir(packageName)
            override fun dataFolder(packageName: String) = GuestStorage.externalDir(packageName)
            override fun prepare(packageName: String) = GuestStorage.ensure(packageName)
        }
        val obbs = obbs()
        val root = GuestStorage.root()
        val links = links()
        val before = read()
        val results = importing.withLock {
            GameImport(
                root,
                Build.VERSION.SDK_INT,
                shelf,
                // Less what the copies still to be made will take.
                freeBytes = { root.usableSpace - links.outstanding() - obbs.outstanding() },
                check = check,
                progress = progress,
                links = links,
                obbs = obbs.takeIf { files.any { it.name.endsWith(".obb", true) } && LinkedFiles.works(context) },
            ).run(files, replaceChanged)
        }
        // A file picked for a game that runs behind the library.
        obbs.all().forEach { LinkedFiles.start(context, it.packageName) }
        for (result in results) {
            // The first start would otherwise spend seconds on this.
            if (result is ImportResult.Added) {
                val name = result.app.packageName
                val older = before.filter { it.packageName == name }.map { it.path }
                if (older.isEmpty()) {
                    PermissionBoxes.forget(context, name)
                }
                FirstStart.of(context).added(result.app, older)
            }
        }
        return results
    }

    /** A file another application or the system's picker handed over. */
    internal fun picked(uri: Uri): PickedFile {
        val resolver = context.contentResolver
        val name = runCatching {
            resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) cursor.getString(0) else null
            }
        }.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/').orEmpty()
        return PickedFile(name) {
            val asset = try {
                resolver.openAssetFileDescriptor(uri, "r")
            } catch (error: RuntimeException) {
                // A provider's own failure, or a read grant that has ended.
                throw IOException(error)
            } ?: throw IOException("$uri: the provider gave no file")
            val descriptor = asset.parcelFileDescriptor
            val stream = ParcelFileDescriptor.AutoCloseInputStream(descriptor)
            // -1 for a pipe, which cannot be read at a position.
            val whole = descriptor.statSize
            val size = if (asset.declaredLength >= 0) asset.declaredLength else whole - asset.startOffset
            if (whole >= 0) {
                val file = if (asset.startOffset == 0L && size == whole) plainFile(uri, descriptor) else null
                PickedFile.Opened(Slice(stream.channel, asset.startOffset, size), size, stream, file)
            } else {
                PickedFile.Opened(null, asset.declaredLength, stream)
            }
        }
    }

    /**
     * The file behind an open document when the container can read it by its
     * path too, or null. The descriptor names it, though maybe by another
     * mount, and the platform's own providers name it in the document's id.
     * Size and time tell whether a name leads to the very file that is open.
     */
    private fun plainFile(uri: Uri, descriptor: ParcelFileDescriptor): File? {
        val open = File("/proc/self/fd/${descriptor.fd}")
        val named = runCatching { Files.readSymbolicLink(open.toPath()).toString() }.getOrNull()
        val document = runCatching { DocumentsContract.getDocumentId(uri) }.getOrNull()
        val library = GuestStorage.root()
        val file = plainPaths(named, uri.authority, document).map(::File).firstOrNull {
            it.isFile && it.canRead() && it.length() == descriptor.statSize && it.lastModified() == open.lastModified()
        }
        // One in the library's own folder is ours to move.
        return file?.takeUnless { it.startsWith(library) }.also {
            ArmbatLog.i("Armbat", "import: $uri is ${it ?: "not a plain file ($named)"}")
        }
    }

    /** Every archive on disk, newest first, before duplicates are collapsed. */
    private fun scan(): List<ApkInfo> {
        val directory = GuestStorage.root()
        val files = directory.listFiles { file -> file.isFile && file.extension.equals("apk", true) }
            ?: run {
                ArmbatLog.w("Armbat", "library: cannot list $directory (exists=${directory.exists()})")
                return emptyList()
            }
        return files
            .mapNotNull { known(it.absolutePath) }
            .sortedByDescending { File(it.path).lastModified() }
    }

    /** [inspect], once for an archive that stays as it is: a refresh reads every archive again. */
    private fun known(path: String): ApkInfo? {
        val locales = context.resources.configuration.locales.toLanguageTags()
        val stamp = ApkSplits.all(path).joinToString(prefix = "$locales ") {
            File(it).let { file -> "${file.name} ${file.length()} ${file.lastModified()}" }
        }
        inspected[path]?.let { (at, app) ->
            if (at == stamp && app.iconPath?.let { File(it).isFile } != false) {
                return app
            }
        }
        return inspect(path)?.also {
            GuestStorage.ensure(it.packageName)
            inspected[path] = stamp to it
        }
    }

    internal fun inspect(path: String): ApkInfo? {
        val manager = context.packageManager
        @Suppress("DEPRECATION")
        val archive = manager.getPackageArchiveInfo(path, 0) ?: return null
        val app = archive.applicationInfo ?: return null
        app.sourceDir = path
        app.publicSourceDir = path

        val fallback = File(path).nameWithoutExtension
        val resources = ApkResources.of(context, path)
        val label = (if (resources != null && app.labelRes != 0) {
            runCatching { resources.getText(app.labelRes).toString() }.getOrNull()
        } else {
            null
        }) ?: runCatching { manager.getApplicationLabel(app).toString() }.getOrNull()
            ?.takeIf { it.isNotBlank() && it != archive.packageName }
            ?: fallback

        val arm32 = mutableListOf<String>()
        val arm64 = mutableListOf<String>()
        // A split install keeps its libraries in the ABI split.
        for (apk in ApkSplits.all(path)) {
            runCatching {
                ZipFile(apk).use { zip ->
                    for (entry in zip.entries()) {
                        val name = entry.name
                        if (!name.startsWith("lib/") || !name.endsWith(".so")) continue
                        when (name.split('/').getOrNull(1)) {
                            "armeabi-v7a", "armeabi" -> arm32 += name.substringAfterLast('/')
                            "arm64-v8a" -> arm64 += name.substringAfterLast('/')
                        }
                    }
                }
            }
        }

        val iconKey = "${archive.packageName}-${archive.versionName ?: "0"}"
            .replace(Regex("[^A-Za-z0-9._-]"), "_") + ".png"
        val icon = runCatching { ApkResources.icon(context, path, app.icon, iconKey) }.getOrNull()

        return ApkInfo(
            path = path,
            label = label,
            packageName = archive.packageName,
            version = archive.versionName ?: "",
            sizeBytes = ApkSplits.all(path).sumOf { File(it).length() },
            arm32 = arm32,
            arm64 = arm64,
            iconPath = icon?.absolutePath,
            targetSdk = app.targetSdkVersion,
            versionCode = archive.longVersionCode,
        )
    }

    companion object {
        /** Held by the import that runs: there is one staging folder. */
        private val importing = ReentrantLock()

        private val inspected = ConcurrentHashMap<String, Pair<String, ApkInfo>>()

        /** Counts what the copies behind the library changed in it: a reason to [read] again. */
        var changes by mutableIntStateOf(0)
            private set

        /** The copies this process tried already ([Waiting.key]); also guards [settling]. */
        private val tried = HashSet<String>()
        private var settling = false

        /** The expansion files whose loss was said ([missingFile]). */
        private val told = HashSet<String>()

        /** The copy that is being made. */
        @Volatile
        private var copying: String? = null

        /**
         * Where on the shared storage the file may be that a descriptor calls
         * [open]: another process's mounts have other names for the same
         * folders. [document] is the document's id at the platform's own
         * providers.
         */
        internal fun plainPaths(open: String?, authority: String?, document: String?): List<String> = buildList {
            if (open != null) {
                val mount = MOUNT.find(open)
                val media = MEDIA.find(open)
                when {
                    mount != null -> add("/storage/" + open.substring(mount.range.last + 1))
                    media != null -> add("/storage/emulated/" + open.substring(media.range.last + 1))
                    else -> add(open)
                }
            }
            if (document != null) {
                val id = document.substringAfter(':')
                when (authority) {
                    "com.android.externalstorage.documents" -> when (val volume = document.substringBefore(':')) {
                        "primary" -> add("/storage/emulated/${Process.myUid() / 100_000}/$id")
                        else -> add("/storage/$volume/$id")
                    }
                    "com.android.providers.downloads.documents" -> if (document.startsWith("raw:")) add(id)
                }
            }
        }

        private val MOUNT = Regex("^/mnt/(user/\\d+|pass_through/\\d+|installer/\\d+|androidwritable/\\d+|runtime/\\w+|media_rw)/")
        private val MEDIA = Regex("^/data/media/")
    }
}
