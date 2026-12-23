// Modified for Throwback32: a staged dex, or each classesN.dex of a staged jar or apk, gets GuestDex's rewrite as a patch dex ahead of it on the class path (GuestDex.rewriteDynamic), and GuestInMemoryDexClassLoader stages a guest's in-memory dex the same way; patchesOf gives GuestDexFiles the rewrites of a dex the guest opened as a DexFile.
package dev.armbat

import android.content.Context
import android.system.Os
import android.system.OsConstants
import dalvik.system.DexClassLoader
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.security.MessageDigest
import java.util.zip.ZipFile

/**
 * A DexClassLoader used by guest code on current Android releases.
 *
 * Android 14 and later reject a DEX/JAR/APK that is writable when ART opens it.
 * Older SDKs commonly download a JAR into Context.getCacheDir() and immediately
 * hand that path to DexClassLoader without clearing its write bit. Guest cache
 * paths are intentionally on shared storage in Armbat, so ART rejects them.
 *
 * Stage regular-file dex-path entries into Armbat's private code cache, mark the
 * copies read-only, and leave the guest's original cache file untouched. This
 * both meets ART's requirement and lets the guest SDK continue updating or
 * deleting its original download later.
 */
class GuestDexClassLoader(
    dexPath: String,
    optimizedDirectory: String?,
    librarySearchPath: String?,
    parent: ClassLoader?,
) : DexClassLoader(
    GuestDexRuntime.stageDexPath(dexPath),
    optimizedDirectory,
    librarySearchPath,
    parent,
)

/**
 * What guest code gets for `new InMemoryDexClassLoader(...)`, where
 * [GuestDex] can substitute it (only where the code never names the
 * platform type otherwise: that class is final, so this is a DexClassLoader
 * and has to be used as a plain ClassLoader).
 *
 * The dex never passed through the launch-time rewrite. Its buffers are
 * staged as files like a DexClassLoader's, with their rewrite ahead of them
 * on the class path ([GuestDexRuntime.stageBuffers]). The three constructors
 * take the platform's arguments, so the rewritten call sites match.
 */
class GuestInMemoryDexClassLoader : DexClassLoader {
    constructor(dexBuffer: ByteBuffer, parent: ClassLoader?) :
        super(GuestDexRuntime.stageBuffers(arrayOf(dexBuffer)), null, null, parent)

    constructor(dexBuffers: Array<ByteBuffer>, parent: ClassLoader?) :
        super(GuestDexRuntime.stageBuffers(dexBuffers), null, null, parent)

    constructor(dexBuffers: Array<ByteBuffer>, librarySearchPath: String?, parent: ClassLoader?) :
        super(GuestDexRuntime.stageBuffers(dexBuffers), null, librarySearchPath, parent)
}

/** Host-side state and staging for [GuestDexClassLoader]. */
internal object GuestDexRuntime {
    @Volatile
    private var hostContext: Context? = null

    private val lock = Any()

    fun initialize(context: Context) {
        hostContext = context.applicationContext
    }

    fun stageDexPath(dexPath: String): String {
        val context = hostContext
            ?: throw IllegalStateException("Armbat DEX runtime was not initialized")
        val entries = dexPath.split(File.pathSeparatorChar)
        val root = File(context.codeCacheDir, "guest-dex")
        if (!root.isDirectory && !root.mkdirs() && !root.isDirectory) {
            throw IOException("Cannot create Armbat DEX cache: ${root.absolutePath}")
        }
        return synchronized(lock) {
            entries.joinToString(File.pathSeparator) { entry ->
                if (entry.isEmpty()) {
                    entry
                } else {
                    val staged = stageEntry(File(entry), root)
                    // The loader takes a class from the first entry that
                    // defines it, so the patches shadow the original.
                    (patchesFor(staged, root) + staged)
                        .joinToString(File.pathSeparator) { it.absolutePath }
                }
            }
        }
    }

    /**
     * A class path for dex buffers: each buffer staged as a read-only file,
     * its rewrite ([patchFor]) first.
     */
    fun stageBuffers(buffers: Array<ByteBuffer>): String {
        val context = hostContext
            ?: throw IllegalStateException("Armbat DEX runtime was not initialized")
        val root = File(context.codeCacheDir, "guest-dex")
        if (!root.isDirectory && !root.mkdirs() && !root.isDirectory) {
            throw IOException("Cannot create Armbat DEX cache: ${root.absolutePath}")
        }
        return synchronized(lock) {
            buffers.joinToString(File.pathSeparator) { buffer ->
                // duplicate(): the guest keeps its buffer's position.
                val bytes = ByteArray(buffer.remaining())
                buffer.duplicate().get(bytes)
                val staged = stageBytes(bytes, root)
                (patchesFor(staged, root) + staged).joinToString(File.pathSeparator) { it.absolutePath }
            }
        }
    }

    /**
     * The rewrites of a dex, jar or apk the guest opened itself as a DexFile
     * ([GuestDexFiles]), staged like a DexClassLoader's path entry; the
     * guest's own file is only read.
     */
    fun patchesOf(source: File): List<File> {
        val context = hostContext
            ?: throw IllegalStateException("Armbat DEX runtime was not initialized")
        val root = File(context.codeCacheDir, "guest-dex")
        if (!root.isDirectory && !root.mkdirs() && !root.isDirectory) {
            throw IOException("Cannot create Armbat DEX cache: ${root.absolutePath}")
        }
        return synchronized(lock) { patchesFor(stageEntry(source, root), root) }
    }

