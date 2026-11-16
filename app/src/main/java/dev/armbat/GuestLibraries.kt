// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

/**
 * Where a guest's System.load and Runtime.load of a file path land.
 *
 * The container maps every ARMv7 library of the archive at launch, and runs
 * a library's JNI_OnLoad when the guest's Java side loads it (see
 * GuestLauncher.GuestClassLoader.findLibrary). That hook only sees
 * System.loadLibrary(name). An archive that names the file instead never
 * reaches it, so the library's JNI_OnLoad never runs. The host runtime cannot
 * load the 32-bit file either:
 * - Netflix calls System.load(nativeLibraryDir + "/libnetflixmp_jni.so"), a
 *   guest-only path, and stops with "Native libraries are missing!".
 * - Instagram's SoLoader extracts libscrambler.so and System.loads the copy.
 *   libscrambler fills its string table in JNI_OnLoad, so
 *   Scrambler::getString answers NULL, and libstrings' getSignatureString
 *   dies in strlen(NULL).
 *
 * A file named like one of the archive's libraries is that library. The
 * container already mapped it, so only its JNI_OnLoad is left to run, as for
 * System.loadLibrary. Any other file goes to the platform unchanged.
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
        if (!archiveLoad(path)) {
            System.load(path)
        }
    }

    @JvmStatic
    fun load(runtime: Runtime, path: String) {
        if (!archiveLoad(path)) {
            runtime.load(path)
        }
    }

    /**
     * Runs the archive's JNI_OnLoad when [path] names one of its libraries.
     * False when it does not, and the platform loads the file. The basename
     * alone decides: [INFERENCE] a guest that extracts a library itself (SoLoader)
     * extracts the archive's own copy, under the same name.
     */
    private fun archiveLoad(path: String): Boolean {
        val file = path.substringAfterLast('/')
        if (file !in archive) {
            return false
        }
        ArmbatLog.i(TAG, "launch: guest System.load($path) is the archive's $file")
        GuestNatives.libraryLoaded(file)
        return true
    }
}
