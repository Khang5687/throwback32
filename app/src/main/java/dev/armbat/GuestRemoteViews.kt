// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.os.Parcel
import android.util.SizeF
import android.widget.RemoteViews

/**
 * The RemoteViews a guest builds. [GuestDex] turns every `new RemoteViews(...)`
 * in the archive into one of these, as it does with DexClassLoader.
 *
 * `RemoteViews(String, int)` resolves the package it is given: the process's
 * Application when the names match, else a package context from the device,
 * which has never heard of the archive and throws "No such package". Shadow
 * Fight 3's notification plugin builds one from `context.getPackageName()` and
 * shows "unrecoverable error" when it throws. The archive's own package is
 * given to the platform as the container's, which is the package the views
 * belong to in this process.
 *
 * The layout such views name is in the archive, not in the container's APK,
 * and the system's notification shade inflates a posted notification's views
 * from the container's APK. A layout it cannot inflate is a "bad notification",
 * which the system answers by killing the posting app. So the notification
 * builder drops the archive's views ([setCustomContentView] and the rest) and
 * the notification shows its plain title and text instead.
 */
class GuestRemoteViews : RemoteViews {
    /** Whether the views name a layout from the archive's own package. */
    val fromArchive: Boolean

    constructor(packageName: String?, layoutId: Int) :
        super(platformPackage(packageName), layoutId) {
        fromArchive = isArchive(packageName)
    }

    constructor(packageName: String, layoutId: Int, viewId: Int) :
        super(if (isArchive(packageName)) BuildConfig.APPLICATION_ID else packageName, layoutId, viewId) {
        fromArchive = isArchive(packageName)
    }

    constructor(landscape: RemoteViews, portrait: RemoteViews) : super(landscape, portrait) {
        fromArchive = isFromArchive(landscape) || isFromArchive(portrait)
    }

    constructor(remoteViews: Map<SizeF, RemoteViews>) : super(remoteViews) {
        fromArchive = remoteViews.values.any { isFromArchive(it) }
    }

    constructor(source: RemoteViews) : super(source) {
        fromArchive = isFromArchive(source)
    }

    constructor(parcel: Parcel) : super(parcel) {
        fromArchive = false
    }

    // Drawn by the guest itself: no layout is named.
    @androidx.annotation.RequiresApi(35)
    constructor(drawInstructions: RemoteViews.DrawInstructions) : super(drawInstructions) {
        fromArchive = false
    }

    companion object {
        private fun isArchive(packageName: String?): Boolean =
            packageName != null && GuestProcess.guestPackage.isNotEmpty() &&
                packageName == GuestProcess.guestPackage

        private fun platformPackage(packageName: String?): String? =
            if (isArchive(packageName)) BuildConfig.APPLICATION_ID else packageName

        private fun isFromArchive(views: RemoteViews?): Boolean =
            (views as? GuestRemoteViews)?.fromArchive == true

        private fun kept(views: RemoteViews?, setter: String): Boolean {
            if (!isFromArchive(views)) {
                return true
            }
            ArmbatLog.i("Armbat", "notification: $setter with the archive's layout dropped; plain title and text shown")
            return false
        }

        @JvmStatic
        fun setCustomContentView(builder: Notification.Builder, views: RemoteViews?): Notification.Builder =
            if (kept(views, "setCustomContentView")) builder.setCustomContentView(views) else builder

        @JvmStatic
        fun setCustomBigContentView(builder: Notification.Builder, views: RemoteViews?): Notification.Builder =
            if (kept(views, "setCustomBigContentView")) builder.setCustomBigContentView(views) else builder

        @JvmStatic
        fun setCustomHeadsUpContentView(builder: Notification.Builder, views: RemoteViews?): Notification.Builder =
            if (kept(views, "setCustomHeadsUpContentView")) {
                builder.setCustomHeadsUpContentView(views)
            } else {
                builder
            }

        @Suppress("DEPRECATION")
        @JvmStatic
        fun setContent(builder: Notification.Builder, views: RemoteViews?): Notification.Builder =
            if (kept(views, "setContent")) builder.setContent(views) else builder
    }
}
