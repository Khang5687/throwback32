// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.res.AssetManager
import android.os.Build
import android.os.PatternMatcher
import org.xmlpull.v1.XmlPullParser
import java.util.concurrent.ConcurrentHashMap

/**
 * The archive's manifest receivers (`<receiver>` with its intent filters),
 * delivered the way the platform delivers to an installed package's.
 *
 * The archive is not installed, so the platform delivers nothing to them: a
 * guest that broadcasts to its own receiver (WorkManager's ForceStopRunnable
 * and its constraint proxies, download-complete and alarm receivers, an SDK
 * that wakes itself through its own action) waits for an intent that never
 * comes, and one that sets an alarm for its receiver gets nothing at the
 * alarm. Dynamic receivers need none of this: the guest registers them with
 * the platform itself.
 *
 * Three ways in, one delivery:
 * - The guest's own sends (GuestContext.sendBroadcast and the ordered forms):
 *   an intent for an archive receiver class, for the archive's package, or
 *   implicit while the archive targets an SDK below 26 (the platform stopped
 *   handing implicit broadcasts to manifest receivers at 26) goes to each
 *   matching receiver. The platform still gets its copy, with the archive's
 *   package changed to the container's, so the guest's dynamic receivers
 *   receive it as they would on a device.
 * - The platform's own broadcasts: each guest process registers, while it
 *   runs, a dynamic receiver for the `android.*` actions its manifest
 *   receivers name, limited to what the platform still sends to a manifest
 *   receiver of the archive's target SDK. Never BOOT_COMPLETED and the other
 *   install/boot actions: the guest is not running at boot, and its process
 *   starting does not reboot the device.
 * - Broadcast PendingIntents the guest makes for itself (alarms, notification
 *   actions): GuestPendingIntents points them at [GuestBroadcastReceiver],
 *   which hands the original intent back here. A service PendingIntent for
 *   one of the archive's services comes the same way and starts the service.
 *
 * Every delivery to a receiver goes through one container broadcast, the bus,
 * which reaches every container process; the one hosting the receiver's guest
 * process instantiates the receiver, gives it the bus delivery's own
 * PendingResult, so goAsync() works and the receiver's process stays alive as
 * long as it holds it, and calls onReceive on its main thread.
 *
 * Differences from a device, all because the archive is not installed: a
 * receiver whose guest process is not running misses the broadcast (the
 * platform would start the process); order and abort between manifest
 * receivers of an ordered broadcast are not kept (they get it before the
 * platform's ordered round); a receiver that throws is logged, where the
 * platform would end its process.
 */
internal object GuestReceivers {
    private const val TAG = "Armbat"
    private const val ANDROID_NS = "http://schemas.android.com/apk/res/android"

    private val BUS_ACTION = "${BuildConfig.APPLICATION_ID}.GUEST_BROADCAST"
    private const val EXTRA_PROCESS = "dev.armbat.receiver.PROCESS"
    private const val EXTRA_RECEIVER = "dev.armbat.receiver.CLASS"
    private const val EXTRA_INTENT = "dev.armbat.receiver.INTENT"
    private const val EXTRA_SERVICE = "dev.armbat.receiver.SERVICE"
    private const val EXTRA_FOREGROUND = "dev.armbat.receiver.FOREGROUND"

    // A component no receiver has: an ordered broadcast sent there reaches
    // nobody and goes straight to its result receiver.
    private val NOBODY = ComponentName(BuildConfig.APPLICATION_ID, "dev.armbat.NoReceiver")

    // Sent to a manifest receiver by nobody but the platform at boot, install
    // and first launch; the guest's process starting is none of these.
    private val NEVER = setOf(
        Intent.ACTION_BOOT_COMPLETED,
        Intent.ACTION_LOCKED_BOOT_COMPLETED,
        "android.intent.action.QUICKBOOT_POWERON",
        Intent.ACTION_MY_PACKAGE_REPLACED,
        Intent.ACTION_MY_PACKAGE_SUSPENDED,
        Intent.ACTION_MY_PACKAGE_UNSUSPENDED,
        Intent.ACTION_PACKAGE_FIRST_LAUNCH,
        "android.intent.action.MY_PACKAGE_UNARCHIVED",
    )

