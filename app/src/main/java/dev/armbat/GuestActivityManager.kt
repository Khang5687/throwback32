// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.content.ComponentName
import android.content.Intent
import android.content.ServiceConnection
import android.os.IBinder
import android.os.IInterface
import android.os.Parcel
import java.lang.reflect.InvocationHandler
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
import java.lang.reflect.Proxy

/**
 * The archive's own services, whichever context binds them.
 *
 * [GuestLauncher.GuestContext] sends bindService, startService and
 * stopService for the archive's components to [GuestSlots] and
 * [GuestServices]. A guest can also reach the platform through a context
 * below that one: getBaseContext() answers a ContextImpl (the guest base, for
 * Chrome and TikTok), and a ContextWrapper built over it calls ContextImpl's
 * own bindService, which goes straight to the activity manager. The platform
 * has no record of the archive's services; when the device has the real app
 * installed it finds that app's service and refuses. Facebook's
 * SimpleLoginActivity bound its BlueService that way and died with "Not
 * allowed to bind to service", from "not exported from uid 10320".
 *
 * So this process's activity manager handle becomes a proxy. A bind, start or
 * stop whose intent names a component of the archive's package goes to the
 * same hosts the guest context uses; every other call goes to the platform
 * unchanged. A bind arrives here with the platform's dispatcher for the
 * connection (an IServiceConnection), not the connection: the hosts get a
 * connection that reports to that dispatcher, and the dispatcher calls the
 * guest's connection on its own handler or executor, as for any service.
 *
 * Two more calls name a package and mean the archive's:
 * - A PendingIntent made by code whose call site was not rewritten names the
 *   archive as its sender, and the platform refuses it ("getIntentSender()
 *   ... not allowed to send as package"; Facebook's ad library in Helix Jump
 *   fails every bidder token on it). It is made for the container, with the
 *   archive's own targets routed as [GuestPendingIntents] routes them.
 * - ActivityManager.clearApplicationUserData takes the package from a
 *   container context: the platform would wipe the container, every archive
 *   and save in its private folders included. It clears the archive's data
 *   and ends the process, which is what the caller gets on a phone.
 */
internal object GuestActivityManager {
    private const val TAG = "Armbat"
    private const val CONNECTION_DESCRIPTOR = "android.app.IServiceConnection"
    // IServiceConnection.connected(ComponentName, IBinder, boolean), its only method.
    private const val TRANSACTION_CONNECTED = IBinder.FIRST_CALL_TRANSACTION

    private class Route(val guestPackage: String, val slots: GuestSlots, val services: GuestServices)

    @Volatile
    private var route: Route? = null
    private var installed = false

    // By the dispatcher's binder: the platform keeps one dispatcher per
    // (context, connection), so a second bind of the same connection finds
    // the same entry, and unbindService finds it again.
    private val connections = java.util.Collections.synchronizedMap(java.util.IdentityHashMap<IBinder, Dispatched>())

    private val serviceConnectionType: Class<*>? by lazy {
        runCatching { Class.forName(CONNECTION_DESCRIPTOR) }.getOrNull()
    }

    /**
     * Routes this process's platform-level service calls for [guestPackage]
     * to [slots] and [services] from now on. The proxy is put in once per
     * process; a later call only changes where it routes.
     */
    @Synchronized
    fun install(guestPackage: String, slots: GuestSlots, services: GuestServices) {
        route = Route(guestPackage, slots, services)
        if (installed) {
            return
        }
        runCatching {
            val singleton = GuestReflection.getDeclaredField(ActivityManager::class.java, "IActivityManagerSingleton")
                .apply { isAccessible = true }
                .get(null) ?: error("no IActivityManagerSingleton")
            val instance = GuestReflection.getDeclaredField(Class.forName("android.util.Singleton"), "mInstance")
                .apply { isAccessible = true }
            // ActivityThread.attach asked for it before any of our code ran.
            val platform = instance.get(singleton) ?: error("no activity manager yet")
            val type = Class.forName("android.app.IActivityManager")
            instance.set(singleton, Proxy.newProxyInstance(type.classLoader, arrayOf(type), Handler(platform)))
        }.onSuccess {
            installed = true
            ArmbatLog.i(TAG, "activity manager: the archive's services are routed for every context")
        }.onFailure {
            ArmbatLog.w(TAG, "activity manager: not routed, a context below the guest's reaches the platform: $it")
        }
    }

