// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.content.res.Resources
import android.hardware.display.DisplayManager
import android.os.Binder
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Parcel
import android.view.Display
import java.io.File
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * One of the container's slot processes: it runs an archive's service that the
 * archive's manifest puts in a process of its own (see [GuestSlots]).
 *
 * Each subclass is declared with its own `android:process`, so each slot is a
 * process the platform starts, binds, restarts and ends like any other
 * service's. The first bind or start boots the archive in this process a
 * second time ([GuestSlotWorld]); the guest's service then runs here through a
 * [GuestServices] of the slot's own, which already does a service's lifecycle.
 *
 * onBind has to answer at once, and booting the archive takes seconds, so the
 * client gets a forwarding binder that holds each call until the guest
 * service's own binder exists and then hands the call to it in this process.
 * A slot ends its process when the platform destroys it, so the next guest the
 * slot is given starts from a clean process.
 *
 * A slot also hands out the archive's content providers of its process
 * ([EXTRA_PROVIDER]): the main process's ContentResolver binds it for one, and
 * gets the provider's transport behind the same kind of forwarding binder.
 */
open class GuestSlotService : Service() {

    class S0 : GuestSlotService()
    class S1 : GuestSlotService()
    class S2 : GuestSlotService()
    class S3 : GuestSlotService()
    class S4 : GuestSlotService()
    class S5 : GuestSlotService()
    class S6 : GuestSlotService()
    class S7 : GuestSlotService()

    // Main thread only: the forwarding binder of each distinct intent.
    private val forwarders = HashMap<Intent.FilterComparison, Forwarder>()

    override fun onCreate() {
        super.onCreate()
        GuestSlotWorld.service = this
        ArmbatLog.i(TAG, "slot: ${javaClass.simpleName} created in pid ${android.os.Process.myPid()}")
    }

    override fun onBind(intent: Intent): IBinder {
        intent.getStringExtra(EXTRA_PROVIDER)?.let { return provider(intent, it) }
        val forwarder = Forwarder(guestName(intent))
        forwarders[Intent.FilterComparison(intent)] = forwarder
        connect(intent, forwarder)
        return forwarder
    }

    // Kept for the slot's life: onUnbind finds no forwarder for it, so the
    // platform keeps the binder it was given and never asks again.
    private fun provider(intent: Intent, authority: String): IBinder {
        val forwarder = Forwarder("provider $authority")
        GuestSlotWorld.whenReady(this, intent) { world ->
            val transport = world?.let { GuestProviders.binder(authority) }
            forwarder.deliver(
                transport,
                if (world == null) "the archive did not boot in this slot" else "it is not installed in this slot's process",
            )
        }
        return forwarder
    }

    override fun onRebind(intent: Intent) {
        val forwarder = forwarders[Intent.FilterComparison(intent)] ?: return
        connect(intent, forwarder)
    }

    // Asks for onRebind: the platform keeps handing out the binder it was
    // given, and the guest's service has to be bound again behind it.
    override fun onUnbind(intent: Intent): Boolean {
        val forwarder = forwarders[Intent.FilterComparison(intent)] ?: return false
        forwarder.reset()
        GuestSlotWorld.whenReady(this, intent) { world -> world?.services?.unbind(forwarder.connection) }
        return true
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent == null) {
            stopSelf(startId)
            return START_NOT_STICKY
        }
        GuestSlotWorld.whenReady(this, intent) { world ->
            val guest = world?.guestIntent(intent) ?: return@whenReady
            if (intent.getBooleanExtra(EXTRA_STOP, false)) {
                world.services.stop(guest)
                return@whenReady
            }
            if (world.services.start(guest) == null) {
                ArmbatLog.w(TAG, "slot: ${guestName(intent)} is not a service of this slot's process")
            }
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        ArmbatLog.i(TAG, "slot: ${javaClass.simpleName} destroyed, ending its process")
        // An end the platform asked for is no crash.
        GuestSlotWorld.crashKey()?.let { CrashWatch.end(this, it) }
        // After the guest service's own unbind and onDestroy, which are queued
        // on this thread already.
        Handler(Looper.getMainLooper()).post {
            ArmbatLog.flush()
            android.os.Process.killProcess(android.os.Process.myPid())
        }
        super.onDestroy()
    }