    // The implicit broadcasts a manifest receiver of an app targeting 26 or
    // newer still gets (the platform's exemption list).
    private val EXEMPT = setOf(
        Intent.ACTION_TIME_CHANGED,
        Intent.ACTION_TIMEZONE_CHANGED,
        "android.app.action.NEXT_ALARM_CLOCK_CHANGED",
        Intent.ACTION_LOCALE_CHANGED,
        "android.hardware.usb.action.USB_ACCESSORY_ATTACHED",
        "android.hardware.usb.action.USB_ACCESSORY_DETACHED",
        "android.hardware.usb.action.USB_DEVICE_ATTACHED",
        "android.hardware.usb.action.USB_DEVICE_DETACHED",
        "android.bluetooth.headset.profile.action.CONNECTION_STATE_CHANGED",
        "android.bluetooth.a2dp.profile.action.CONNECTION_STATE_CHANGED",
        "android.bluetooth.device.action.ACL_CONNECTED",
        "android.bluetooth.device.action.ACL_DISCONNECTED",
        "android.telephony.action.CARRIER_CONFIG_CHANGED",
        "android.telephony.action.DEFAULT_SUBSCRIPTION_CHANGED",
        "android.telephony.action.DEFAULT_SMS_SUBSCRIPTION_CHANGED",
        "android.telephony.action.SECRET_CODE",
        "android.provider.Telephony.SECRET_CODE",
        "android.provider.Telephony.SMS_RECEIVED",
        "android.provider.Telephony.WAP_PUSH_RECEIVED",
        Intent.ACTION_PACKAGE_DATA_CLEARED,
        Intent.ACTION_PACKAGE_FULLY_REMOVED,
        Intent.ACTION_NEW_OUTGOING_CALL,
        "android.app.action.DEVICE_OWNER_CHANGED",
        "android.intent.action.EVENT_REMINDER",
        Intent.ACTION_MEDIA_MOUNTED,
        Intent.ACTION_MEDIA_CHECKING,
        Intent.ACTION_MEDIA_UNMOUNTED,
        Intent.ACTION_MEDIA_EJECT,
        Intent.ACTION_MEDIA_UNMOUNTABLE,
        Intent.ACTION_MEDIA_REMOVED,
        Intent.ACTION_MEDIA_BAD_REMOVAL,
        "android.accounts.LOGIN_ACCOUNTS_CHANGED",
        "android.accounts.action.ACCOUNT_REMOVED",
        "android.intent.action.ACTION_SHUTDOWN",
    )

    // Sent to manifest receivers only for apps targeting below 24.
    private val BEFORE_N = setOf(
        "android.net.conn.CONNECTIVITY_CHANGE",
        "android.hardware.action.NEW_PICTURE",
        "android.hardware.action.NEW_VIDEO",
    )

    /** One `<data>` element, kept as written so a filter can be rebuilt with fewer actions. */
    private class Data(
        val scheme: String?,
        val mimeType: String?,
        val host: String?,
        val port: String?,
        val path: String?,
        val pathPrefix: String?,
        val pathPattern: String?,
    )

    private class Filter(val priority: Int) {
        val actions = ArrayList<String>()
        val categories = ArrayList<String>()
        val data = ArrayList<Data>()

        /** The platform filter with [only] as its actions. */
        fun build(only: List<String> = actions): IntentFilter {
            val filter = IntentFilter()
            only.forEach(filter::addAction)
            categories.forEach(filter::addCategory)
            for (entry in data) {
                entry.scheme?.let(filter::addDataScheme)
                entry.mimeType?.let { runCatching { filter.addDataType(it) } }
                entry.host?.let { filter.addDataAuthority(it, entry.port) }
                entry.path?.let { filter.addDataPath(it, PatternMatcher.PATTERN_LITERAL) }
                entry.pathPrefix?.let { filter.addDataPath(it, PatternMatcher.PATTERN_PREFIX) }
                entry.pathPattern?.let { filter.addDataPath(it, PatternMatcher.PATTERN_SIMPLE_GLOB) }
            }
            filter.priority = priority
            return filter
        }
    }

    private class Declared(
        val className: String,
        val process: String,
        val enabled: Boolean,
        val filters: List<Filter>,
    ) {
        val matchers: List<IntentFilter> = filters.map { it.build() }

        fun matches(intent: Intent): Boolean = matchers.any {
            it.match(intent.action, intent.type, intent.scheme, intent.data, intent.categories, TAG) >= 0
        }
    }

    private class World(
        val application: Application,
        val loader: ClassLoader,
        val process: String,
        val packageName: String,
        val targetSdk: Int,
        val host: Context,
        val receivers: List<Declared>,
    ) {
        val registered = ArrayList<BroadcastReceiver>()
    }

