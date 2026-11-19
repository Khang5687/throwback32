// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File

/**
 * The split APKs of a split install (an Android App Bundle install: a base APK
 * plus config splits such as `config.armeabi_v7a.apk` and asset packs).
 *
 * The library keeps the base where a single archive lives, `<stem>.apk`, and
 * its splits next to it in `<stem>.splits/`. The library lists files only, so
 * the folder never shows up as an application of its own, and every place that
 * has the base path finds the splits from it: the resource table, the native
 * libraries, the guest's ApplicationInfo and the native container.
 */
object ApkSplits {
    /** The folder that holds the splits of [apkPath]. */
    fun directory(apkPath: String): File {
        val apk = File(apkPath)
        return File(apk.parentFile, apk.nameWithoutExtension + ".splits")
    }

    /**
     * The splits of [apkPath], sorted by split name as the platform orders
     * splitNames and splitSourceDirs; empty for a single archive. By name, not
     * by path: PlayCore finds a split with a binary search of splitNames, and
     * path order differs once one name is another's prefix followed by a
     * character below '.' (`abc-x.apk` sorts before `abc.apk`).
     */
    fun paths(apkPath: String): List<String> =
        directory(apkPath)
            .listFiles { file -> file.isFile && file.extension.equals("apk", true) }
            ?.sortedBy { it.nameWithoutExtension }
            ?.map { it.absolutePath }
            ?: emptyList()

    /** Base plus splits: every APK of the install, base first. */
    fun all(apkPath: String): List<String> = listOf(apkPath) + paths(apkPath)

    /**
     * Fills the split fields of an ApplicationInfo that describes [apkPath], or
     * clears them for a single archive. Code that opens its own APK files
     * rather than going through an AssetManager reads splitSourceDirs; a copy
     * of the container's ApplicationInfo would carry the container's splits.
     *
     * A bundle tool names each file after its split (`config.armeabi_v7a.apk`
     * is split `config.armeabi_v7a`), so the file name stands in for the
     * manifest's `split` attribute.
     */
    fun applyTo(info: android.content.pm.ApplicationInfo, apkPath: String) {
        val paths = paths(apkPath)
        if (paths.isEmpty()) {
            info.splitSourceDirs = null
            info.splitPublicSourceDirs = null
            info.splitNames = null
            return
        }
        info.splitSourceDirs = paths.toTypedArray()
        info.splitPublicSourceDirs = paths.toTypedArray()
        info.splitNames = paths.map { File(it).nameWithoutExtension }.toTypedArray()
    }
}
