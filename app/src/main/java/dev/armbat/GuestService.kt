// Modified for Throwback32: start() runs at launch, before any guest code, and whenForeground holds the guest's first code back until startForeground ran (or a timeout); the notification carries the app's own name.
// Also: onBind no longer hands slot processes the archive's content providers; onBind runs on the main thread, which a guest can hold, so slots ask GuestProviderBroker instead.
package dev.armbat

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper

/**
 * Keeps the process in the foreground for as long as a guest runs.
 *
 * A guest is a whole application with its own threads, its own window surface
 * and its own GL context, but to the platform it is just one process that
 * belongs to this activity. The moment the activity is covered -- the player
 * switches to another app for a second, the launcher comes up, the screen is
 * locked -- the process becomes a cached one, and a cached process that holds
 * several hundred megabytes is the first thing both the platform and the OEM's
 * memory manager kill. A game must not be destroyed because its window is
 * behind another one, so the work is announced as foreground work.
 *
 * Nothing here talks to the guest: the service exists only to give the process
 * the importance a running application has.
 */
class GuestService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        val manager = getSystemService(NotificationManager::class.java)
        val channel = NotificationChannel(
            CHANNEL,
            getString(R.string.guest_channel_name),
            NotificationManager.IMPORTANCE_LOW,
        )
        channel.setShowBadge(false)
        channel.lockscreenVisibility = Notification.VISIBILITY_SECRET
        manager.createNotificationChannel(channel)
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val notification = Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_guest)
            .setContentTitle(getString(R.string.app_name))
            .setContentText(getString(R.string.guest_notification_text))
            .setOngoing(true)
            .setShowWhen(false)
            .addAction(closeAction())
            .build()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            startForeground(ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
        } else {
            startForeground(ID, notification)
        }
        foreground = true
        release("in the foreground")
        // A network game finds its peers through group-addressed frames, and the
        // Wi-Fi chipset drops those while no multicast lock is held: the guest
        // binds its port and broadcasts, and nothing ever comes back. The lock
        // follows the guest's lifetime, not the activity's.
        if (multicast == null) {
            val wifi = applicationContext.getSystemService(WifiManager::class.java)
            try {
                multicast = wifi?.createMulticastLock("armbat-lan")?.apply {
                    setReferenceCounted(false)
                    acquire()
                }
            } catch (_: SecurityException) {
                // Losing peer discovery need not cost the game its process.
                ArmbatLog.w("Armbat", "guest service: Wi-Fi multicast lock refused")
            }
        }
        // A guest cannot be resumed after the process is gone: restarting the
        // service alone would leave a notification for an application that is
        // no longer running.
        return START_NOT_STICKY
    }

    /**
     * The action that closes the running application from the shade.
     *
     * A guest has no window of its own that the platform could put a button on,
     * and its process cannot outlive the guest world inside it, so the request
     * is handed to the launcher's activity: the task comes forward, the session
     * is torn down there, and a player who was in the library gets it back in a
     * fresh process (see [MainActivity.closeGuest]). The action carries no icon: current system UI
     * does not draw one and the label is all a player sees.
     */
    private fun closeAction(): Notification.Action {
        val intent = Intent(this, MainActivity::class.java)
            .setAction(MainActivity.ACTION_CLOSE)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        val pending = PendingIntent.getActivity(
            this,
            CLOSE_REQUEST,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        return Notification.Action.Builder(
            null,
            getString(R.string.guest_notification_close),
            pending,
        ).build()
    }

    /**
     * The player swiped the game away. Its activity ends the process; only a
     * process without a game is left here. The platform makes one to hand over
     * this call again when the old process ended before it took it.
     */
    override fun onTaskRemoved(rootIntent: Intent?) {
        if (!requested) {
            stopSelf()
        }
    }

    override fun onDestroy() {
        multicast?.let { lock ->
            if (lock.isHeld) {
                lock.release()
            }
        }
        multicast = null
        foreground = false
        super.onDestroy()
    }

    private var multicast: WifiManager.MulticastLock? = null

    companion object {
        private const val CHANNEL = "guest"
        private const val ID = 1
        private const val CLOSE_REQUEST = 1

        /**
         * How long a guest's first code waits for startForeground. The
         * platform ends the process 10 s after startForegroundService (5 s
         * before Android 14) when startForeground never came; the service's
         * create and start messages only wait behind what the main thread is
         * already doing, so this is a bound for a fault, not a normal wait.
         */
        internal const val FOREGROUND_WAIT_MS = 3_000L

        // Main thread only: onStartCommand, onDestroy, start, stop and
        // whenForeground all run there.
        private var foreground = false
        private var requested = false
        private val waiting = ArrayList<Runnable>()
        private val main by lazy { Handler(Looper.getMainLooper()) }

        /**
         * Asks for the service. Called on the main thread at launch, before
         * the archive's native world is built: the platform then creates and
         * starts the service while that worker runs, so startForeground has
         * happened before any guest code can hold the main thread.
         */
        fun start(context: Context) {
            val intent = Intent(context, GuestService::class.java)
            try {
                context.startForegroundService(intent)
                requested = true
            } catch (error: IllegalStateException) {
                // Starting a foreground service from the background is refused;
                // the guest runs anyway, it just loses the protection.
                ArmbatLog.w("Armbat", "guest service not started: ${error.message}")
            }
        }

        /**
         * Runs [action] on the main thread once the service is in the
         * foreground. The guest's Application and first activity run on the
         * main thread, and a guest can hold it for good (Skype waits there for
         * its audio thread). The service's onStartCommand is a message on that
         * same thread, so a service still on its way at that point never calls
         * startForeground, and the platform ends the whole process for it.
         * [action] is posted, never run inside onStartCommand: the platform
         * also times the service's own callbacks.
         */
        fun whenForeground(action: Runnable) {
            if (foreground || !requested) {
                action.run()
                return
            }
            waiting += action
            main.postDelayed({ release("not in the foreground after $FOREGROUND_WAIT_MS ms") }, FOREGROUND_WAIT_MS)
        }

        // Each held action runs once, whichever of startForeground and the
        // timeout comes first.
        private fun release(why: String) {
            if (waiting.isEmpty()) {
                return
            }
            ArmbatLog.i("Armbat", "guest service $why: starting the guest")
            val ready = ArrayList(waiting)
            waiting.clear()
            ready.forEach { main.post(it) }
        }

        fun stop(context: Context) {
            // A guest held back for the service is not started once the
            // container gave the guest up.
            requested = false
            waiting.clear()
            context.stopService(Intent(context, GuestService::class.java))
        }
    }
}
