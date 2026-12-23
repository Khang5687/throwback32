// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.res.Resources
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.drawable.Icon
import android.os.Build.VERSION_CODES
import java.util.concurrent.ConcurrentHashMap

/**
 * Where a guest's NotificationManager.notify and cancel(int) land.
 *
 * An application that targets below 26 posts notifications without a channel,
 * and the platform puts them in the "Miscellaneous" channel it keeps for such
 * applications only. The guest's NotificationManager is the container's, and
 * the container targets 36, so the platform has no default channel for it and
 * drops the notification ("No Channel found ... channelId=null"; Netflix,
 * target 25, in the top-50 sweep). 36 of the top-50 archives target below 26
 * and post notifications.
 *
 * The default channel's id ("miscellaneous") is reserved, so the container
 * keeps a channel of its own under the platform's label and gives a
 * channel-less notification from such an archive that channel. A newer archive
 * gets the platform's answer: without a channel, nothing is shown.
 *
 * An icon given as a resource id names the archive's package, which the
 * notification shade looks up among the installed ones and does not find; such
 * icons (the small and large one, the actions') are drawn here and posted as
 * bitmaps.
 *
 * The archive's notifications and the container's share one package, so an
 * archive that uses the id of the container's own foreground notification
 * ([GuestService]) would replace it, Close button included; that id is posted
 * under a tag.
 *
 * [GuestDex] redirects the archive's call sites here, the receiver first.
 */
object GuestNotifications {

    private const val TAG = "Armbat"
    internal const val DEFAULT_CHANNEL = "armbat_miscellaneous"

    // GuestService's notification id, and the tag an archive's own of that
    // number goes under.
    private const val CONTAINER_ID = 1
    internal const val ARCHIVE_TAG = "archive"

    @Volatile
    private var warned = false

    // The archive's icons by resource id: a progress notification is posted
    // many times a second with the same one.
    private val icons = ConcurrentHashMap<Int, Icon>()

    private fun tag(id: Int): String? = if (id == CONTAINER_ID) ARCHIVE_TAG else null

    @JvmStatic
    fun cancel(manager: NotificationManager, id: Int) {
        manager.cancel(tag(id), id)
    }

    @JvmStatic
    fun cancel(manager: NotificationManager, tag: String?, id: Int) {
        manager.cancel(tag ?: tag(id), id)
    }

    @JvmStatic
    fun notify(manager: NotificationManager, id: Int, notification: Notification) {
        manager.notify(tag(id), id, withChannel(manager, withIcons(notification)))
    }

    @JvmStatic
    fun notify(manager: NotificationManager, tag: String?, id: Int, notification: Notification) {
        manager.notify(tag ?: tag(id), id, withChannel(manager, withIcons(notification)))
    }

    private fun withIcons(notification: Notification): Notification {
        replace(notification, "mSmallIcon", notification.smallIcon)
        replace(notification, "mLargeIcon", notification.getLargeIcon())
        notification.actions?.forEach { action -> action?.let { replace(it, "mIcon", it.getIcon()) } }
        return notification
    }

    /** Puts a bitmap of the archive's [icon] into [field] of [target]; the platform has no setter for it. */
    private fun replace(target: Any, field: String, icon: Icon?) {
        if (icon == null || icon.type != Icon.TYPE_RESOURCE) {
            return
        }
        // An action built from a bare id has no package at all: the shade
        // takes the poster's, which here is the container.
        val owner = icon.resPackage
        if (owner.isNotEmpty() && owner != GuestProcess.guestPackage) {
            return
        }
        val archive = GuestReceivers.application ?: return
        val id = icon.resId
        if (id == 0) {
            return
        }
        try {
            val drawn = icons[id] ?: drawn(archive, id)?.also { icons[id] = it } ?: return
            GuestReflection.getDeclaredField(target.javaClass, field).apply { isAccessible = true }.set(target, drawn)
        } catch (error: Exception) {
            if (reported.add(id)) {
                ArmbatLog.w(TAG, "notifications: icon 0x${id.toString(16)} not drawn: $error")
            }
        }
    }

    private val reported = ConcurrentHashMap.newKeySet<Int>()

    private fun drawn(archive: android.content.Context, id: Int): Icon? {
        val drawable = archive.resources.getDrawable(id, archive.theme) ?: return null
        val usual = (ICON_DP * archive.resources.displayMetrics.density).toInt().coerceAtLeast(1)
        fun side(size: Int) = if (size > 0) size.coerceAtMost(usual * 4) else usual
        val bitmap = Bitmap.createBitmap(
            side(drawable.intrinsicWidth),
            side(drawable.intrinsicHeight),
            Bitmap.Config.ARGB_8888,
        )
        drawable.setBounds(0, 0, bitmap.width, bitmap.height)
        drawable.draw(Canvas(bitmap))
        return Icon.createWithBitmap(bitmap)
    }

    // A status bar icon's size, for a drawable that has none of its own.
    private const val ICON_DP = 24f

    private fun withChannel(manager: NotificationManager, notification: Notification): Notification {
        val target = GuestAlarms.targetSdk
        if (target !in 1 until VERSION_CODES.O || notification.channelId != null) {
            return notification
        }
        try {
            if (manager.getNotificationChannel(DEFAULT_CHANNEL) == null) {
                manager.createNotificationChannel(
                    NotificationChannel(DEFAULT_CHANNEL, label(), NotificationManager.IMPORTANCE_DEFAULT),
                )
            }
            // Notification has no public setter for its channel; the field is
            // what Notification.Builder.setChannelId writes.
            GuestLauncher.field(notification, "mChannelId", DEFAULT_CHANNEL)
        } catch (error: ReflectiveOperationException) {
            if (!warned) {
                warned = true
                ArmbatLog.w(TAG, "notifications: no channel for a pre-26 notification: $error")
            }
        }
        return notification
    }

    /** The platform's own name for the default channel, in the device's language. */
    private fun label(): CharSequence {
        val system = Resources.getSystem()
        val id = system.getIdentifier("default_notification_channel_label", "string", "android")
        return if (id != 0) system.getText(id) else "Miscellaneous"
    }
}
