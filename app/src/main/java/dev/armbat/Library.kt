// Modified for Throwback32: scan() logs a library folder it cannot list; imports go through GameImport (split installs, .apks/.xapk/.apkm archives, expansion files; one at a time, staged in a hidden folder that read() clears after a killed import, putting a half-replaced game back first); delete, size and ABI lists cover the splits kept in <stem>.splits/.
package dev.armbat

import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import java.io.File
import java.io.IOException
import java.util.concurrent.locks.ReentrantLock
import java.util.zip.ZipFile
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
        // What an import left behind when its process was ended.
        if (importing.tryLock()) {
            try {
                GameImport.clean(GuestStorage.root())
            } finally {
                importing.unlock()
            }
        }
        return scan().distinctBy { it.packageName }
    }

    fun delete(app: ApkInfo) {
        File(app.path).delete()
        ApkSplits.directory(app.path).deleteRecursively()
        app.iconPath?.let { File(it).delete() }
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
            override fun prepare(packageName: String) = GuestStorage.ensure(packageName)
        }
        val results = importing.withLock {
            GameImport(GuestStorage.root(), Build.VERSION.SDK_INT, shelf, check = check, progress = progress)
                .run(files, replaceChanged)
        }
        for (result in results) {
            // The first launch would otherwise spend seconds rewriting the dex.
            // Build the same cache now, while the user is still looking at the
            // library, and let a launch that happens sooner wait on its lock.
            if (result is ImportResult.Added) {
                prewarm(File(result.app.path), result.app.packageName)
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
                PickedFile.Opened(Slice(stream.channel, asset.startOffset, size), size, stream)
            } else {
                PickedFile.Opened(null, asset.declaredLength, stream)
            }
        }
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
        )
    }

    private companion object {
        /** Held by the import that runs: there is one staging folder. */
        val importing = ReentrantLock()
    }
}
