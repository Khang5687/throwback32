// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.net.ConnectivityManager
import java.lang.reflect.Proxy

/**
 * "Play offline": one game sees a phone without a network, the phone keeps its own.
 *
 * Some old games ask a server that is gone, or answers no longer, and wait for
 * it for ever. The same games have an offline path, taken when the phone has no
 * network: Asphalt 8 3.9.0 hangs after its age question while
 * ConnectivityManager says "connected", and Epic Citadel starts by itself when
 * it does not. The user switches it per game on the game's details screen; it is
 * off by default, because a first start often still downloads the game's data.
 *
 * The game hears "no network" and has none:
 *  - ConnectivityManager answers as in flight mode ([connectivity], [OfflineNetwork]);
 *  - its Java sockets and name lookups fail ([GuestOfflineOs], in libcore's Os);
 *  - its native ones fail in the guest kernel ([GuestNatives.setNetworkOff]);
 *  - its WebViews load nothing from the network ([refusesWebView]).
 * Loopback keeps working, as it does in flight mode.
 *
 * The root module's games are apps of their own, so there the module uses
 * Android's firewall for one app (module/ksu/offline.sh, [RootModule.setOffline])
 * and the same [OfflineNetwork].
 */
internal object GuestOffline {
    private const val TAG = "Armbat"
    private const val PREFS = "armbat.offline"

    /** The guest of this process plays offline. */
    @Volatile
    @JvmStatic
    var on = false
        private set

    // The requests this application makes itself (updates, "does it work")
    // while an offline game waits behind the library: the same process.
    private val own = ThreadLocal<Boolean>()

    // Swapped by tests, which have no native library.
    internal var native: (Boolean) -> Unit = { GuestNatives.setNetworkOff(it) }

    /** Whether [packageName] starts without a network. */
    internal fun decide(context: Context, packageName: String, versionCode: Long): TestedSettings.Decision {
        val picked = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val own = if (picked.contains(packageName)) picked.getBoolean(packageName, false) else null
        return TestedSettings.decide(context, TestedSetting.OFFLINE, packageName, versionCode, own)
    }

    /** Keeps the player's choice for [packageName]'s next start; off too, because he picked it. */
    fun store(context: Context, packageName: String, offline: Boolean) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean(packageName, offline).apply()
    }

    /** Settles it for [packageName]'s run, before any of its code runs. */
    internal fun start(context: Context, packageName: String, versionCode: Long): TestedSettings.Decision {
        val decided = decide(context, packageName, versionCode)
        follow(packageName, decided.on)
        return decided
    }

    /** The same in a slot process, which takes what the game's main process settled. */
    fun follow(packageName: String, offline: Boolean) {
        set(offline)
        if (offline) {
            ArmbatLog.i(TAG, "offline: $packageName plays without a network (its details screen)")
        }
    }

    /** No guest, no guest rule: a launch that failed leaves the process to the library. */
    fun end() = set(false)

    private fun set(offline: Boolean) {
        if (offline == on) {
            return
        }
        on = offline
        native(offline)
        runCatching { GuestOfflineOs.install(offline) }
            .onFailure { ArmbatLog.w(TAG, "offline: the game's Java code still reaches the network: $it") }
    }

    /** Runs a request of this application itself, which the guest's rule does not cover. */
    inline fun <T> ourselves(request: () -> T): T {
        val before = own.get()
        own.set(true)
        try {
            return request()
        } finally {
            if (before == null) own.remove() else own.set(before)
        }
    }

    /** Whether a network call on this thread is refused. */
    @JvmStatic
    fun refuses(): Boolean = on && own.get() == null

    /**
     * Whether [permission] is a new WebView asking if it may load from the
     * network: Chromium's AwSettings blocks every network load of a WebView
     * whose context answers "no" for INTERNET. The game's own question keeps
     * its true answer.
     */
    fun refusesWebView(permission: String?): Boolean =
        on && permission == android.Manifest.permission.INTERNET &&
            Throwable().stackTrace.any { it.className == "android.webkit.WebView" }

    /**
     * [manager] with its service answering as in flight mode while [on]. It is
     * the one the platform caches for the container's context, so the service is
     * wrapped in place, once ([GuestAppOps.install] does the same).
     */
    fun connectivity(manager: ConnectivityManager): ConnectivityManager {
        if (!on) {
            return manager
        }
        runCatching {
            val field = GuestReflection.getDeclaredField(ConnectivityManager::class.java, "mService")
                .apply { isAccessible = true }
            val service = field.get(manager) ?: return manager
            if (!Proxy.isProxyClass(service.javaClass)) {
                field.set(manager, wrap(field.type, service))
            }
        }.onFailure { ArmbatLog.w(TAG, "offline: the game still hears of the phone's network: $it") }
        return manager
    }

    /** A [type] (IConnectivityManager) proxy over [service]. */
    internal fun wrap(type: Class<*>, service: Any): Any = OfflineNetwork.wrap(type, service) { on }
}
