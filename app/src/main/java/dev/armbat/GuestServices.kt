// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Binder
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import java.lang.reflect.Proxy
import java.util.concurrent.Executor

/**
 * The archive's own services, run in this process.
 *
 * An archive is not installed, so the platform has no record of the services
 * its manifest declares: startService answers null and bindService false for
 * an intent that names one. A player that binds its playback service from its
 * activity's onCreate and finishes when that fails (Xmp's PlayerActivity) never
 * gets a screen. The service class is already in the archive's dex in this
 * process, so it is hosted here, as activities are.
 *
 * The lifecycle follows the platform's: every call returns at once and the
 * service's callbacks run later on the main thread, in the order the calls
 * were made. A service is created by the first start or by a bind with
 * BIND_AUTO_CREATE; every start is one onStartCommand; onBind runs once per
 * distinct intent (Intent.filterEquals) and its binder is handed to every
 * connection of that intent for the service's whole life; onUnbind runs when
 * the last connection of an intent leaves, and onRebind on the next one if
 * onUnbind asked for it; onDestroy runs once the service is neither started
 * nor bound.
 *
 * Service talks to the platform through its activity manager field: stopSelf
 * and startForeground are calls on it. The service is given a proxy of that
 * interface instead, which ends the service here on stopServiceToken, keeps
 * its foreground state in [foreground] and answers every other call with a
 * default. The container's own foreground service already keeps the process
 * at the importance a playing app has.
 */