    private class Handler(private val platform: Any) : InvocationHandler {
        override fun invoke(proxy: Any, method: Method, args: Array<Any?>?): Any? {
            val routed = route?.let { dispatch(it, method.name, args ?: emptyArray()) } ?: PASS
            if (routed !== PASS) {
                // A routed void call (updateServiceGroup) answers Unit.
                return routed.takeIf { it !== Unit }
            }
            return try {
                method.invoke(platform, *(args ?: emptyArray()))
            } catch (error: InvocationTargetException) {
                throw error.targetException
            }
        }
    }

    // A call this object leaves to the platform.
    private val PASS = Any()

    private fun dispatch(route: Route, name: String, args: Array<Any?>): Any? = when (name) {
        "bindService", "bindServiceInstance", "bindIsolatedService" -> bind(route, name, args)
        "unbindService" -> unbind(route, args)
        "updateServiceGroup" -> updateServiceGroup(route, args)
        "startService" -> start(route, args)
        "stopService" -> stop(route, args)
        "getIntentSenderWithFeature", "getIntentSender" -> {
            sendAsContainer(route.guestPackage, args)
            PASS
        }
        "clearApplicationUserData" -> clearData(route, args)
        else -> PASS
    }

    private fun guestIntent(route: Route, args: Array<Any?>): Intent? =
        (args.firstOrNull { it is Intent } as Intent?)?.takeIf { it.component?.packageName == route.guestPackage }

    private fun dispatcherIndex(args: Array<Any?>): Int {
        val type = serviceConnectionType ?: return -1
        return args.indexOfFirst { type.isInstance(it) }
    }

    /** bindService answers > 0 for a bind that went out, 0 for one that did not. */
    private fun bind(route: Route, name: String, args: Array<Any?>): Any? {
        val intent = guestIntent(route, args) ?: return PASS
        val at = dispatcherIndex(args)
        if (at < 0) {
            return PASS
        }
        val binder = (args[at] as IInterface).asBinder()
        val flags = (args.getOrNull(at + 1) as? Number)?.toInt() ?: return PASS
        // bindServiceInstance and bindIsolatedService carry the instance name
        // after the flags; bindService has the calling package there.
        val instanceName = if (name == "bindService") null else args.getOrNull(at + 2) as String?
        val connection = connections[binder] ?: Dispatched(binder)
        val bound = route.slots.bind(intent, connection, flags, null, instanceName)
            ?: route.services.bind(intent, connection, flags)
            ?: return PASS
        connections[binder] = connection
        ArmbatLog.i(TAG, "activity manager: $name ${intent.component?.className} routed (a context below the guest's)")
        return if (bound) 1 else 0
    }

    private fun unbind(route: Route, args: Array<Any?>): Any? {
        val binder = (args.getOrNull(0) as? IInterface)?.asBinder() ?: return PASS
        val connection = connections.remove(binder) ?: return PASS
        return route.slots.unbind(connection) || route.services.unbind(connection)
    }

    private fun updateServiceGroup(route: Route, args: Array<Any?>): Any? {
        val binder = (args.getOrNull(0) as? IInterface)?.asBinder() ?: return PASS
        val connection = connections[binder] ?: return PASS
        route.slots.updateServiceGroup(connection, args[1] as Int, args[2] as Int)
        return Unit
    }

    private fun start(route: Route, args: Array<Any?>): Any? {
        val intent = guestIntent(route, args) ?: return PASS
        val started = route.slots.start(intent) ?: route.services.start(intent) ?: return PASS
        ArmbatLog.i(TAG, "activity manager: startService ${started.className} routed (a context below the guest's)")
        return started
    }

