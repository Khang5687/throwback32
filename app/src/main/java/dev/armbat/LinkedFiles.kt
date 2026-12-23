// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.file.Files

/**
 * Makes this process find a game's expansion files that are still where the
 * user picked them ([ObbLinks]): the guest's native code by its own calls,
 * and all Java code by the calls Android's file classes make
 * (runtime/include/armbat/linked_files.h).
 */
internal object LinkedFiles {
    private val library by lazy { System.loadLibrary("armbat_jni") }

    private var works: Boolean? = null

    private external fun use(folder: String, records: String)

    /** From now on [records] are files of [folder] in this process. */
    private fun use(folder: File, records: File) {
        library
        use(folder.path, records.path)
    }

    fun records(context: Context): File = File(context.filesDir, "linked-obb")

    /** Before code of [packageName] runs here, or when a file was linked for a game that runs. */
    fun start(context: Context, packageName: String) {
        if (!File(records(context), packageName).list().isNullOrEmpty()) {
            use(File(GuestStorage.root(), ObbLinks.FOLDER), records(context))
        }
    }

    /**
     * Whether it works on this phone. It changes the platform's own libraries
     * in memory, so it is tried once per process on a file of our own, with
     * the calls games make; without it an expansion file is copied first.
     */
    fun works(context: Context): Boolean = synchronized(this) {
        works ?: probe(File(context.codeCacheDir, "linked-probe")).also { works = it }
    }

    private fun probe(scratch: File): Boolean = try {
        scratch.deleteRecursively()
        val name = "main.1.$PROBE.obb"
        val records = File(scratch, "records")
        val folder = File(scratch, "obb/$PROBE").apply { mkdirs() }
        val picked = File(scratch, "picked").apply { writeText(PROBE) }
        val file = File(folder, name)
        ObbLinks(records, scratch)
            .add(PROBE, mapOf(name to GameLinks.Source(picked, null, picked.length(), picked.lastModified())))
        use(folder.parentFile!!, records)

        val found = file.isFile && file.exists() && file.canRead() && file.length() == picked.length() &&
            folder.list()?.toList() == listOf(name) && file.readText() == PROBE &&
            Files.size(file.toPath()) == picked.length()
        val written = try {
            RandomAccessFile(file, "rw").use { it.write(0) }
            true
        } catch (_: IOException) {
            false
        }
        val deleted = file.delete() && !file.exists()
        val kept = picked.isFile && picked.readText() == PROBE
        ArmbatLog.i("Armbat", "linked files: found $found, written $written, deleted $deleted, kept $kept")
        found && !written && deleted && kept
    } catch (error: IOException) {
        ArmbatLog.w("Armbat", "linked files: $error")
        false
    } catch (error: UnsatisfiedLinkError) {
        ArmbatLog.w("Armbat", "linked files: $error")
        false
    } finally {
        scratch.deleteRecursively()
    }

    private const val PROBE = "dev.armbat.probe"
}
