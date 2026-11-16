// Modified for Throwback32: scan() logs a library folder it cannot list; import() can replace a same-version archive whose bytes changed; importSet() adds a split install (base + splits, kept in <stem>.splits/), and delete, size and ABI lists cover the splits.
package dev.armbat

import android.content.Context
import android.net.Uri
import java.io.File
import java.util.zip.ZipFile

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

    /** What an import did with the archive the user picked. */
    sealed interface Import {
        /** [replaced] is true when a same-version archive with other bytes was swapped out. */
        data class Added(val app: ApkInfo, val replaced: Boolean = false) : Import
        data class Duplicate(val app: ApkInfo) : Import
        data object Unreadable : Import
    }

    /**
     * Every application in the shared folder, newest first, one entry per
     * package.
     *
     * Two archives of the same package are the same application: the newest file
     * wins and the older one is left on disk untouched, so the library never
     * shows one game twice.
     */
    fun read(): List<ApkInfo> = scan().distinctBy { it.packageName }

    fun delete(app: ApkInfo) {
        File(app.path).delete()
        ApkSplits.directory(app.path).deleteRecursively()
        app.iconPath?.let { File(it).delete() }
    }

    /**
     * Adds a split install: a base APK and its splits (an ABI config split,
     * density or language splits, asset packs), given as files in any order.
     * One file is a plain import.
     *
     * The base is the one APK the platform parses as a package: a split's
     * manifest names its split, and the parser refuses it as a base. The set is
     * staged in a hidden folder inside the library, so moving it into place is
     * a rename on the same storage even for a game of half a gigabyte, and
     * scan() never sees a half-copied set: it lists files only.
     */
    fun importSet(files: List<File>, replaceChanged: Boolean = false): Import {
        if (files.size == 1) {
            return import(Uri.fromFile(files.single()), replaceChanged)
        }
        val directory = GuestStorage.root()
        if (files.isEmpty() || (!directory.isDirectory && !directory.mkdirs())) {
            return Import.Unreadable
        }
        if (files.map { it.name }.toSet().size != files.size) {
            ArmbatLog.w("Armbat", "import set: two files share a name")
            return Import.Unreadable
        }
        val staging = File(directory, ".incoming-set")
        staging.deleteRecursively()
        try {
            if (!staging.mkdirs()) {
                return Import.Unreadable
            }
            val staged = files.map { source ->
                File(staging, source.name).also { target ->
                    source.inputStream().use { input ->
                        target.outputStream().use { output -> input.copyTo(output, 1 shl 20) }
                    }
                }
            }
            val bases = staged.filter { inspect(it.absolutePath) != null }
            // A parser that accepted a split too: the base is the one with code.
            val base = bases.singleOrNull()
                ?: bases.filter { hasEntry(it, "classes.dex") }.singleOrNull()
                ?: run {
                    ArmbatLog.w("Armbat", "import set: ${bases.size} files parse as a base APK")
                    return Import.Unreadable
                }
            val splits = staged - base
            val parsed = inspect(base.absolutePath) ?: return Import.Unreadable

            val existing = scan().filter { it.packageName == parsed.packageName }
            val sameVersion = existing.filter { it.version == parsed.version }
            val replaced = sameVersion.isNotEmpty()
            if (replaced &&
                (!replaceChanged || sameVersion.any { sameSet(it.path, base, splits) })
            ) {
                return Import.Duplicate(parsed)
            }
            for (previous in existing) {
                delete(previous)
            }

            val stems = "${parsed.packageName}-${parsed.version.ifBlank { "app" }}"
            val target = File(directory, stems.replace(Regex("[^A-Za-z0-9._-]"), "_") + ".apk")
            val splitDirectory = ApkSplits.directory(target.absolutePath)
            target.delete()
            splitDirectory.deleteRecursively()
            if (!splitDirectory.mkdirs()) {
                return Import.Unreadable
            }
            for (split in splits) {
                moveInto(split, File(splitDirectory, split.name))
            }
            // The base goes last: until it exists the library shows nothing.
            moveInto(base, target)
            GuestStorage.ensure(parsed.packageName)
            prewarm(target, parsed.packageName)
            ArmbatLog.i("Armbat", "import set: ${parsed.packageName} base + ${splits.size} splits")
            return inspect(target.absolutePath)?.let { Import.Added(it, replaced) } ?: Import.Unreadable
        } catch (error: java.io.IOException) {
            ArmbatLog.e("Armbat", "import set failed", error)
            return Import.Unreadable
        } finally {
            staging.deleteRecursively()
        }
    }

    private fun moveInto(source: File, target: File) {
        if (!source.renameTo(target)) {
            source.copyTo(target, overwrite = true)
            source.delete()
        }
    }

    private fun hasEntry(apk: File, name: String): Boolean =
        runCatching { ZipFile(apk).use { it.getEntry(name) != null } }.getOrDefault(false)

    /** Whether the stored install at [path] is this base and these splits, byte for byte. */
    private fun sameSet(path: String, base: File, splits: List<File>): Boolean {
        val stored = ApkSplits.paths(path).map(::File)
        if (stored.map { it.name }.sorted() != splits.map { it.name }.sorted()) {
            return false
        }
        val byName = splits.associateBy { it.name }
        return sameBytes(File(path), base) && stored.all { sameBytes(it, byName.getValue(it.name)) }
    }

    /**
     * Copies the picked archive into the library.
     *
     * The same build of the same package cannot be added twice: the library is a
     * list of applications, and two tiles of one game is a mistake. A different
     * version replaces the old file instead, which is how an application is
     * updated.
     *
     * [replaceChanged] also replaces a same-version archive whose bytes differ:
     * a rebuilt test APK keeps its version, and keeping the old file ran the
     * old build.
     */
    fun import(uri: Uri, replaceChanged: Boolean = false): Import {
        val directory = GuestStorage.root()
        if (!directory.isDirectory && !directory.mkdirs()) {
            return Import.Unreadable
        }
        // Staged in the container's private directory on purpose: scan() reads
        // the library folder, and a half-written archive next to the library is
        // both an invisible extra entry and a duplicate of itself while its
        // metadata is being compared.
        val incoming = File(context.filesDir, "import.apk")
        incoming.delete()
        try {
            context.contentResolver.openInputStream(uri)?.use { input ->
                incoming.outputStream().use { output -> input.copyTo(output, 1 shl 16) }
            } ?: return Import.Unreadable
        } catch (error: Throwable) {
            incoming.delete()
            return Import.Unreadable
        }

        val parsed = inspect(incoming.absolutePath) ?: run {
            incoming.delete()
            return Import.Unreadable
        }

        val existing = scan().filter { it.packageName == parsed.packageName }
        val sameVersion = existing.filter { it.version == parsed.version }
        val replaced = sameVersion.isNotEmpty()
        if (replaced &&
            (!replaceChanged || sameVersion.any { sameBytes(File(it.path), incoming) })
        ) {
            incoming.delete()
            return Import.Duplicate(parsed)
        }

        for (previous in existing) {
            delete(previous)
        }

        val stems = "${parsed.packageName}-${parsed.version.ifBlank { "app" }}"
        val target = File(directory, stems.replace(Regex("[^A-Za-z0-9._-]"), "_") + ".apk")
        if (target.exists()) {
            target.delete()
        }
        // A single archive has no splits; a folder left by a split install of
        // the same name would be read as this archive's.
        ApkSplits.directory(target.absolutePath).deleteRecursively()
        val written = runCatching {
            if (!incoming.renameTo(target)) {
                incoming.copyTo(target, overwrite = true)
                incoming.delete()
            }
        }.isSuccess
        if (!written) {
            incoming.delete()
            return Import.Unreadable
        }
        // The data and obb folders exist before the game is ever started, so a
        // downloaded cache can be put in place by hand.
        GuestStorage.ensure(parsed.packageName)
        // The first launch would otherwise spend seconds rewriting the dex.
        // Build the same cache now, while the user is still looking at the
        // library, and let a launch that happens sooner wait on its lock.
        prewarm(target, parsed.packageName)
        return inspect(target.absolutePath)?.let { Import.Added(it, replaced) } ?: Import.Unreadable
    }

    private fun sameBytes(a: File, b: File): Boolean {
        var remaining = a.length()
        if (remaining != b.length()) {
            return false
        }
        java.io.DataInputStream(a.inputStream().buffered(1 shl 16)).use { left ->
            java.io.DataInputStream(b.inputStream().buffered(1 shl 16)).use { right ->
                val one = ByteArray(1 shl 16)
                val two = ByteArray(1 shl 16)
                while (remaining > 0) {
                    val count = minOf(remaining, one.size.toLong()).toInt()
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

    private fun prewarm(apk: File, packageName: String) {
        val data = GuestStorage.dataDir(packageName)
        val obb = GuestStorage.obbDir(packageName)
        Thread({
            runCatching {
                GuestDex.prepare(context, apk.absolutePath, packageName, data, obb)
            }.onFailure {
                ArmbatLog.w("Armbat", "dex prewarm: $it")
            }
        }, "armbat-dex-prewarm").apply { isDaemon = true }.start()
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
            .mapNotNull { inspect(it.absolutePath) }
            .onEach { GuestStorage.ensure(it.packageName) }
            .sortedByDescending { File(it.path).lastModified() }
    }

    private fun inspect(path: String): ApkInfo? {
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
        )
    }
}
