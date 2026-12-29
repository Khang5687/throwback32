// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.IBinder
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executor
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

/**
 * The process each of an archive's services declares, read from its manifest.
 *
 * The platform's archive parser has already expanded `android:process=":x"` to
 * `<package>:x` and given a service without one its application's process,
 * so a name is compared as it is.
 */
internal class GuestServiceProcesses private constructor(
    /** The process the archive's activities and Application run in. */
    val mainProcess: String,
    private val processes: Map<String, String>,
) {
    /** The process [className] runs in when that is not the main one, else null. */
    fun remoteProcess(className: String): String? =
        processes[className]?.takeIf { it != mainProcess }

    /** The process [className] runs in. */
    fun processOf(className: String): String = processes[className] ?: mainProcess

    companion object {
        fun read(context: Context, apkPath: String): GuestServiceProcesses {
            @Suppress("DEPRECATION")
            val info = runCatching {
                context.packageManager.getPackageArchiveInfo(apkPath, PackageManager.GET_SERVICES)
            }.getOrNull()
            val packageName = info?.packageName.orEmpty()
            val main = info?.applicationInfo?.processName ?: packageName
            val processes = HashMap<String, String>()
            for (service in info?.services.orEmpty()) {
                processes[service.name] = service.processName ?: main
                if ((service.flags and ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) {
                    ArmbatLog.i(TAG, "slots: ${service.name} is isolated; it runs in a normal slot")
                }
            }
            val remote = processes.values.filter { it != main }.toSortedSet()
            ArmbatLog.i(
                TAG,
                "slots: ${processes.size} services, main process $main" +
                    if (remote.isEmpty()) "" else ", other processes ${remote.joinToString(",")}",
            )
            return GuestServiceProcesses(main, processes)
        }

        private const val TAG = "Armbat"
    }
}

/**
 * The archive's services that declare a process of their own, each hosted in
 * one of the container's slot processes ([GuestSlotService]).
 *
 * The archive is not installed, so the platform knows none of its services,
 * and hosting them in this process (see [GuestServices]) is wrong for one that
 * the archive put elsewhere: a browser's content process has to be a process,
 * with its own copy of the engine. A guest process name gets the first free
 * slot and keeps it while any connection to it lives or one of its services
 * is started; the slot's process then boots the archive a second time and
 * runs the service there.
 *
 * Allocation lives in the archive's main process only. In a slot,
 * [ownProcess] names the guest process the slot hosts: a service of that
 * process is the slot's own (null here, so [GuestServices] takes it), and one
 * of any other process is refused.
 */
internal class GuestSlots(
    context: Context,
    private val apkPath: String,
    private val guestPackage: String,
    private val processes: GuestServiceProcesses,
    private val ownProcess: String?,
) {
    // Platform calls are made from the application context: the activity that
    // started the guest may be recreated while its services stay bound.
    private val platform: Context = context.applicationContext

    private class Slot(val index: Int) {
        var key: String? = null
        // The classes of the services started in it.
        val started = mutableSetOf<String>()
        val connections = mutableListOf<Remote>()
        // Authorities a provider binding holds; never released, see provider().
        val providers = mutableSetOf<String>()
    }

    /**
     * One provider binding: the transport binder while the provider's process
     * lives. A process that dies is started again by the binding, and callers
     * wait for the new binder as for the first.
     */
    private class ProviderLink(val authority: String) : ServiceConnection {
        @Volatile
        var arrived = CountDownLatch(1)
        @Volatile
        var binder: IBinder? = null

        override fun onServiceConnected(name: ComponentName, service: IBinder) {
            binder = service
            arrived.countDown()
        }

        override fun onNullBinding(name: ComponentName) {
            ArmbatLog.w(TAG, "slots: provider $authority has no binder")
            arrived.countDown()
        }

        override fun onServiceDisconnected(name: ComponentName) {
            ArmbatLog.w(TAG, "slots: the process of provider $authority died")
            binder?.let(GuestProviders::forget)
            binder = null
            arrived = CountDownLatch(1)
        }
    }

    /**
     * The connection the platform sees for a guest's. Its callbacks name the
     * guest's component, not the slot's, and run where the platform runs them:
     * on the guest's Executor when it gave one, else on the main thread.
     */
    private class Remote(
        val guest: ServiceConnection,
        val component: ComponentName,
        val slot: Slot,
    ) : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, service: IBinder) {
            ArmbatLog.i(TAG, "slots: slot${slot.index} connected for ${component.className}")
            guest.onServiceConnected(component, service)
        }

        override fun onServiceDisconnected(name: ComponentName) {
            ArmbatLog.w(TAG, "slots: slot${slot.index} process died under ${component.className}")
            guest.onServiceDisconnected(component)
        }

        override fun onBindingDied(name: ComponentName) {
            ArmbatLog.w(TAG, "slots: slot${slot.index} binding died for ${component.className}")
            guest.onBindingDied(component)
        }

        override fun onNullBinding(name: ComponentName) {
            guest.onNullBinding(component)
        }
    }

    // Guarded by this.
    private val slots = Array(GuestSlotService.SLOTS) { Slot(it) }
    private val remotes = java.util.IdentityHashMap<ServiceConnection, MutableList<Remote>>()
    private val providerLinks = HashMap<String, ProviderLink>()
    // Provider callbacks must not wait for the main thread, which may be the
    // one blocked in provider().
    private val providerThread: Executor by lazy { Executors.newSingleThreadExecutor() }

    init {
        // This world's ContentResolver reaches the other guest processes'
        // providers through here.
        GuestProviders.connector = ::provider
    }

    /**
     * The transport binder of the archive's provider [authority], declared in
     * guest process [process], for this process's ContentResolver
     * ([GuestProviders]); null when it cannot be had.
     *
     * The main process hosts that process in a slot, as for a service, and
     * keeps the slot for the rest of the run: the platform keeps a provider's
     * process alive while a client holds it, and a ContentResolver holds it
     * until it is released, which the guest cannot see. A slot allocates no
     * slots; it asks the main process's [GuestProviderBroker], which answers
     * from its own providers or from its slots. Blocks until the binder
     * arrives, at most [PROVIDER_WAIT_SECONDS] for a slot, as the platform's
     * acquireProvider blocks while a provider's process starts.
     */
    fun provider(process: String, authority: String): IBinder? {
        if (ownProcess != null) {
            return fromMainProcess(authority)
        }
        val (link, intent) = synchronized(this) {
            providerLinks[authority]?.let { return@synchronized it to null }
            val slot = allocate(process)?.also { it.providers += authority } ?: run {
                ArmbatLog.w(TAG, "slots: all ${slots.size} in use, provider $authority ($process) refused")
                return null
            }
            val target = Intent()
                .setClassName(BuildConfig.APPLICATION_ID, GuestSlotService.className(slot.index))
                .putExtra(GuestSlotService.EXTRA_APK, apkPath)
                .putExtra(GuestSlotService.EXTRA_PACKAGE, guestPackage)
                .putExtra(GuestSlotService.EXTRA_PROCESS, process)
                .putExtra(GuestSlotService.EXTRA_OFFLINE, GuestOffline.on)
                // One onBind per authority: the platform compares intents
                // without their extras.
                .putExtra(GuestSlotService.EXTRA_PROVIDER, authority)
                .setIdentifier("provider:$authority")
            ProviderLink(authority).also { providerLinks[authority] = it } to target
        }
        if (intent != null) {
            val bound = runCatching {
                platform.bindService(intent, Context.BIND_AUTO_CREATE, providerThread, link)
            }.onFailure { ArmbatLog.e(TAG, "slots: bind provider $authority", it) }.getOrDefault(false)
            ArmbatLog.i(TAG, "slots: provider $authority ($process) -> ${intent.component?.shortClassName} bound=$bound")
            if (!bound) {
                synchronized(this) { providerLinks.remove(authority) }
                return null
            }
        }
        if (!link.arrived.await(PROVIDER_WAIT_SECONDS, TimeUnit.SECONDS)) {
            ArmbatLog.w(TAG, "slots: provider $authority ($process): no binder after $PROVIDER_WAIT_SECONDS s")
        }
        return link.binder
    }

    // On the calling thread, whichever it is: the broker answers on a binder
    // thread of the main process, never on its main thread.
    private fun fromMainProcess(authority: String): IBinder? = runCatching {
        platform.contentResolver.call(GuestProviderBroker.AUTHORITY, GuestProviderBroker.METHOD, authority, null)
            ?.getBinder(GuestProviderBroker.BINDER)
    }.onFailure { ArmbatLog.e(TAG, "slots: provider $authority from the main process", it) }
        .getOrNull()
        .also { ArmbatLog.i(TAG, "slots: provider $authority from the main process: ${if (it == null) "none" else "binder"}") }

    /**
     * Context.bindService and bindIsolatedService: null when the intent is not
     * a service of another guest process, else whether the bind went out.
     */
    fun bind(
        intent: Intent,
        connection: ServiceConnection,
        flags: Int,
        executor: Executor?,
        instanceName: String?,
    ): Boolean? {
        val (component, process) = remote(intent) ?: return null
        if (ownProcess != null) {
            ArmbatLog.w(TAG, "slots: bind ${component.className} ($process) refused from slot process $ownProcess")
            return false
        }
        val key = if (instanceName != null) "$process#$instanceName" else process
        val remote: Remote
        val fresh: Boolean
        synchronized(this) {
            val existing = remotes[connection]?.firstOrNull { it.component == component && it.slot.key == key }
            fresh = existing == null
            if (existing != null) {
                remote = existing
            } else {
                val slot = allocate(key) ?: run {
                    ArmbatLog.w(TAG, "slots: all ${slots.size} in use, $key refused")
                    return false
                }
                remote = Remote(connection, component, slot)
                remotes.getOrPut(connection) { mutableListOf() } += remote
                slot.connections += remote
            }
        }
        val slotIntent = slotIntent(remote.slot, intent, component, process)
        // An external service binds into the caller's package; a slot is ours.
        val platformFlags = flags and Context.BIND_EXTERNAL_SERVICE.inv()
        val bound = runCatching {
            if (executor != null) {
                platform.bindService(slotIntent, platformFlags, executor, remote)
            } else {
                platform.bindService(slotIntent, remote, platformFlags)
            }
        }.onFailure { ArmbatLog.e(TAG, "slots: bind ${component.className}", it) }.getOrDefault(false)
        ArmbatLog.i(
            TAG,
            "slots: bind ${component.className} ($key) -> slot${remote.slot.index} " +
                "flags=0x${flags.toString(16)} bound=$bound",
        )
        if (!bound && fresh) {
            synchronized(this) {
                remotes[connection]?.let {
                    it.remove(remote)
                    if (it.isEmpty()) remotes.remove(connection)
                }
                remote.slot.connections.remove(remote)
                free(remote.slot)
            }
        }
        return bound
    }

    /** Context.unbindService; false when the connection is not bound to a slot. */
    fun unbind(connection: ServiceConnection): Boolean {
        val held = synchronized(this) {
            val held = remotes.remove(connection) ?: return false
            for (remote in held) {
                remote.slot.connections.remove(remote)
                free(remote.slot)
            }
            held
        }
        for (remote in held) {
            runCatching { platform.unbindService(remote) }
                .onFailure { ArmbatLog.w(TAG, "slots: unbind ${remote.component.className}: $it") }
            ArmbatLog.i(TAG, "slots: unbind ${remote.component.className} from slot${remote.slot.index}")
        }
        return true
    }

    /** Context.updateServiceGroup; false when the connection is not bound to a slot. */
    fun updateServiceGroup(connection: ServiceConnection, group: Int, importance: Int): Boolean {
        val held = synchronized(this) { remotes[connection]?.toList() } ?: return false
        for (remote in held) {
            runCatching { platform.updateServiceGroup(remote, group, importance) }
                .onFailure { ArmbatLog.w(TAG, "slots: updateServiceGroup ${remote.component.className}: $it") }
        }
        return true
    }

    /**
     * Context.startService and startForegroundService: null when the intent is
     * not a service of another guest process. The slot is started as a plain
     * service: a slot that was promised to be foreground and never called
     * startForeground would end the app, and the guest's own startForeground
     * is a no-op in the slot as it is here.
     */
    fun start(intent: Intent): ComponentName? {
        val (component, process) = remote(intent) ?: return null
        if (ownProcess != null) {
            ArmbatLog.w(TAG, "slots: start ${component.className} ($process) refused from slot process $ownProcess")
            return null
        }
        val slot = synchronized(this) {
            allocate(process)?.also { it.started += component.className }
        } ?: run {
            ArmbatLog.w(TAG, "slots: all ${slots.size} in use, start of $process refused")
            return null
        }
        val started = runCatching { platform.startService(slotIntent(slot, intent, component, process)) }
            .onFailure { ArmbatLog.e(TAG, "slots: start ${component.className}", it) }.getOrNull()
        ArmbatLog.i(TAG, "slots: start ${component.className} ($process) -> slot${slot.index} ok=${started != null}")
        if (started == null) {
            synchronized(this) {
                slot.started -= component.className
                free(slot)
            }
        }
        return if (started != null) component else null
    }

    /** Context.stopService: null when the intent is not a service of another guest process. */
    fun stop(intent: Intent): Boolean? {
        val (component, process) = remote(intent) ?: return null
        if (ownProcess != null) {
            return false
        }
        val slot: Slot
        val last: Boolean
        val used: Boolean
        synchronized(this) {
            slot = slots.firstOrNull { it.key == process } ?: return false
            if (!slot.started.remove(component.className)) return false
            last = slot.started.isEmpty()
            used = !last || slot.connections.isNotEmpty() || slot.providers.isNotEmpty()
        }
        val target = slotIntent(slot, intent, component, process)
        // A process that lives on is told which of its services ends. The
        // phone may refuse that from the background; the slot still stops.
        val told = used && runCatching {
            platform.startService(Intent(target).putExtra(GuestSlotService.EXTRA_STOP, true)) != null
        }.onFailure { ArmbatLog.w(TAG, "slots: stop ${component.className}: $it") }.getOrDefault(false)
        val stopped = (last && runCatching { platform.stopService(target) }.getOrDefault(false)) || told
        synchronized(this) { free(slot) }
        ArmbatLog.i(TAG, "slots: stop ${component.className} in slot${slot.index} stopped=$stopped")
        return stopped
    }

    /**
     * The archive's component an intent names and the process it declares,
     * when that is neither the main process nor, in a slot, the slot's own.
     */
    private fun remote(intent: Intent): Pair<ComponentName, String>? {
        val named = intent.component ?: return null
        if (named.packageName != guestPackage && named.packageName != BuildConfig.APPLICATION_ID) {
            return null
        }
        val className = if (named.className.startsWith(".")) guestPackage + named.className else named.className
        val process = processes.remoteProcess(className) ?: return null
        if (process == ownProcess) {
            return null
        }
        return ComponentName(guestPackage, className) to process
    }

    // Caller holds this.
    private fun allocate(key: String): Slot? =
        slots.firstOrNull { it.key == key } ?: slots.firstOrNull { it.key == null }?.also { it.key = key }

    // Caller holds this.
    private fun free(slot: Slot) {
        if (slot.started.isEmpty() && slot.connections.isEmpty() && slot.providers.isEmpty()) {
            slot.key = null
        }
    }

    private fun slotIntent(slot: Slot, intent: Intent, component: ComponentName, process: String): Intent {
        val guest = Intent(intent).setComponent(component)
        return Intent()
            .setClassName(BuildConfig.APPLICATION_ID, GuestSlotService.className(slot.index))
            .putExtra(GuestSlotService.EXTRA_APK, apkPath)
            .putExtra(GuestSlotService.EXTRA_PACKAGE, guestPackage)
            .putExtra(GuestSlotService.EXTRA_PROCESS, process)
            .putExtra(GuestSlotService.EXTRA_OFFLINE, GuestOffline.on)
            .putExtra(GuestSlotService.EXTRA_INTENT, guest)
            // The platform runs onBind once per distinct intent and compares
            // intents without their extras: the identifier carries the guest
            // intent's own identity, so two of its intents stay two bindings.
            .setIdentifier(GuestReceivers.identity(guest))
    }

    private companion object {
        const val TAG = "Armbat"
        // The platform's own wait for a provider's process to publish it.
        const val PROVIDER_WAIT_SECONDS = 20L
    }
}