    /** stopService answers 1 when a service was stopped, 0 when none ran. */
    private fun stop(route: Route, args: Array<Any?>): Any? {
        val intent = guestIntent(route, args) ?: return PASS
        val stopped = route.slots.stop(intent) ?: route.services.stop(intent) ?: return PASS
        return if (stopped) 1 else 0
    }

    /**
     * getIntentSender's type, sending package, intents and their types, put
     * right in [args] when the sender is the archive.
     */
    internal fun sendAsContainer(guestPackage: String, args: Array<Any?>) {
        val type = args.getOrNull(0) as? Int ?: return
        if (args.getOrNull(1) != guestPackage) {
            return
        }
        args[1] = BuildConfig.APPLICATION_ID
        val at = args.indexOfFirst { it is Array<*> && it.isArrayOf<Intent>() }
        if (at < 0) {
            return
        }
        @Suppress("UNCHECKED_CAST")
        val intents = (args[at] as Array<Intent>).copyOf()
        @Suppress("UNCHECKED_CAST")
        val types = (args.getOrNull(at + 1) as? Array<*>)?.takeIf { it.isArrayOf<String>() }?.copyOf() as Array<String?>?
        for (index in intents.indices) {
            val intent = intents[index]
            val routed = when (type) {
                SENDER_BROADCAST -> GuestReceivers.pendingIntent(guestPackage, intent)
                SENDER_ACTIVITY -> launcher(guestPackage, intent)
                // A service one stays the container's: only the caller of
                // PendingIntent.getService can make it a broadcast instead.
                else -> null
            } ?: continue
            intents[index] = routed
            types?.set(index, null)
        }
        args[at] = intents
        if (types != null) {
            args[at + 1] = types
        }
    }

    /** [intent] at the container's launcher with the archive to open, when it is for the archive itself. */
    internal fun launcher(guestPackage: String, intent: Intent): Intent? {
        if (intent.component?.packageName != guestPackage && intent.`package` != guestPackage) {
            return null
        }
        return Intent(Intent.ACTION_MAIN)
            .setClassName(BuildConfig.APPLICATION_ID, MainActivity::class.java.name)
            .putExtra("launch", guestPackage)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
    }

    private fun clearData(route: Route, args: Array<Any?>): Any? {
        val named = args.getOrNull(0)
        if (named != BuildConfig.APPLICATION_ID && named != route.guestPackage) {
            return PASS
        }
        val cleared = GuestStorage.clear(route.guestPackage)
        ArmbatLog.w(TAG, "activity manager: ${route.guestPackage} cleared its own data (complete=$cleared)")
        GuestProcess.killProcess(android.os.Process.myPid())
        return cleared
    }

    // ActivityManager.INTENT_SENDER_BROADCAST and INTENT_SENDER_ACTIVITY.
    private const val SENDER_BROADCAST = 1
    private const val SENDER_ACTIVITY = 2

    /**
     * The connection the hosts see for a platform dispatcher. Each callback
     * is the dispatcher's one call, connected(name, service, dead), as the
     * platform makes it: a binder means connected, null after a binder means
     * disconnected, null first means a null binding, dead means the binding
     * died. A plain transaction on the dispatcher's binder, which is local.
     */
    private class Dispatched(private val dispatcher: IBinder) : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, service: IBinder) = connected(name, service, false)

        override fun onServiceDisconnected(name: ComponentName) = connected(name, null, false)

        override fun onBindingDied(name: ComponentName) = connected(name, null, true)

        override fun onNullBinding(name: ComponentName) = connected(name, null, false)

        private fun connected(name: ComponentName, service: IBinder?, dead: Boolean) {
            val data = Parcel.obtain()
            try {
                data.writeInterfaceToken(CONNECTION_DESCRIPTOR)
                data.writeInt(1)
                name.writeToParcel(data, 0)
                data.writeStrongBinder(service)
                data.writeInt(if (dead) 1 else 0)
                dispatcher.transact(TRANSACTION_CONNECTED, data, null, IBinder.FLAG_ONEWAY)
            } catch (error: Exception) {
                ArmbatLog.w(TAG, "activity manager: connection callback for ${name.className} lost: $error")
            } finally {
                data.recycle()
            }
        }
    }
}
