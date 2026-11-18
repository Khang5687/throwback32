// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import android.app.Application
import android.content.ContentProvider
import android.content.ContentResolver
import android.content.Context
import android.content.IContentProvider
import android.content.pm.PackageManager
import android.content.pm.ProviderInfo
import android.os.IBinder
import java.util.concurrent.ConcurrentHashMap

/**
 * The archive's content providers, created in the process that declares them
 * before its Application.onCreate, as ActivityThread.installContentProviders
 * does for an installed package.
 *
 * SDKs start themselves from a provider's onCreate, not from the application:
 * FirebaseInitProvider initialises FirebaseApp, androidx.startup's
 * InitializationProvider starts WorkManager and ProcessLifecycleOwner,
 * FacebookInitProvider, MobileAdsInitProvider and Picasso's provider keep the
 * application context for later. Without them a guest's first call into the
 * SDK fails: Stack Ball's analytics dies on "WorkManager is not initialized
 * properly" and Firebase games log "FirebaseApp has not been initialized".
 * Of the 60 top apps surveyed, 22 declare FirebaseInitProvider and 14 Facebook's.
 *
 * The platform orders providers by initOrder, highest first, and otherwise
 * keeps the manifest's order; the provider gets the Application as its
 * context. A provider that fails is logged and skipped, where the platform
 * would end the process: the guest then fails at the SDK call, with the
 * provider's own exception in the log above it.
 *
 * The installed providers are also what [GuestContentResolver] answers the
 * archive's authorities with: this process's own directly, another guest
 * process's through [connector] (the slots from the main process, the main
 * process's GuestService from a slot). Other applications still cannot reach
 * them: the platform does not know the authorities.
 */
internal object GuestProviders {
    private const val TAG = "Armbat"

    // Every authority the archive declares, in any process, and its declaration.
    @Volatile
    private var declared: Map<String, ProviderInfo> = emptyMap()
    @Volatile
    private var ownProcess: String? = null
    private val local = ConcurrentHashMap<String, ContentProvider>()
    private val remote = ConcurrentHashMap<String, IBinder>()
    @Volatile
    private var resolver: ContentResolver? = null

    /**
     * How this process reaches the provider of [authority] declared in
     * another guest process: the transport binder of that process's provider,
     * or null. It blocks while that process starts, as the platform's
     * acquireProvider does.
     */
    @Volatile
    var connector: ((process: String, authority: String) -> IBinder?)? = null

    /** The guest's ContentResolver; one per process, as the platform's. */
    fun resolver(context: Context): ContentResolver =
        resolver ?: synchronized(this) {
            resolver ?: GuestContentResolver(context.applicationContext, context.applicationContext.contentResolver)
                .also { resolver = it }
        }

    /**
     * The provider handle for [name] (an authority, possibly with the
     * platform's "user@" prefix) when the archive declares it, else null so
     * the platform answers.
     */
    fun transport(name: String): IContentProvider? {
        val authority = name.substringAfter('@')
        val info = declared[authority] ?: return null
        local[authority]?.let { return localTransport(it) }
        if (info.processName == ownProcess) {
            // Declared here but not installed: its failure is in the log.
            return null
        }
        val binder = remote[authority]?.takeIf { it.isBinderAlive }
            ?: connector?.invoke(info.processName, authority)?.also { remote[authority] = it }
            ?: run {
                ArmbatLog.w(TAG, "provider: $authority of ${info.processName} not reachable from $ownProcess")
                return null
            }
        return asInterface.invoke(null, binder) as IContentProvider
    }

    /** The transport binder of [authority] for a client in another guest process. */
    fun binder(authority: String): IBinder? = transport(authority)?.asBinder()

    /** A remote provider's process died; the next call connects again. */
    fun forget(binder: IBinder) {
        remote.entries.removeIf { it.value === binder }
    }

    /** Whether the running archive declares [authority] in any of its processes. */
    fun declares(authority: String): Boolean = authority.substringAfter('@') in declared

    private fun localTransport(provider: ContentProvider): IContentProvider =
        getIContentProvider.invoke(provider) as IContentProvider

    private val getIContentProvider by lazy {
        ContentProvider::class.java.getMethod("getIContentProvider")
    }

    private val asInterface by lazy {
        Class.forName("android.content.ContentProviderNative").getMethod("asInterface", IBinder::class.java)
    }

    /** Creates and attaches the archive's providers whose process is [process]. */
    fun install(application: Application, loader: ClassLoader, process: String) {
        val manager = application.packageManager as? GuestPackageManager ?: return
        // Only the providers the platform would start: a manifest that turns
        // one off (android:enabled="false") keeps it out of the process and
        // out of authority resolution, unless the guest turned it on again.
        // Opera Mini disables WorkManager's initializer to start WorkManager
        // itself, and installing it anyway threw "WorkManager is already
        // initialized" from Opera's own call.
        val all = manager.archiveProviders().filter { enabled(manager, it) }
        local.clear()
        remote.clear()
        ownProcess = process
        declared = buildMap {
            for (info in all) {
                info.authority?.split(';')?.map { it.trim() }?.filter { it.isNotEmpty() }?.forEach { put(it, info) }
            }
        }
        val here = all
            .filter { it.processName == process }
            .sortedByDescending { it.initOrder }
        for (info in here) {
            runCatching {
                val type = loader.loadClass(info.name)
                // A declaration whose class the archive does not carry would
                // otherwise load the container's own copy of the library.
                check(type.classLoader === loader) { "${info.name} is not in the archive" }
                check(ContentProvider::class.java.isAssignableFrom(type)) { "${info.name} is not a ContentProvider" }
                val provider = type.getDeclaredConstructor().newInstance() as ContentProvider
                // attachInfo sets the authority and the permissions from the
                // declaration and then runs onCreate.
                provider.attachInfo(application, info)
                provider
            }.onSuccess { provider ->
                info.authority?.split(';')?.map { it.trim() }?.filter { it.isNotEmpty() }?.forEach { local[it] = provider }
                ArmbatLog.i(TAG, "provider: ${info.name} (${info.authority}) installed in $process")
            }.onFailure {
                ArmbatLog.w(TAG, "provider: ${info.name} (${info.authority}) not installed", it)
            }
        }
    }

    private fun enabled(manager: GuestPackageManager, info: ProviderInfo): Boolean =
        when (manager.getComponentEnabledSetting(android.content.ComponentName(info.packageName, info.name))) {
            PackageManager.COMPONENT_ENABLED_STATE_ENABLED -> true
            PackageManager.COMPONENT_ENABLED_STATE_DEFAULT -> info.isEnabled
            else -> false
        }
}
