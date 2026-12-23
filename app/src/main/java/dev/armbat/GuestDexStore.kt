// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.content.pm.PackageManager
import android.database.Cursor
import android.net.Uri
import android.os.Binder
import android.os.ParcelFileDescriptor
import android.os.Process
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.security.MessageDigest

/**
 * The dex rewrites this install has made or taken, kept by what they depend on
 * (GuestDex.contentKey: the rewriter, the archive's dex bytes, the guest's
 * package), so no container build rewrites an archive another build already
 * rewrote with the same rewriter.
 *
 * A rewrite holds stand-ins for the container's own paths, which GuestDex fills
 * in for the install that loads it; the entries are therefore the same for
 * every build. Each entry is a folder `<package>-<key>` with the patch files
 * and an index `.ok` (one "<file> <sha256>" line per patch, then "end"), written last and renamed into place whole, so a
 * reader in another process or another build never sees half an entry.
 *
 * The store sits in the install's private files. A second install (another
 * tag of the debug build, see app/build.gradle.kts) cannot read that folder,
 * and no shared folder works either: since Android 11 an app sees another
 * app's non-media files on the shared storage (Android/media included) only
 * with all files access, which a test build does not get. So each install
 * serves its own entries through [GuestDexStoreProvider], read only, to
 * callers signed with the same key, and a miss here asks every such install
 * before rewriting.
 */
internal object GuestDexStore {

    private const val FOLDER = "dexstore"
    private const val INDEX = ".ok"

    /** The index's last line: without it the file was cut. */
    private const val INDEX_END = "end\n"
    private const val STAGING_PREFIX = ".new-"

    /** Entries kept; the least recently used go first. Each is a few patches. */
    private const val KEEP = 64

    /**
     * The package names the container's builds start with: the debug builds
     * (dev.armbat.debug and its tags) and the release one (dev.throwback32
     * unless the build named another). Every install beside this one carries
     * one of them or a dotted name below it.
     */
    private val CONTAINERS = listOf("dev.armbat", BuildConfig.RELEASE_APPLICATION_ID).distinct()

    internal const val AUTHORITY_SUFFIX = ".dexstore"

    private val NAME = Regex("[A-Za-z0-9._]{1,200}-[0-9a-f]{64}")
    private val FILE = Regex("patch-[A-Za-z0-9._-]{1,200}")
    private val SHA256 = Regex("[0-9a-f]{64}")

    private val lock = Any()

    fun name(packageName: String, key: String): String = "$packageName-$key"

    internal fun root(context: Context): File = File(context.filesDir, FOLDER)

    internal fun isEntryName(name: String): Boolean = NAME.matches(name)

    internal fun isEntryFile(name: String): Boolean = name == INDEX || FILE.matches(name)

    /**
     * The patches stored under `name`, in name order: this install's own, or a
     * copy of another build's. Null when no install has them.
     */
    fun find(context: Context, name: String): List<File>? {
        own(File(root(context), name))?.let { return it }
        for (peer in peers(context)) {
            val fetched = try {
                fetch(context, peer, name)
            } catch (_: FileNotFoundException) {
                null
            } catch (error: Exception) {
                // An older build without the provider, or one that went away.
                ArmbatLog.w("Armbat", "dex store: $peer did not answer for $name: $error")
                null
            }
            if (fetched != null) {
                ArmbatLog.i("Armbat", "dex store: $name copied from $peer")
                return fetched
            }
        }
        return null
    }

