// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.os.Build
import androidx.annotation.RequiresApi
import java.io.File
import java.io.RandomAccessFile

/**
 * Where a guest's System.load and Runtime.load of a file path land.
 *
 * The container maps every ARMv7 library of the archive at launch, and runs
 * a library's JNI_OnLoad when the guest's Java side loads it (see
 * GuestLauncher.GuestClassLoader.findLibrary). That hook only sees
 * System.loadLibrary(name). An archive that names the file instead never
 * reaches it, so the library's JNI_OnLoad never runs. The host runtime cannot
 * load the 32-bit file either:
 * - Netflix calls System.load(nativeLibraryDir + "/libnetflixmp_jni.so") and
 *   stops with "Native libraries are missing!" when it throws.
 * - Instagram's SoLoader System.loads libscrambler.so by path. libscrambler
 *   fills its string table in JNI_OnLoad, so Scrambler::getString answers
 *   NULL, and libstrings' getSignatureString dies in strlen(NULL).
 *
 * A file named like one of the archive's libraries is that library. The
 * container already mapped it, so only its JNI_OnLoad is left to run, as for
 * System.loadLibrary. When launch could not open the archive's copy (a packed
 * game keeps the real one elsewhere), the file at the path is opened.
 *
 * Any other ARMv7 file is a library the archive brought along some other
 * way: Facebook (katana) unpacks a superpack (assets/lib/libs.spk.xz) to its
 * own folder and System.loads libbreakpad.so and the rest from there. The
 * container loads it into the guest (GuestNatives.loadGuestFile). A file that
 * is not ARMv7 (an arm64 library, a missing path) goes to the platform
 * unchanged, which also gives it the platform's own error.
 *
 * [GuestDex] redirects the archive's call sites here. System.load keeps its
 * prototype. Runtime.load takes the receiver first.
 */
object GuestLibraries {

    private const val TAG = "Armbat"

    /**
     * The file names of the archive's ARMv7 libraries (`libfoo.so`), set at
     * launch. Empty before that, and for an archive without libraries.
     */
    @Volatile
    var archive: Set<String> = emptySet()

    @JvmStatic
    fun load(path: String) {
        if (!archiveLoad(path) && !guestFileLoad(path)) {
            System.load(path)
        }
    }

    @JvmStatic
    fun load(runtime: Runtime, path: String) {
        if (!archiveLoad(path) && !guestFileLoad(path)) {
            runtime.load(path)
        }
    }

    /**
     * Runs the archive's JNI_OnLoad when [path] names one of its libraries.
     * False when it does not, and the platform loads the file. The basename
     * decides: [INFERENCE] a guest that extracts a library itself (SoLoader)
     * extracts the archive's own copy, under the same name. The container gets
     * the whole path for a library it has not opened yet.
     */
    private fun archiveLoad(path: String): Boolean {
        val file = path.substringAfterLast('/')
        if (file !in archive) {
            return false
        }
        ArmbatLog.i(TAG, "launch: guest System.load($path) is the archive's $file")
        GuestNatives.libraryLoaded(path, requester())
        return true
    }

    /**
     * Loads [path] into the guest when it is an ARMv7 file. False when it is
     * not, and the platform loads the file. A file the container cannot load
     * fails the way the platform fails one: [UnsatisfiedLinkError].
     */
    private fun guestFileLoad(path: String): Boolean {
        if (!isArmElf(File(path))) {
            return false
        }
        ArmbatLog.i(TAG, "launch: guest System.load($path) is an ARMv7 file")
        GuestNatives.loadGuestFile(path, requester())?.let { throw UnsatisfiedLinkError(it) }
        return true
    }

    /**
     * The class loader the library now being loaded is loaded for: that of the
     * class that asked for it, whose classes the library's JNI_OnLoad finds on
     * a device. Null when nobody but the container and the platform is on the
     * stack, and on Android 13 and older, which cannot walk it; the archive's
     * own loader serves then.
     *
     * Netflix hides the classes libe272.so registers its methods on in an
     * encrypted dex with a loader of its own. A class of that dex asks the
     * loader above it (the archive's, here) for the library's path with
     * findLibrary, then System.loads it.
     */
    internal fun requester(): ClassLoader? = if (Build.VERSION.SDK_INT < 34) null else walkToRequester()

    /**
     * The first class on the stack that is neither the container's nor the
     * platform's. An archive's loader that hands findLibrary on to the
     * archive's own loader is passed over: it answers for somebody else.
     */
    @RequiresApi(34)
    internal fun walkToRequester(): ClassLoader? {
        val passed = setOf(GuestLibraries::class.java.classLoader, Any::class.java.classLoader)
        return StackWalker.getInstance(StackWalker.Option.RETAIN_CLASS_REFERENCE).walk { frames ->
            frames.filter { it.methodName != "findLibrary" && it.declaringClass.classLoader !in passed }
                .findFirst().map { it.declaringClass.classLoader }.orElse(null)
        }
    }

    /**
     * Whether [file] starts with the header of a 32-bit little-endian ARM ELF
     * file: the magic, ELFCLASS32, ELFDATA2LSB and e_machine EM_ARM (40).
     * False for anything shorter or unreadable.
     */
    @JvmStatic
    fun isArmElf(file: File): Boolean {
        val header = ByteArray(20)
        val read = runCatching {
            RandomAccessFile(file, "r").use { input ->
                var total = 0
                while (total < header.size) {
                    val count = input.read(header, total, header.size - total)
                    if (count < 0) break
                    total += count
                }
                total
            }
        }.getOrDefault(0)
        if (read < header.size) {
            return false
        }
        val machine = (header[18].toInt() and 0xff) or ((header[19].toInt() and 0xff) shl 8)
        return header[0] == 0x7f.toByte() && header[1] == 'E'.code.toByte() &&
            header[2] == 'L'.code.toByte() && header[3] == 'F'.code.toByte() &&
            header[4] == 1.toByte() && header[5] == 1.toByte() && machine == 40
    }
}
