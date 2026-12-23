// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkInfo
import android.os.Handler
import android.os.Looper
import android.os.Messenger
import java.lang.reflect.InvocationHandler
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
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
 *  - ConnectivityManager answers as in flight mode ([connectivity]);
 *  - its Java sockets and name lookups fail ([GuestOfflineOs], in libcore's Os);
 *  - its native ones fail in the guest kernel ([GuestNatives.setNetworkOff]);
 *  - its WebViews load nothing from the network ([refusesWebView]).
 * Loopback keeps working, as it does in flight mode.
 *
 * The root module's games are apps of their own, so there the module uses
 * Android's firewall for one app (module/ksu/offline.sh, [RootModule.setOffline]).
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

    fun stored(context: Context, packageName: String): Boolean =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(packageName, false)

    /** Keeps the choice for [packageName]'s next start; the default is not stored. */
    fun store(context: Context, packageName: String, offline: Boolean) {
        val edit = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
        if (offline) edit.putBoolean(packageName, true) else edit.remove(packageName)
        edit.apply()
    }

    /** Takes the choice stored for [packageName] for this run, before any of its code runs. */
    fun start(context: Context, packageName: String) {
        val offline = stored(context, packageName)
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
    internal fun wrap(type: Class<*>, service: Any): Any =
        Proxy.newProxyInstance(type.classLoader, arrayOf(type), Connectivity(service))

    // A callback the platform's service calls into nowhere: a phone without a
    // network has nothing to report, while the request itself stays a real one
    // that the game can take back.
    private val nowhere by lazy { Messenger(Handler(Looper.getMainLooper()) { true }) }

    private class Connectivity(private val service: Any) : InvocationHandler {
        override fun invoke(proxy: Any, method: Method, args: Array<Any?>?): Any? {
            if (on) {
                when (method.name) {
                    "getActiveNetwork", "getActiveNetworkForUid",
                    "getActiveNetworkInfo", "getActiveNetworkInfoForUid", "getNetworkInfoForUid",
                    "getNetworkForType", "getNetworkCapabilities",
                    "getActiveLinkProperties", "getLinkProperties", "getLinkPropertiesForType",
                    // The caller drops the answer; the PendingIntent is never sent.
                    "pendingRequestForNetwork", "pendingListenForNetwork",
                    -> return null
                    "getAllNetworks" -> return emptyArray<Network>()
                    "isDefaultNetworkActive" -> return false
                    "getNetworkInfo" -> return (call(method, args) as? NetworkInfo)?.let(::disconnected)
                    "getAllNetworkInfo" ->
                        return (call(method, args) as? Array<*>)?.map { disconnected(it as NetworkInfo) }?.toTypedArray()
                    "requestNetwork", "listenForNetwork" ->
                        args?.forEachIndexed { index, value -> if (value is Messenger) args[index] = nowhere }
                }
            }
            return call(method, args)
        }

        private fun call(method: Method, args: Array<Any?>?): Any? = try {
            if (args == null) method.invoke(service) else method.invoke(service, *args)
        } catch (error: InvocationTargetException) {
            throw error.targetException
        }
    }

    @Suppress("DEPRECATION")
    private fun disconnected(info: NetworkInfo): NetworkInfo =
        NetworkInfo(info.type, info.subtype, info.typeName, info.subtypeName).apply {
            setDetailedState(NetworkInfo.DetailedState.DISCONNECTED, null, null)
        }
}
