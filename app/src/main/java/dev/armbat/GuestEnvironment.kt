// Modified for Throwback32: isExternalStorageManager answers for the guest's own storage view, the same grant its storage permissions are answered from.
package dev.armbat

import java.io.File

/**
 * The shared-storage view a guest gets.
 *
 * An archive asks the platform for the external storage root and then builds
 * its own paths from it: `.../Android/obb/<package>/main.<n>.obb` for expansion
 * files, `.../Android/data/<package>/...` for its external files. On a device
 * that root is the real `/storage/emulated/0`, where those paths belong to no
 * application (and are unreadable on a current release). The container keeps a
 * guest's tree under its own [GuestStorage.root], so the root handed to the
 * guest is that one -- the same place its `getExternalFilesDir` and `getObbDir`
 * already point at.
 *
 * [GuestDex] redirects the corresponding `Environment` calls here.
 */
object GuestEnvironment {

    @JvmStatic
    fun getExternalStorageDirectory(): File = GuestStorage.root()

    @JvmStatic
    fun getExternalStoragePublicDirectory(type: String): File = File(GuestStorage.root(), type)

    /**
     * "All files access" for the guest's storage view. Everything the guest
     * sees as external storage is the container's tree, and the guest can
     * read and write all of it whenever the tree is usable: the container's
     * own grant, or a debug build's private tree. The guest's storage
     * permissions are answered from the same thing
     * (GuestLauncher.grantedByAllFiles), so an app that checks both gets one
     * answer. The platform's answer was the container's grant alone: false on
     * a debug build's private tree, and VLC then sent the user to Settings to
     * give the container all files access.
     */
    @JvmStatic
    fun isExternalStorageManager(): Boolean = GuestStorage.isAvailable()

    /** Every path the guest reaches through its storage view is in the tree. */
    @JvmStatic
    @Suppress("UNUSED_PARAMETER")
    fun isExternalStorageManager(path: File): Boolean = GuestStorage.isAvailable()
}