    /**
     * Stores what `write` puts into the folder it is given (the patch files)
     * under `name`, and answers the stored files. When another thread or
     * process stored the same name first, its entry wins: both hold the same
     * rewrite.
     */
    fun publish(context: Context, name: String, write: (File) -> Unit): List<File> {
        require(isEntryName(name)) { "not a dex store name: $name" }
        val root = root(context)
        if (!root.isDirectory && !root.mkdirs() && !root.isDirectory) {
            throw IOException("Cannot create ${root.absolutePath}")
        }
        val staging = File(root, "$STAGING_PREFIX${System.nanoTime()}-${Process.myPid()}")
        try {
            if (!staging.mkdirs()) {
                throw IOException("Cannot create ${staging.absolutePath}")
            }
            write(staging)
            val files = staging.listFiles { file -> FILE.matches(file.name) }.orEmpty().sortedBy { it.name }
            File(staging, INDEX).writeText(files.joinToString("") { "${it.name} ${sha256(it)}\n" } + INDEX_END)
            val entry = File(root, name)
            synchronized(lock) {
                own(entry)?.let { return it }
                entry.deleteRecursively()
                if (!staging.renameTo(entry)) {
                    return own(entry) ?: throw IOException("Cannot store ${entry.absolutePath}")
                }
            }
            evict(root, entry)
            root.listFiles { file -> file.name.startsWith(STAGING_PREFIX) && !isInWork(file) }
                ?.forEach { it.deleteRecursively() }
            return own(entry) ?: throw IOException("Stored entry vanished: ${entry.absolutePath}")
        } finally {
            staging.deleteRecursively()
        }
    }

    /** The patches of a complete entry, which counts as used now. */
    private fun own(entry: File): List<File>? {
        val listing = readIndex(File(entry, INDEX)) ?: return null
        val files = listing.map { (file, _) -> File(entry, file) }
        if (!listing.all { (file, sha) -> File(entry, file).let { it.isFile && sha256(it) == sha } }) {
            return null
        }
        entry.setLastModified(System.currentTimeMillis())
        return files
    }

    private fun readIndex(index: File): List<Pair<String, String>>? {
        if (!index.isFile) {
            return null
        }
        return parseIndex(runCatching { index.readText() }.getOrNull() ?: return null)
    }

    /** The index's (file, sha256) pairs, or null when a line is not one or the end is missing. */
    private fun parseIndex(text: String): List<Pair<String, String>>? =
        if (!text.endsWith(INDEX_END)) null else text.removeSuffix(INDEX_END).lines().filter { it.isNotEmpty() }.map { line ->
            val parts = line.split(' ')
            if (parts.size != 2 || !FILE.matches(parts[0]) || !SHA256.matches(parts[1])) {
                return null
            }
            parts[0] to parts[1]
        }

    /**
     * The other installs of the container this one may take rewrites from:
     * the release and debug builds and every tagged build, signed with this
     * install's key.
     */
    private fun peers(context: Context): List<String> {
        val manager = context.packageManager
        val own = context.packageName
        @Suppress("DEPRECATION")
        return manager.getInstalledPackages(0)
            .map { it.packageName }
            .filter { it != own && isContainer(it) }
            .filter { manager.checkSignatures(own, it) == PackageManager.SIGNATURE_MATCH }
            .sorted()
    }

    /** Whether `packageName` names a build of the container, by name alone. */
    internal fun isContainer(packageName: String): Boolean =
        CONTAINERS.any { packageName == it || packageName.startsWith("$it.") }

    /** Copies `peer`'s entry `name` into this store, checked against its index. */
    private fun fetch(context: Context, peer: String, name: String): List<File>? {
        val resolver = context.contentResolver
        fun uri(file: String) = Uri.Builder()
            .scheme("content")
            .authority(peer + AUTHORITY_SUFFIX)
            .appendPath(name)
            .appendPath(file)
            .build()
        val text = resolver.openInputStream(uri(INDEX))?.use { it.readBytes().toString(Charsets.UTF_8) }
            ?: return null
        val listing = parseIndex(text) ?: return null
        return publish(context, name) { staging ->
            for ((file, sha) in listing) {
                val target = File(staging, file)
                val input = resolver.openInputStream(uri(file)) ?: throw FileNotFoundException(file)
                input.use { stream -> target.outputStream().use { stream.copyTo(it) } }
                if (sha256(target) != sha) {
                    throw IOException("$file from $peer does not match its index")
                }
            }
        }
    }