    private fun connect(intent: Intent, forwarder: Forwarder) {
        GuestSlotWorld.whenReady(this, intent) { world ->
            val guest = world?.guestIntent(intent)
            if (world == null || guest == null) {
                forwarder.deliver(null, "the archive did not boot in this slot")
                return@whenReady
            }
            if (world.services.bind(guest, forwarder.connection, Context.BIND_AUTO_CREATE) == null) {
                forwarder.deliver(null, "${guest.component?.className} is not a service of this slot's process")
            }
        }
    }

    private fun guestName(intent: Intent): String =
        guestIntentOf(intent)?.component?.className ?: "(no guest intent)"

    /**
     * The binder a client of the slot holds: every call waits for the guest
     * service's binder, then goes to it unchanged (same code, parcels, flags).
     * GuestService hands out provider transports the same way.
     */
    internal class Forwarder(private val label: String) : Binder() {
        private val lock = ReentrantLock()
        private val changed = lock.newCondition()
        private var target: IBinder? = null
        private var settled = false
        private var reason: String? = null

        val connection = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName, service: IBinder) = deliver(service, null)
            override fun onNullBinding(name: ComponentName) = deliver(null, "its onBind returned null")
            override fun onServiceDisconnected(name: ComponentName) = Unit
        }

        fun deliver(binder: IBinder?, why: String?) {
            lock.withLock {
                target = binder
                reason = why
                settled = true
                changed.signalAll()
            }
            if (binder == null) {
                ArmbatLog.w(TAG, "slot: $label has no binder: $why")
            } else {
                ArmbatLog.i(TAG, "slot: $label binder ready")
            }
        }

        fun reset() {
            lock.withLock {
                target = null
                settled = false
            }
        }

        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            val binder = lock.withLock {
                var left = TimeUnit.SECONDS.toNanos(WAIT_SECONDS)
                while (!settled && left > 0) {
                    left = changed.awaitNanos(left)
                }
                if (!settled) {
                    ArmbatLog.w(TAG, "slot: $label call $code dropped, no binder after $WAIT_SECONDS s")
                    return false
                }
                target ?: run {
                    ArmbatLog.w(TAG, "slot: $label call $code dropped: $reason")
                    return false
                }
            }
            return binder.transact(code, data, reply, flags)
        }
    }

    companion object {
        private const val TAG = "Armbat"
        private const val WAIT_SECONDS = 60L

        /** How many slots the manifest declares. */
        const val SLOTS = 8

        const val EXTRA_APK = "dev.armbat.slot.APK"
        const val EXTRA_PACKAGE = "dev.armbat.slot.PACKAGE"
        const val EXTRA_PROCESS = "dev.armbat.slot.PROCESS"
        /** Whether this run of the game plays offline ([GuestOffline]). */
        const val EXTRA_OFFLINE = "dev.armbat.slot.OFFLINE"
        const val EXTRA_INTENT = "dev.armbat.slot.INTENT"
        /** On a start: the service the intent names ends, the others of this process go on. */
        const val EXTRA_STOP = "dev.armbat.slot.STOP"
        /** The authority of an archive provider the bind asks for, instead of a service. */
        const val EXTRA_PROVIDER = "dev.armbat.slot.PROVIDER"

        fun className(index: Int): String = "${GuestSlotService::class.java.name}\$S$index"

        /** The log file stem of a slot process ("slot3"), null for any other process. */
        fun logStem(processName: String?): String? {
            val prefix = "${BuildConfig.APPLICATION_ID}:slot"
            if (processName == null || !processName.startsWith(prefix)) {
                return null
            }
            val index = processName.substring(prefix.length).toIntOrNull() ?: return null
            return if (index in 0 until SLOTS) "slot$index" else null
        }

        @Suppress("DEPRECATION")
        internal fun guestIntentOf(intent: Intent): Intent? = intent.getParcelableExtra(EXTRA_INTENT)
    }
}

/**
 * The archive, booted in a slot process: dex, native world, Application and a
 * service host, built once per process with the launcher's own helpers.
 */
internal object GuestSlotWorld {

    class World(
        val apkPath: String,
        val process: String,
        val loader: ClassLoader,
        val services: GuestServices,
    ) {
        /** The guest's intent a slot intent carries, readable with the archive's classes. */
        fun guestIntent(slotIntent: Intent): Intent? =
            GuestSlotService.guestIntentOf(slotIntent)?.also { it.setExtrasClassLoader(loader) }
    }

    private const val TAG = "Armbat"
    private val main = Handler(Looper.getMainLooper())

    /** The slot service of this process; set in its onCreate. */
    @Volatile
    var service: GuestSlotService? = null

    // Main thread only.
    private var world: World? = null
    private var failed = false
    private var building: Pair<String, String>? = null
    private val waiting = mutableListOf<(World?) -> Unit>()