    /**
     * The rewrites of a staged dex, or of each classesN.dex in a staged jar or
     * apk (Picsart loads assets/ads_dex.jar, ES File Explorer a plugin jar).
     * A file that is neither, or whose rewrite fails, gets none.
     */
    private fun patchesFor(staged: File, root: File): List<File> {
        if (!staged.isFile) {
            return emptyList()
        }
        val magic = staged.inputStream().use { it.readNBytes(4) }
        val dexFiles = when {
            isDex(magic) -> listOf(staged)
            magic.contentEquals(ZIP_MAGIC) -> runCatching {
                ZipFile(staged).use { zip ->
                    zip.entries().asSequence()
                        .filter { CLASSES_DEX.matches(it.name) }
                        .sortedBy { it.name.removePrefix("classes").removeSuffix(".dex").toIntOrNull() ?: 1 }
                        .map { entry -> stageBytes(zip.getInputStream(entry).use { it.readBytes() }, root) }
                        .toList()
                }
            }.onFailure {
                ArmbatLog.w("Armbat", "dynamic dex: cannot read ${staged.name}: $it")
            }.getOrDefault(emptyList())
            else -> emptyList()
        }
        val patches = dexFiles.map { dex ->
            runCatching { GuestDex.rewriteDynamic(dex) }
                .onFailure { ArmbatLog.w("Armbat", "dynamic dex rewrite failed for ${dex.name}: $it") }
                .getOrNull()
        }
        // Of several, a later one's patch must not hide an earlier dex's class
        // of the same name, so the dex files up to the last patch go between.
        val last = patches.indexOfLast { it != null }
        return patches.take(last + 1).flatMapIndexed { index, patch -> listOfNotNull(patch, dexFiles[index].takeIf { index < last }) }
    }

    private fun stageBytes(bytes: ByteArray, root: File): File {
        val source = File.createTempFile("memory-", ".dex", root)
        try {
            source.writeBytes(bytes)
            return stageEntry(source, root)
        } finally {
            source.delete()
        }
    }

    private val ZIP_MAGIC = byteArrayOf(0x50, 0x4b, 0x03, 0x04)
    private val CLASSES_DEX = Regex("classes\\d*\\.dex")

    // What GuestDexStore takes in a file name.
    private val EXTENSION = Regex("[A-Za-z0-9]{1,10}")

    private fun isDex(bytes: ByteArray): Boolean =
        bytes.size >= 4 && bytes[0] == 'd'.code.toByte() && bytes[1] == 'e'.code.toByte() &&
            bytes[2] == 'x'.code.toByte() && bytes[3] == '\n'.code.toByte()

    private fun stageEntry(source: File, root: File): File {
        // Keep directories and missing entries as-is. DexClassLoader accepts
        // directories on its path, and preserving missing paths leaves ART to
        // produce its normal diagnostic rather than hiding the original error.
        if (!source.isFile) return source.absoluteFile

        val temporary = File.createTempFile("stage-", ".tmp", root)
        try {
            source.inputStream().use { input ->
                FileOutputStream(temporary).use { output ->
                    // Match Android's recommended DCL sequence: open the new
                    // file, remove its write bit, then write through the already
                    // open descriptor so no writable DEX ever exists on disk.
                    if (!temporary.setReadOnly()) {
                        throw IOException("Cannot make staged DEX read-only: ${temporary.absolutePath}")
                    }
                    input.copyTo(output)
                    output.fd.sync()
                }
            }
            val digest = sha256(temporary)
            val extension = source.extension
                .takeIf { EXTENSION.matches(it) }
                ?.let { ".$it" } ?: ".dex"
            val destination = File(root, "$digest$extension")

            if (destination.isFile && sha256(destination) != digest) {
                // The filename is content-addressed; a mismatch means a stale
                // or altered cached copy, so don't hand it to ART.
                if (!destination.delete()) {
                    throw IOException("Cannot replace altered staged DEX: ${destination.absolutePath}")
                }
            }
            if (!destination.isFile && !temporary.renameTo(destination) && !destination.isFile) {
                throw IOException("Cannot publish staged DEX: ${destination.absolutePath}")
            }
            temporary.delete()

            // If a correct content-addressed file already existed, verify it
            // above, then repair its mode before allowing ART to open it.
            requireReadOnly(destination)
            ArmbatLog.i(
                "Armbat",
                "staged dynamic dex: ${source.absolutePath} -> ${destination.absolutePath}",
            )
            return destination
        } catch (error: Throwable) {
            temporary.delete()
            throw error
        }
    }

    private fun requireReadOnly(file: File) {
        if (!file.setReadOnly()) {
            throw IOException("Cannot make staged DEX read-only: ${file.absolutePath}")
        }
        // File.canWrite() is affected by superuser capabilities. ART's check
        // is about the file's actual mode bits, so inspect those directly.
        val writeMask = OsConstants.S_IWUSR or OsConstants.S_IWGRP or OsConstants.S_IWOTH
        if (Os.stat(file.absolutePath).st_mode and writeMask != 0) {
            throw SecurityException("Staged DEX is still writable: ${file.absolutePath}")
        }
    }

    private fun sha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(DEFAULT_BUFFER_SIZE)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                if (count > 0) digest.update(buffer, 0, count)
            }
        }
        val bytes = digest.digest()
        return buildString(bytes.size * 2) {
            for (byte in bytes) {
                append("%02x".format(byte.toInt() and 0xff))
            }
        }
    }
}