    /** Whether the process still lives that made this folder, whose name ends in its id. */
    internal fun isInWork(folder: File): Boolean = File("/proc/${folder.name.substringAfterLast('-')}").exists()

    /** Drops every entry of a game that is gone or was replaced. */
    fun forget(context: Context, packageName: String) {
        root(context).listFiles { file -> isEntryName(file.name) && file.name.substringBeforeLast('-') == packageName }
            ?.forEach { it.deleteRecursively() }
    }

    /** Keeps the [KEEP] most recently used entries. */
    private fun evict(root: File, keep: File) {
        val entries = root.listFiles { file -> file.isDirectory && isEntryName(file.name) }.orEmpty()
        if (entries.size <= KEEP) {
            return
        }
        entries.filter { it != keep }
            .sortedBy { it.lastModified() }
            .take(entries.size - KEEP)
            .forEach { it.deleteRecursively() }
    }

    internal fun sha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(64 * 1024)
            while (true) {
                val read = input.read(buffer)
                if (read < 0) {
                    break
                }
                digest.update(buffer, 0, read)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it.toInt() and 0xFF) }
    }

    /**
     * Whether `uid` may read this store: this install, or a package signed with
     * its key. Compared by package (the caller's uid may hold several), as
     * [peers] compares them.
     */
    internal fun trusts(context: Context, uid: Int): Boolean {
        if (uid == Process.myUid()) {
            return true
        }
        val manager = context.packageManager
        return manager.getPackagesForUid(uid).orEmpty().any { caller ->
            manager.checkSignatures(context.packageName, caller) == PackageManager.SIGNATURE_MATCH
        }
    }
}

/**
 * Serves this install's [GuestDexStore] entries to the other builds of the
 * container: `content://<applicationId>.dexstore/<entry>/<file>`, read only.
 *
 * It is exported without a permission and checks the caller's signature
 * itself: a signature permission has to be declared by every build that uses
 * it, and two builds signed with different keys (two machines' debug
 * key) that both declare one cannot be installed side by side. A caller signed
 * with another key gets a SecurityException, a name that is not an entry file
 * a FileNotFoundException; nothing outside the store can be named.
 *
 * It runs in its own process (`:dexstore`, see ArmbatApp), so a peer's read
 * starts neither this build's guest nor its log.
 */
open class GuestDexStoreProvider : ContentProvider() {

    override fun onCreate(): Boolean = true

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        val context = context ?: throw FileNotFoundException(uri.toString())
        if (!GuestDexStore.trusts(context, Binder.getCallingUid())) {
            throw SecurityException("dex store: caller ${Binder.getCallingUid()} is not signed like this build")
        }
        if (mode != "r") {
            throw SecurityException("dex store: read only")
        }
        val segments = uri.pathSegments
        if (segments.size != 2 || !GuestDexStore.isEntryName(segments[0]) || !GuestDexStore.isEntryFile(segments[1])) {
            throw FileNotFoundException(uri.toString())
        }
        val file = File(File(storeRoot(context), segments[0]), segments[1])
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
    }

    /** The folder served; a test points it elsewhere to stand for another install. */
    internal open fun storeRoot(context: Context): File = GuestDexStore.root(context)

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        selection: String?,
        selectionArgs: Array<out String>?,
        sortOrder: String?,
    ): Cursor? = null

    override fun getType(uri: Uri): String? = null

    override fun insert(uri: Uri, values: ContentValues?): Uri? = throw UnsupportedOperationException("read only")

    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int =
        throw UnsupportedOperationException("read only")

    override fun update(uri: Uri, values: ContentValues?, selection: String?, selectionArgs: Array<out String>?): Int =
        throw UnsupportedOperationException("read only")
}