    /**
     * Runs [action] on the main thread once the archive [intent] names is
     * booted here, at once when it already is; with null when it cannot be.
     */
    fun whenReady(context: Context, intent: Intent, action: (World?) -> Unit) {
        val apkPath = intent.getStringExtra(GuestSlotService.EXTRA_APK)
        val packageName = intent.getStringExtra(GuestSlotService.EXTRA_PACKAGE)
        val process = intent.getStringExtra(GuestSlotService.EXTRA_PROCESS)
        if (apkPath == null || packageName == null || process == null) {
            ArmbatLog.w(TAG, "slot: an intent without the guest's archive")
            action(null)
            return
        }
        val wanted = apkPath to process
        val current = world
        if (current != null) {
            if (current.apkPath == apkPath && current.process == process) action(current) else restart(wanted)
            return
        }
        if (failed) {
            action(null)
            return
        }
        waiting += action
        val inProgress = building
        if (inProgress != null) {
            if (inProgress != wanted) restart(wanted)
            return
        }
        building = wanted
        val application = context.applicationContext
        val offline = intent.getBooleanExtra(GuestSlotService.EXTRA_OFFLINE, false)
        // From here on the game runs code in this process; a crash in it is
        // the game's, and gets a report like one in the shell.
        crashKey()?.let { CrashWatch.beginSlot(application, it, packageName, process) }
        Thread({
            val prepared = runCatching { prepare(application, apkPath, packageName, process, offline) }
                .onFailure { ArmbatLog.e(TAG, "slot: $process did not boot", it) }
                .getOrNull()
            main.post { finish(application, prepared, apkPath, packageName, process) }
        }, "armbat-slot").start()
    }

    /**
     * A slot holds one archive's process for its whole life. Asked for another
     * one (the previous guest's slot was given out again before its process
     * ended), it ends itself; the platform restarts the slot for the new bind.
     */
    private fun restart(wanted: Pair<String, String>) {
        ArmbatLog.w(TAG, "slot: holds ${building ?: world?.let { it.apkPath to it.process }}, asked for $wanted; restarting")
        ArmbatLog.flush()
        service?.let { context -> crashKey()?.let { CrashWatch.end(context, it) } }
        android.os.Process.killProcess(android.os.Process.myPid())
    }

    /** This slot's crash-watch key ("slot3"), the same as its log's name. */
    fun crashKey(): String? = GuestSlotService.logStem(android.app.Application.getProcessName())

    private class Prepared(
        val loader: ClassLoader,
        val resources: Resources,
        val archiveInfo: android.content.pm.ApplicationInfo?,
    )

    // Worker thread: everything the launcher's prepare does that does not
    // belong to an activity.
    private fun prepare(context: Context, apkPath: String, packageName: String, process: String, offline: Boolean): Prepared {
        ArmbatLog.i(TAG, "slot: booting $process from ${File(apkPath).name}")
        GuestStorage.ensure(packageName)
        LinkedFiles.start(context, packageName)
        GuestProcess.guestPackage = packageName
        GuestProcess.guestProcess = process
        GuestOffline.follow(packageName, offline)
        GuestLauncher.presentGuestAbi(context)
        @Suppress("DEPRECATION")
        val archiveInfo = runCatching {
            context.packageManager.getPackageArchiveInfo(apkPath, PackageManager.GET_META_DATA)?.applicationInfo
        }.getOrNull()
        GuestAlarms.targetSdk = archiveInfo?.targetSdkVersion ?: 0
        GuestAlarms.requestedPermissions = GuestLauncher.archivePermissions(context, apkPath)
        GuestAccounts.start(context, apkPath, packageName)
        val dexFiles = GuestDex.prepare(
            context,
            apkPath,
            packageName,
            GuestStorage.dataDir(packageName),
            GuestStorage.obbDir(packageName),
        )
        check(dexFiles.isNotEmpty()) { "the archive has no dex" }
        GuestDex.attachDynamic(
            context,
            packageName,
            GuestStorage.dataDir(packageName),
            GuestStorage.obbDir(packageName),
        )
        val loader = GuestLauncher.GuestClassLoader(
            dexFiles.joinToString(File.pathSeparator) { it.absolutePath },
            context.codeCacheDir.absolutePath,
            GuestLauncher.nativeLibraries(context, apkPath),
            context.classLoader,
            apkPath,
            GuestLauncher.apacheHttpLegacy(context.applicationInfo.sharedLibraryFiles, archiveInfo?.targetSdkVersion ?: 0),
        )
        GuestLauncher.applyReadOnlyDexRule(archiveInfo?.targetSdkVersion ?: 0)
        GuestNatives.loadArchive(
            apkPath,
            ApkSplits.paths(apkPath).toTypedArray(),
            context.codeCacheDir.absolutePath,
            archiveInfo?.targetSdkVersion ?: 0,
            GuestStorage.dataDir(packageName).absolutePath,
            GuestStorage.obbDir(packageName).absolutePath,
            packageName,
            GuestStorage.root().absolutePath,
        )
        GuestNatives.registerNatives(loader)
        ArmbatLog.i(TAG, "slot: native world loaded, natives registered")
        val resources = ApkResources.of(context, apkPath, screen(context), ApkResources.webViewPaths())
            ?: context.resources
        return Prepared(loader, resources, archiveInfo)
    }

