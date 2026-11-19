// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import dalvik.system.DexFile
import java.io.File
import java.util.WeakHashMap

/**
 * Class lookups on a dex the guest opened itself as a DexFile.
 *
 * Some archives keep most of their code in a dex they unpack at run time,
 * open with DexFile.loadDex and serve from a class loader of their own:
 * Facebook Lite's dextricks unpacks assets/secondary-program-dex-jars and
 * asks DexFile.loadClassBinaryName for each class. No DexClassLoader is
 * built for that dex, so [GuestDexClassLoader] never rewrites it, its
 * framework calls reach the platform as the container's, and Facebook Lite's
 * PendingIntent.getBroadcast without a mutability flag threw in its
 * Application.onCreate (the container targets S+, the archive does not).
 *
 * [GuestDex] moves the guest's DexFile.loadClass/loadClassBinaryName calls
 * here; the loader that makes them is in the archive's own dex, which the
 * launch rewrites. The DexFile's rewrite ([GuestDexRuntime.patchesOf]) is
 * opened once per DexFile and asked first, as a class path puts a patch
 * ahead of the dex it shadows. A class the rewrite leaves alone, or every
 * class when there is no rewrite, comes from the guest's DexFile as before.
 */
@Suppress("DEPRECATION")
object GuestDexFiles {
    private const val TAG = "Armbat"

    /** Each guest DexFile's opened patches; identity keys, dropped with the DexFile. */
    private val patches = WeakHashMap<DexFile, List<DexFile>>()

    @JvmStatic
    fun loadClass(dex: DexFile, name: String, loader: ClassLoader?): Class<*>? =
        fromPatches(dex, name, loader) ?: dex.loadClass(name, loader)

    /**
     * The platform's hidden form takes a binary name (slashes). The public
     * loadClass turns dots into slashes and calls it, so a binary name passes
     * through unchanged; the class load errors it would add to `suppressed`
     * only annotate the caller's ClassNotFoundException and are not added.
     */
    @JvmStatic
    fun loadClassBinaryName(
        dex: DexFile,
        name: String,
        loader: ClassLoader?,
        @Suppress("UNUSED_PARAMETER") suppressed: MutableList<Throwable>?,
    ): Class<*>? = loadClass(dex, name, loader)

    /** The two-argument form of releases before Android 7; the guest picks it by version. */
    @JvmStatic
    fun loadClassBinaryName(dex: DexFile, name: String, loader: ClassLoader?): Class<*>? =
        loadClass(dex, name, loader)

    private fun fromPatches(dex: DexFile, name: String, loader: ClassLoader?): Class<*>? {
        for (patch in patchesOf(dex)) {
            patch.loadClass(name, loader)?.let { return it }
        }
        return null
    }

    /**
     * Opened under the lock: two threads opening the same rewrite would hand
     * one loader the same class from two DexFiles.
     */
    private fun patchesOf(dex: DexFile): List<DexFile> = synchronized(patches) {
        patches.getOrPut(dex) {
            runCatching {
                val source = dex.name?.let(::File)?.takeIf { it.isFile }
                    ?: return@runCatching emptyList()
                GuestDexRuntime.patchesOf(source).map { DexFile(it.absolutePath) }.also {
                    if (it.isNotEmpty()) {
                        ArmbatLog.i(TAG, "guest DexFile ${source.absolutePath}: ${it.size} rewrite(s) ahead of it")
                    }
                }
            }.onFailure {
                ArmbatLog.w(TAG, "guest DexFile ${dex.name}: no rewrite, its classes load as they are: $it")
            }.getOrDefault(emptyList())
        }
    }
}
