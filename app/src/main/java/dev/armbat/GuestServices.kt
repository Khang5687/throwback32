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
        val connections = mutableListOf<ServiceConnection>()
    }

    private class Running(val component: ComponentName, val service: Service, val token: IBinder) {
        var started = false
        var lastStartId = 0
        val bindings = mutableListOf<Binding>()
    }

    private val main = Handler(Looper.getMainLooper())

    // Main thread only.
    private val running = HashMap<ComponentName, Running>()
    private val waiting = HashMap<ComponentName, MutableList<Pair<Intent, ServiceConnection>>>()

    // Connections this host owns, so unbindService knows synchronously that a
    // connection is not the platform's (the platform throws for one it never saw).
    private val connections = java.util.Collections.synchronizedSet(
        java.util.Collections.newSetFromMap(java.util.IdentityHashMap<ServiceConnection, Boolean>()),
    )

    // The Executor a connection was bound with, when it gave one: its callbacks
    // run there instead of on the main thread, as the platform runs them.
    private val executors = java.util.Collections.synchronizedMap(
        java.util.IdentityHashMap<ServiceConnection, Executor>(),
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
        main.post {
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
        connections.add(connection)
        if (executor != null) {
            executors[connection] = executor
        }
        ArmbatLog.i(TAG, "service: bind ${component.className} flags=0x${flags.toString(16)}")
        main.post {
            val record = running[component]
                ?: if ((flags and Context.BIND_AUTO_CREATE) != 0) ensure(component) else null
            if (record == null) {
                // A bind without BIND_AUTO_CREATE waits for the service to be
                // started by someone else, as on the platform.
                waiting.getOrPut(component) { mutableListOf() }.add(delivered to connection)
                return@post
            }
            connect(record, delivered, connection)
        }
        return true
    }

    /** Whether [connection] is bound to one of the archive's services here. */
    fun owns(connection: ServiceConnection): Boolean = connection in connections

    /** Context.unbindService; false when the connection is not one of the archive's. */
    fun unbind(connection: ServiceConnection): Boolean {
        if (!connections.remove(connection)) {
            return false
        }
        executors.remove(connection)
        main.post {
            waiting.values.forEach { list -> list.removeAll { it.second === connection } }
            for (record in running.values.toList()) {
                var changed = false
                for (binding in record.bindings) {
                    if (!binding.connections.remove(connection)) continue
                    changed = true
                    if (binding.connections.isEmpty()) {
                        binding.rebind = runCatching {
                            record.service.onUnbind(binding.intent)
                        }.onFailure {
                            ArmbatLog.e(TAG, "service ${record.component.className} onUnbind", it)
                        }.getOrDefault(false)
                    }
                }
                if (changed) release(record)
            }
        }
        return true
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
        waiting.remove(component)?.forEach { (intent, connection) -> connect(record, intent, connection) }
        return record
    }

    private fun connect(record: Running, intent: Intent, connection: ServiceConnection) {
        if (connection !in connections) {
            return
        }
        var binding = record.bindings.firstOrNull { it.intent.filterEquals(intent) }
        if (binding == null) {
            binding = Binding(intent)
            record.bindings.add(binding)
            binding.binder = runCatching { record.service.onBind(intent) }
                .onFailure { ArmbatLog.e(TAG, "service ${record.component.className} onBind", it) }
                .getOrNull()
        } else if (binding.connections.isEmpty() && binding.rebind) {
            binding.rebind = false
            runCatching { record.service.onRebind(intent) }
                .onFailure { ArmbatLog.e(TAG, "service ${record.component.className} onRebind", it) }
        }
        binding.connections.add(connection)
        val binder = binding.binder
        ArmbatLog.i(TAG, "service: connected ${record.component.className} binder=${binder != null}")
        val component = record.component
        val deliver = {
            runCatching {
                if (binder != null) {
                    connection.onServiceConnected(component, binder)
                } else {
                    connection.onNullBinding(component)
                }
            }.onFailure { ArmbatLog.e(TAG, "service ${component.className}: connection", it) }
        }
        val executor = executors[connection]
        if (executor != null) {
            executor.execute { deliver() }
        } else {
            deliver()
        }
    }

    /** onDestroy once the service is neither started nor bound. */
    private fun release(record: Running) {
        if (record.started || record.bindings.any { it.connections.isNotEmpty() }) {
            return
        }
        running.remove(record.component)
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
        val apply = {
            val record = running.values.firstOrNull { it.token === token }
            if (record == null || (startId >= 0 && startId != record.lastStartId)) {
                false
            } else {
                ArmbatLog.i(TAG, "service: stopSelf ${record.component.className}")
                record.started = false
                main.post { release(record) }
                true
            }
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            return apply()
        }
        main.post { apply() }
        return true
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