    // Main thread: the guest context, the archive's Application and the
    // service host, as the platform makes them in every process of an app.
    private fun finish(
        context: Context,
        prepared: Prepared?,
        apkPath: String,
        packageName: String,
        process: String,
    ) {
        building = null
        val ready = prepared?.let {
            runCatching { build(context, it, apkPath, packageName, process) }
                .onFailure { error -> ArmbatLog.e(TAG, "slot: $process did not start", error) }
                .getOrNull()
        }
        world = ready
        failed = ready == null
        val actions = waiting.toList()
        waiting.clear()
        actions.forEach { it(ready) }
    }

    private fun build(
        context: Context,
        prepared: Prepared,
        apkPath: String,
        packageName: String,
        process: String,
    ): World {
        GuestLauncher.installProcessAssets(apkPath)
        val processes = GuestServiceProcesses.read(context, apkPath)
        val display = context.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY)
        val screen = screen(context)
        val configured = java.util.concurrent.ConcurrentHashMap<Configuration, Resources>()
        lateinit var guestContext: GuestLauncher.GuestContext
        lateinit var application: android.app.Application
        val loader = prepared.loader
        val services = GuestServices(
            resolve = { intent ->
                val named = intent.component
                val className = named?.className?.let { if (it.startsWith(".")) packageName + it else it }
                val type = className?.takeIf { processes.processOf(it) == process }
                    ?.let { runCatching { loader.loadClass(it) }.getOrNull() }
                if (type != null && type.classLoader === loader && Service::class.java.isAssignableFrom(type)) {
                    ComponentName(packageName, className)
                } else {
                    null
                }
            },
            create = { component, token, activityManager ->
                val created = loader.loadClass(component.className).getDeclaredConstructor().newInstance() as Service
                GuestLauncher.attachBaseContext(created, guestContext)
                GuestLauncher.optional(created, "mThread", GuestLauncher.activityThread())
                GuestLauncher.optional(created, "mClassName", component.className)
                GuestLauncher.optional(created, "mToken", token)
                GuestLauncher.optional(created, "mApplication", application)
                GuestLauncher.optional(created, "mActivityManager", activityManager)
                created
            },
            // Nothing of the guest's runs here any more: the slot stops being a
            // started service, and ends with its last binding.
            idle = { service?.stopSelf() },
        )
        val slots = GuestSlots(context, apkPath, packageName, processes, process)
        GuestActivityManager.install(packageName, slots, services)
        GuestToasts.install(context)
        guestContext = GuestLauncher.GuestContext(
            context,
            prepared.resources,
            loader,
            apkPath,
            prepared.archiveInfo,
            GuestLauncher.guestLibraryDir(context),
            display,
            packageName,
            // A slot has no window: an activity it starts goes to the platform.
            startGuest = { false },
            services = services,
            slots = slots,
            guestResourcesFor = { configuration ->
                configured[configuration] ?: ApkResources.of(
                    context,
                    apkPath,
                    screen,
                    ApkResources.webViewPaths(),
                    configuration,
                )?.let { configured.putIfAbsent(configuration, it) ?: it }
            },
        )
        application = GuestLauncher.guestApplication(
            prepared.archiveInfo?.className,
            loader,
            guestContext,
            guestContext.applicationSlot,
            process,
        )
        ArmbatLog.i(TAG, "slot: $process ready")
        return World(apkPath, process, loader, services)
    }

    private fun screen(context: Context): ApkResources.Screen {
        val metrics = context.resources.displayMetrics
        return ApkResources.Screen(metrics.widthPixels, metrics.heightPixels, metrics.densityDpi)
    }
}
