// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.res.Resources
import android.os.Build.VERSION_CODES

/**
 * Where a guest's NotificationManager.notify lands.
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
 * [GuestDex] redirects the archive's call sites here, the receiver first.
 */
object GuestNotifications {

    private const val TAG = "Armbat"
    internal const val DEFAULT_CHANNEL = "armbat_miscellaneous"

    @Volatile
    private var warned = false

    @JvmStatic
    fun notify(manager: NotificationManager, id: Int, notification: Notification) {
        manager.notify(id, withChannel(manager, notification))
    }

    @JvmStatic
    fun notify(manager: NotificationManager, tag: String?, id: Int, notification: Notification) {
        manager.notify(tag, id, withChannel(manager, notification))
    }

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