    @Volatile
    private var world: World? = null

    /** The archive's Application in this process; null while no guest runs here. */
    @Volatile
    internal var application: Application? = null
        private set

    // Receivers already reported once (delivered, dropped), so a busy action
    // does not fill the log.
    private val reported = ConcurrentHashMap.newKeySet<String>()

    /**
     * Reads the archive's receivers and, for those of [process], starts
     * listening: the bus, and the platform actions they name. Called where
     * the providers are installed, before Application.onCreate.
     */
    fun install(application: Application, loader: ClassLoader, process: String, context: Context) {
        this.application = application
        val manager = application.packageManager as? GuestPackageManager ?: return
        val host = (context as? ContextWrapper)?.baseContext?.applicationContext ?: context.applicationContext
        world?.let { old -> old.registered.forEach { runCatching { old.host.unregisterReceiver(it) } } }
        world = null
        val declared = manager.archiveReceivers()
        if (declared.isEmpty()) {
            return
        }
        val filters = runCatching { readFilters(manager.archiveApkPath(), application.packageName, "receiver") }
            .onFailure { ArmbatLog.w(TAG, "receivers: manifest filters not read", it) }
            .getOrDefault(emptyMap())
        val receivers = declared.map {
            Declared(it.name, it.processName, it.enabled, filters[it.name].orEmpty())
        }
        val current = World(
            application,
            loader,
            process,
            application.packageName,
            application.applicationInfo.targetSdkVersion,
            host,
            receivers,
        )
        val bus = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) = fromBus(current, intent, this)
        }
        host.registerReceiver(bus, IntentFilter(BUS_ACTION), Context.RECEIVER_NOT_EXPORTED)
        current.registered += bus
        val listened = ArrayList<String>()
        for (receiver in receivers.filter { it.process == process }) {
            // One object for all filters: the platform calls it once for a
            // broadcast that matches several.
            val system = object : BroadcastReceiver() {
                override fun onReceive(context: Context, intent: Intent) {
                    // Manifest receivers get neither a sticky replay at
                    // registration nor the registered-only broadcasts.
                    if (isInitialStickyBroadcast || (intent.flags and Intent.FLAG_RECEIVER_REGISTERED_ONLY) != 0) {
                        return
                    }
                    deliver(current, receiver, intent, this)
                }
            }
            for (filter in receiver.filters) {
                val actions = filter.actions.filter { platformDelivers(it, current.targetSdk) }
                if (actions.isEmpty()) {
                    continue
                }
                runCatching {
                    host.registerReceiver(system, filter.build(actions), Context.RECEIVER_NOT_EXPORTED)
                }.onSuccess {
                    if (system !in current.registered) current.registered += system
                    listened += actions
                }.onFailure { ArmbatLog.w(TAG, "receivers: ${receiver.className} cannot listen to $actions", it) }
            }
        }
        world = current
        ArmbatLog.i(
            TAG,
            "receivers: ${receivers.size} declared, ${receivers.count { it.process == process }} in $process" +
                if (listened.isEmpty()) "" else ", platform actions ${listened.toSortedSet().joinToString(",")}",
        )
    }

    private fun platformDelivers(action: String, targetSdk: Int): Boolean = when {
        !action.startsWith("android.") -> false
        action in NEVER -> false
        action in BEFORE_N -> targetSdk < Build.VERSION_CODES.N
        targetSdk >= Build.VERSION_CODES.O -> action in EXEMPT
        else -> true
    }

    /**
     * A guest send: delivers [intent] to the archive's receivers it reaches
     * and answers the intent the platform should send, or null when it is
     * for an archive receiver alone. Without a guest in this process the
     * intent goes to the platform unchanged.
     */
    fun send(intent: Intent): Intent? {
        val current = world ?: return intent
        for (receiver in targets(current, intent)) {
            bus(current, receiver, intent)
        }
        val component = intent.component
        if (component != null && isOwn(current, component.packageName)) {
            return null
        }
        if (intent.`package` == current.packageName) {
            return Intent(intent).setPackage(BuildConfig.APPLICATION_ID)
        }
        return intent
    }

    /**
     * What an ordered send with a result receiver hands the platform when
     * [send] keeps it from the platform: the platform still has to call the
     * result receiver, and it does so at once for an intent nobody receives.
     */
    fun nobody(intent: Intent): Intent = Intent(intent).setComponent(NOBODY)

    /**
     * The receiver permission of a guest send as the platform can check it.
     * A permission the archive defines does not exist on the device, so no
     * receiver could hold it; the send stays inside the container instead,
     * which is everyone who could have held it.
     */
    fun permission(intent: Intent, permission: String?): Pair<Intent, String?> {
        if (permission == null || permission.startsWith("android.permission.")) {
            return intent to permission
        }
        if (reported.add("permission:$permission")) {
            ArmbatLog.i(TAG, "receivers: guest permission $permission dropped, the broadcast stays in the container")
        }
        val kept = if (intent.component == null && intent.`package` == null) {
            Intent(intent).setPackage(BuildConfig.APPLICATION_ID)
        } else {
            intent
        }
        return kept to null
    }

    /**
     * The intent a guest broadcast PendingIntent is made of, when it is for
     * the guest's own package: the container's [GuestBroadcastReceiver] with
     * the original inside. The identifier keeps the original's identity, so
     * two distinct guest PendingIntents stay distinct and FLAG_NO_CREATE finds
     * the one the guest made before. Null leaves the intent to the platform.
     */
    fun pendingIntent(guestPackage: String, intent: Intent): Intent? = wrapped(guestPackage, intent, "guest")

    /**
     * The same for a service PendingIntent (a player's buttons in its
     * notification, a download service's alarm): the platform would create it
     * and find no service to start when it fires. [fromPendingIntent] starts
     * the service through the archive's own context.
     */
    fun servicePendingIntent(guestPackage: String, intent: Intent): Intent? =
        wrapped(guestPackage, intent, "guest-service")?.putExtra(EXTRA_SERVICE, true)

    /** PendingIntent.getForegroundService: another PendingIntent than getService's, and it promises a startForeground. */
    fun foregroundServicePendingIntent(guestPackage: String, intent: Intent): Intent? =
        wrapped(guestPackage, intent, "guest-foreground-service")?.putExtra(EXTRA_SERVICE, true)?.putExtra(EXTRA_FOREGROUND, true)

    private fun wrapped(guestPackage: String, intent: Intent, kind: String): Intent? {
        val own = intent.component?.packageName == guestPackage || intent.`package` == guestPackage
        if (!own) {
            return null
        }
        return Intent()
            .setClassName(BuildConfig.APPLICATION_ID, GuestBroadcastReceiver::class.java.name)
            .putExtra(EXTRA_INTENT, intent)
            .setIdentifier("$kind:${identity(intent)}")
    }

    /** One text for the intents Intent.filterEquals calls equal, another for every other. */
    internal fun identity(intent: Intent): String {
        fun part(value: String?) = value?.let { "=" + android.net.Uri.encode(it) }.orEmpty()
        return listOf(
            intent.component?.flattenToShortString(),
            // A package beside a class of that package says nothing new.
            intent.`package`.takeIf { it != intent.component?.packageName },
            intent.action,
            intent.dataString,
            intent.type,
            intent.identifier,
        ).joinToString("|", transform = ::part) +
            intent.categories.orEmpty().sorted().joinToString(",", prefix = "|", transform = ::part)
    }

    /** A guest PendingIntent fired ([GuestBroadcastReceiver]); [carrier] is that receiver. */
    fun fromPendingIntent(wrapper: Intent, carrier: BroadcastReceiver) {
        val guest = application ?: run {
            ArmbatLog.w(TAG, "receivers: a guest PendingIntent fired while no guest runs")
            return
        }
        val original = innerIntent(wrapper) ?: return
        val service = wrapper.getBooleanExtra(EXTRA_SERVICE, false)
        val foreground = wrapper.getBooleanExtra(EXTRA_FOREGROUND, false)
        // Extras a sender filled in land on the wrapper.
        wrapper.extras?.let { extras ->
            extras.remove(EXTRA_INTENT)
            extras.remove(EXTRA_SERVICE)
            extras.remove(EXTRA_FOREGROUND)
            if (!extras.isEmpty) {
                original.putExtras(extras)
            }
        }
        if (service) {
            runCatching { if (foreground) guest.startForegroundService(original) else guest.startService(original) }
                .onSuccess { ArmbatLog.i(TAG, "receivers: service PendingIntent started ${it?.className} (${original.action})") }
                .onFailure { ArmbatLog.w(TAG, "receivers: service PendingIntent $original failed", it) }
            return
        }
        val current = world
        val targets = if (current == null) emptyList() else targets(current, original)
        if (current == null || targets.isEmpty()) {
            ArmbatLog.w(TAG, "receivers: no archive receiver takes the PendingIntent $original")
            return
        }
        // The carrier's result serves one receiver; every other goes through
        // the bus with a result of its own.
        var carried = false
        for (receiver in targets) {
            if (!carried && receiver.process == current.process) {
                carried = true
                deliver(current, receiver, original, carrier)
            } else {
                bus(current, receiver, original)
            }
        }
    }

    private fun isOwn(current: World, packageName: String?): Boolean =
        packageName == current.packageName || packageName == BuildConfig.APPLICATION_ID

    private fun targets(current: World, intent: Intent): List<Declared> {
        val component = intent.component
        if (component != null) {
            if (!isOwn(current, component.packageName)) {
                return emptyList()
            }
            val name = component.className.let { if (it.startsWith(".")) current.packageName + it else it }
            return current.receivers.filter { it.className == name }
        }
        val addressed = intent.`package`
        if (addressed != null && !isOwn(current, addressed)) {
            return emptyList()
        }
        if (addressed == null && current.targetSdk >= Build.VERSION_CODES.O) {
            return emptyList()
        }
        if ((intent.flags and Intent.FLAG_RECEIVER_REGISTERED_ONLY) != 0) {
            return emptyList()
        }
        return current.receivers.filter { it.matches(intent) }
    }

    private fun bus(current: World, receiver: Declared, intent: Intent) {
        val message = Intent(BUS_ACTION)
            .setPackage(BuildConfig.APPLICATION_ID)
            .putExtra(EXTRA_PROCESS, receiver.process)
            .putExtra(EXTRA_RECEIVER, receiver.className)
            .putExtra(EXTRA_INTENT, intent)
        runCatching { current.host.sendBroadcast(message) }
            .onFailure { ArmbatLog.w(TAG, "receivers: ${receiver.className} not reached", it) }
    }

    private fun fromBus(current: World, message: Intent, carrier: BroadcastReceiver) {
        if (message.getStringExtra(EXTRA_PROCESS) != current.process) {
            return
        }
        val name = message.getStringExtra(EXTRA_RECEIVER) ?: return
        val receiver = current.receivers.firstOrNull { it.className == name } ?: return
        val intent = innerIntent(message) ?: return
        deliver(current, receiver, intent, carrier)
    }

    @Suppress("DEPRECATION")
    private fun innerIntent(message: Intent): Intent? = runCatching { message.getParcelableExtra<Intent>(EXTRA_INTENT) }
        .onFailure { ArmbatLog.w(TAG, "receivers: a broadcast for the guest did not unparcel", it) }
        .getOrNull()

    /** On the main thread of the receiver's process, as the platform calls onReceive. */
    private fun deliver(current: World, receiver: Declared, intent: Intent, carrier: BroadcastReceiver) {
        if (!enabled(current, receiver)) {
            if (reported.add("disabled:${receiver.className}")) {
                ArmbatLog.i(TAG, "receivers: ${receiver.className} is disabled, broadcast not delivered")
            }
            return
        }
        val result: BroadcastReceiver.PendingResult? = carrier.goAsync()
        var guest: BroadcastReceiver? = null
        runCatching {
            val created = current.loader.loadClass(receiver.className).getDeclaredConstructor().newInstance()
                as BroadcastReceiver
            guest = created
            setPendingResult.invoke(created, result)
            val delivered = Intent(intent).setComponent(ComponentName(current.packageName, receiver.className))
            delivered.setExtrasClassLoader(current.loader)
            created.onReceive(current.application, delivered)
        }.onSuccess {
            if (reported.add("delivered:${receiver.className}:${intent.action}")) {
                ArmbatLog.i(TAG, "receivers: ${receiver.className} received ${intent.action ?: "(explicit)"}")
            }
        }.onFailure {
            ArmbatLog.w(TAG, "receivers: ${receiver.className} failed on ${intent.action}", it)
        }
        // A receiver that called goAsync() owns the result and finishes it
        // itself; otherwise the delivery ends with onReceive.
        val ours = guest?.let { getPendingResult.invoke(it) != null } ?: true
        if (ours) {
            result?.finish()
        }
    }

    private fun enabled(current: World, receiver: Declared): Boolean =
        when (current.application.packageManager.getComponentEnabledSetting(
            ComponentName(current.packageName, receiver.className),
        )) {
            PackageManager.COMPONENT_ENABLED_STATE_ENABLED -> true
            PackageManager.COMPONENT_ENABLED_STATE_DEFAULT -> receiver.enabled
            else -> false
        }

    private val setPendingResult by lazy {
        BroadcastReceiver::class.java.getMethod("setPendingResult", BroadcastReceiver.PendingResult::class.java)
    }

    private val getPendingResult by lazy {
        BroadcastReceiver::class.java.getMethod("getPendingResult")
    }

    /**
     * The intent filters of the archive's `<service>` elements, by class name,
     * for the package manager's implicit service queries: PackageInfo drops
     * them there too. GcmNetworkManager refuses to schedule unless a query for
     * its task action in the archive's own package finds the service.
     */
    @JvmStatic
    fun serviceFilters(apkPath: String?, packageName: String): Map<String, List<IntentFilter>> =
        readFilters(apkPath, packageName, "service").mapValues { (_, filters) -> filters.map { it.build() } }

    /** The same of the `<receiver>` elements, for the package manager's queries without a class. */
    @JvmStatic
    fun receiverFilters(apkPath: String?, packageName: String): Map<String, List<IntentFilter>> =
        readFilters(apkPath, packageName, "receiver").mapValues { (_, filters) -> filters.map { it.build() } }

    /**
     * The intent filters of the archive's `<activity>` elements, by class
     * name, for its implicit starts of its own activities (Viber starts its
     * splash by action alone): the platform has no record of them.
     */
    @JvmStatic
    fun activityFilters(apkPath: String?, packageName: String): Map<String, List<IntentFilter>> =
        readFilters(apkPath, packageName, "activity").mapValues { (_, filters) -> filters.map { it.build() } }

    /**
     * The intent filters of each [component] element (`receiver`, `service`,
     * `activity`), by class name. PackageInfo drops them, so the compiled
     * manifest is read through an AssetManager of the base APK alone (the
     * guest's own also holds the splits' and the framework's manifests).
     */
    private fun readFilters(apkPath: String?, packageName: String, component: String): Map<String, List<Filter>> {
        if (apkPath == null) {
            return emptyMap()
        }
        val constructor = AssetManager::class.java.getDeclaredConstructor()
        constructor.isAccessible = true
        val assets = constructor.newInstance()
        try {
            val addAssetPath = AssetManager::class.java.getDeclaredMethod("addAssetPath", String::class.java)
            addAssetPath.isAccessible = true
            val cookie = addAssetPath.invoke(assets, apkPath) as Int
            check(cookie != 0) { "$apkPath not added" }
            val parser = assets.openXmlResourceParser(cookie, ApkManifest.FILE)
            val result = HashMap<String, MutableList<Filter>>()
            var owner: String? = null
            var filter: Filter? = null
            var event = parser.eventType
            while (event != XmlPullParser.END_DOCUMENT) {
                if (event == XmlPullParser.START_TAG) {
                    when (parser.name) {
                        component -> owner = parser.getAttributeValue(ANDROID_NS, "name")?.let {
                            if (it.startsWith(".")) packageName + it else if ('.' !in it) "$packageName.$it" else it
                        }
                        "intent-filter" -> if (owner != null) {
                            filter = Filter(parser.getAttributeIntValue(ANDROID_NS, "priority", 0))
                        }
                        "action" -> filter?.let { f -> parser.getAttributeValue(ANDROID_NS, "name")?.let(f.actions::add) }
                        "category" -> filter?.let { f -> parser.getAttributeValue(ANDROID_NS, "name")?.let(f.categories::add) }
                        "data" -> filter?.data?.add(
                            Data(
                                parser.getAttributeValue(ANDROID_NS, "scheme"),
                                parser.getAttributeValue(ANDROID_NS, "mimeType"),
                                parser.getAttributeValue(ANDROID_NS, "host"),
                                parser.getAttributeValue(ANDROID_NS, "port"),
                                parser.getAttributeValue(ANDROID_NS, "path"),
                                parser.getAttributeValue(ANDROID_NS, "pathPrefix"),
                                parser.getAttributeValue(ANDROID_NS, "pathPattern"),
                            ),
                        )
                    }
                } else if (event == XmlPullParser.END_TAG) {
                    when (parser.name) {
                        component -> owner = null
                        "intent-filter" -> {
                            val done = filter
                            val declaredBy = owner
                            if (done != null && declaredBy != null) {
                                result.getOrPut(declaredBy) { ArrayList() } += done
                            }
                            filter = null
                        }
                    }
                }
                event = parser.next()
            }
            parser.close()
            return result
        } finally {
            assets.close()
        }
    }
}