internal class GuestServices(
    /** The archive's component an intent names, or null if it is not the archive's. */
    private val resolve: (Intent) -> ComponentName?,
    /** A new, attached, not yet created instance of the archive's service. */
    private val create: (ComponentName, IBinder, Any?) -> Service,
    /** Runs on the main thread when the last running service was destroyed. */
    private val idle: () -> Unit = {},
    /** Which services are in the foreground, and their notifications. */
    val foreground: GuestForeground = GuestForeground(),
) {
    private class Binding(val intent: Intent) {
        var binder: IBinder? = null
        var rebind = false

        /** onBind or onRebind ran and onUnbind did not yet. */
        var bound = false
        val clients = mutableListOf<Client>()
    }

    /** One bindService; [keeps]: with BIND_AUTO_CREATE, which alone keeps a service that is not started. */
    private class Client(
        val intent: Intent,
        val connection: ServiceConnection,
        val keeps: Boolean,
        val executor: Executor?,
        /** The key [connection] had in [connections]; another one after an unbind. */
        val life: Any,
    )

    private class Running(val component: ComponentName, val service: Service, val token: IBinder) {
        var started = false
        var lastStartId = 0
        val bindings = mutableListOf<Binding>()
    }

    // Starts sent and not yet applied: a stop with an older start id is ignored.
    private val sent = java.util.concurrent.ConcurrentHashMap<ComponentName, Int>()

    private val main = Handler(Looper.getMainLooper())

    // Main thread only.
    private val running = HashMap<ComponentName, Running>()
    private val waiting = HashMap<ComponentName, MutableList<Client>>()

    // Connections this host owns, so unbindService knows synchronously that a
    // connection is not the platform's (the platform throws for one it never saw).
    private val connections = java.util.Collections.synchronizedMap(
        java.util.IdentityHashMap<ServiceConnection, Any>(),
    )

    private val activityManager: Any? by lazy {
        runCatching {
            val type = Class.forName("android.app.IActivityManager")
            Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { proxy, method, args ->
                when (method.name) {
                    "stopServiceToken" -> stopToken(args[1] as IBinder?, args[2] as Int)
                    "setServiceForeground" ->
                        foreground.set(args[0] as ComponentName, args[2] as Int, args[3] as Notification?, args[4] as Int)
                    "equals" -> proxy === args?.getOrNull(0)
                    "hashCode" -> System.identityHashCode(proxy)
                    "toString" -> "GuestServices.activityManager"
                    else -> defaultValue(method.returnType)
                }
            }
        }.onFailure { ArmbatLog.w(TAG, "service: no activity manager proxy: $it") }.getOrNull()
    }

    /**
     * Context.startService for the archive; null when the intent is not the
     * archive's. [promised]: startForegroundService, which says the service
     * will be in the foreground soon.
     */
    fun start(intent: Intent, promised: Boolean = false): ComponentName? {
        val component = resolve(intent) ?: return null
        if (promised) {
            foreground.promise(component)
        }
        val delivered = Intent(intent).setComponent(component)
        ArmbatLog.i(TAG, "service: start ${component.className}")
        sent.merge(component, 1, Int::plus)
        main.post {
            sent.computeIfPresent(component) { _, count -> if (count > 1) count - 1 else null }
            val record = ensure(component) ?: return@post
            record.started = true
            record.lastStartId++
            runCatching {
                record.service.onStartCommand(delivered, 0, record.lastStartId)
            }.onFailure { ArmbatLog.e(TAG, "service ${component.className} onStartCommand", it) }
        }
        return component
    }

    /**
     * Context.stopService for the archive; null when the intent is not the
     * archive's. The answer is true: the request is applied in order on the main
     * thread, after any start that is still queued.
     */
    fun stop(intent: Intent): Boolean? {
        val component = resolve(intent) ?: return null
        main.post {
            val record = running[component] ?: return@post
            ArmbatLog.i(TAG, "service: stop ${component.className}")
            record.started = false
            release(record)
        }
        return true
    }

    /**
     * Context.bindService for the archive; null when the intent is not the
     * archive's. [executor] is the one bindService's Executor forms pass.
     */
    fun bind(intent: Intent, connection: ServiceConnection, flags: Int, executor: Executor? = null): Boolean? {
        val component = resolve(intent) ?: return null
        val delivered = Intent(intent).setComponent(component)
        val life = synchronized(connections) { connections.getOrPut(connection) { Any() } }
        // Its callbacks run on [executor] instead of the main thread, as the platform runs them.
        val client = Client(delivered, connection, (flags and Context.BIND_AUTO_CREATE) != 0, executor, life)
        ArmbatLog.i(TAG, "service: bind ${component.className} flags=0x${flags.toString(16)}")
        main.post {
            val record = running[component]
                ?: if ((flags and Context.BIND_AUTO_CREATE) != 0) ensure(component) else null
            if (record == null) {
                // A bind without BIND_AUTO_CREATE waits for the service to be
                // started by someone else, as on the platform.
                waiting.getOrPut(component) { mutableListOf() }.add(client)
                return@post
            }
            connect(record, client)
        }
        return true
    }

    /** Whether [connection] is bound to one of the archive's services here. */
    fun owns(connection: ServiceConnection): Boolean = connection in connections

    /** Context.unbindService; false when the connection is not one of the archive's. */
    fun unbind(connection: ServiceConnection): Boolean {
        connections.remove(connection) ?: return false
        main.post {
            waiting.values.forEach { list -> list.removeAll { it.connection === connection } }
            for (record in running.values.toList()) {
                var changed = false
                for (binding in record.bindings) {
                    // The platform takes every bind of the connection away.
                    if (!binding.clients.removeAll { it.connection === connection }) continue
                    changed = true
                    if (binding.clients.isEmpty()) unbound(record, binding)
                }
                if (changed) release(record)
            }
        }
        return true
    }

    private fun unbound(record: Running, binding: Binding) {
        if (!binding.bound) return
        binding.bound = false
        binding.rebind = runCatching { record.service.onUnbind(binding.intent) }
            .onFailure { ArmbatLog.e(TAG, "service ${record.component.className} onUnbind", it) }
            .getOrDefault(false)
    }

    private fun ensure(component: ComponentName): Running? {
        running[component]?.let { return it }
        val token = Binder()
        val record = runCatching {
            Running(component, create(component, token, activityManager), token)
        }.onFailure { ArmbatLog.e(TAG, "service ${component.className}: create", it) }.getOrNull()
            ?: return null
        running[component] = record
        runCatching { record.service.onCreate() }
            .onFailure { ArmbatLog.e(TAG, "service ${component.className} onCreate", it) }
        ArmbatLog.i(TAG, "service: created ${component.className}")
        waiting.remove(component)?.forEach { connect(record, it) }
        return record
    }

    private fun connect(record: Running, client: Client) {
        val intent = client.intent
        var binding = record.bindings.firstOrNull { it.intent.filterEquals(intent) }
        if (binding == null) {
            binding = Binding(intent)
            binding.bound = true
            record.bindings.add(binding)
            binding.binder = runCatching { record.service.onBind(intent) }
                .onFailure { ArmbatLog.e(TAG, "service ${record.component.className} onBind", it) }
                .getOrNull()
        } else if (binding.clients.isEmpty() && binding.rebind) {
            binding.rebind = false
            binding.bound = true
            runCatching { record.service.onRebind(intent) }
                .onFailure { ArmbatLog.e(TAG, "service ${record.component.className} onRebind", it) }
        }
        val binder = binding.binder
        // A connection that has this binder already is not told again.
        val known = binder != null && binding.clients.any { it.connection === client.connection }
        binding.clients.add(client)
        if (known) {
            return
        }
        ArmbatLog.i(TAG, "service: connected ${record.component.className} binder=${binder != null}")
        val component = record.component
        tell(client, component) {
            if (binder != null) {
                it.onServiceConnected(component, binder)
            } else {
                it.onNullBinding(component)
            }
        }
    }

    /** Calls [client] where it asked to be called, unless it was unbound meanwhile. */
    private fun tell(client: Client, component: ComponentName, call: (ServiceConnection) -> Unit) {
        val deliver = Runnable {
            if (connections[client.connection] === client.life) {
                runCatching { call(client.connection) }
                    .onFailure { ArmbatLog.e(TAG, "service ${component.className}: connection", it) }
            }
        }
        client.executor?.execute(deliver) ?: deliver.run()
    }

    /** onDestroy once the service is neither started nor bound. */
    private fun release(record: Running) {
        if (running[record.component] !== record || record.started ||
            record.bindings.any { binding -> binding.clients.any { it.keeps } }
        ) {
            return
        }
        running.remove(record.component)
        for (binding in record.bindings) {
            for (client in binding.clients) {
                tell(client, record.component) {
                    it.onServiceDisconnected(record.component)
                    it.onBindingDied(record.component)
                }
            }
            unbound(record, binding)
        }
        runCatching { record.service.onDestroy() }
            .onFailure { ArmbatLog.e(TAG, "service ${record.component.className} onDestroy", it) }
        foreground.ended(record.component)
        ArmbatLog.i(TAG, "service: destroyed ${record.component.className}")
        if (running.isEmpty()) {
            idle()
        }
    }

    /**
     * Service.stopSelf / stopSelfResult: the platform ignores a stop whose start
     * id is not the latest one (a newer start is still pending for the service).
     */
    private fun stopToken(token: IBinder?, startId: Int): Boolean {
        fun ends(record: Running) = startId < 0 || startId == record.lastStartId && !sent.containsKey(record.component)
        // In its turn after the starts sent before it, as a phone delivers them. [said]: the caller was told that it ends.
        fun send(said: Boolean) = main.post {
            val record = running.values.firstOrNull { it.token === token } ?: return@post
            if (said || ends(record)) {
                ArmbatLog.i(TAG, "service: stopSelf ${record.component.className}")
                record.started = false
                release(record)
            }
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            val record = running.values.firstOrNull { it.token === token }
            return record != null && ends(record) && send(said = true)
        }
        return send(said = false)
    }

    private fun defaultValue(type: Class<*>): Any? = when (type) {
        java.lang.Boolean.TYPE -> false
        java.lang.Integer.TYPE -> 0
        java.lang.Long.TYPE -> 0L
        java.lang.Float.TYPE -> 0f
        java.lang.Double.TYPE -> 0.0
        java.lang.Short.TYPE -> 0.toShort()
        java.lang.Byte.TYPE -> 0.toByte()
        java.lang.Character.TYPE -> 0.toChar()
        else -> null
    }

    private companion object {
        const val TAG = "Armbat"
    }
}
