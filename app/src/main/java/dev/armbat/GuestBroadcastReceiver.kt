// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

/**
 * Where a guest's broadcast PendingIntent for its own package arrives: an
 * alarm, a notification action, a geofence or download callback.
 *
 * The platform will not make a PendingIntent that sends to the archive's
 * package, which the container's uid does not own, and would find no
 * receiver there if it did. GuestPendingIntents makes it for this receiver
 * instead, with the original intent inside, and [GuestReceivers] hands that to
 * the archive's receiver, or starts the archive's service for a service
 * PendingIntent, when the guest runs. Declared in the main process,
 * not exported: only the container's own PendingIntents reach it.
 */
class GuestBroadcastReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        GuestReceivers.fromPendingIntent(intent, this)
    }
}
