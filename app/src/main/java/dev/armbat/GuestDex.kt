// Modified for Throwback32: prepare() can serve a dex-less NativeActivity archive; only the classes the rewrite changes are written, as a patch dex ahead of the untouched original; VideoView.setVideoPath/setVideoURI go through GuestMedia; a guest's Process.killProcess/sendSignal, System.exit and Runtime.exit/halt go through GuestProcess; WebChromeClient.onConsoleMessage super calls go through GuestWebConsole; Activity.showDialog, Dialog.show and Toast.show go through GuestUi; ActivityManager.getHistoricalProcessExitReasons/getRunningAppProcesses, Application.getProcessName and Process.myProcessName go through GuestProcess; new RemoteViews builds GuestRemoteViews, as new DexClassLoader builds GuestDexClassLoader, and Notification.Builder's custom view setters go through it; Log.isLoggable goes through GuestLog while the debug.armbat.javalog switch names tags, and the switch is part of the cache key; a rewritten range invoke keeps its first register and count in dexlib2's order (they were swapped, so a call on v18 became an 18-register call ART's verifier rejects); System.load and Runtime.load of a file path go through GuestLibraries; AlarmManager.cancel(PendingIntent) goes through GuestAlarms; new InMemoryDexClassLoader builds GuestInMemoryDexClassLoader, and a dex the guest loads at run time gets the same rewrite (rewriteDynamic); AlarmManager.canScheduleExactAlarms, setExact, setExactAndAllowWhileIdle and setAlarmClock with a PendingIntent go through GuestAlarms, and NotificationManager.notify through GuestNotifications; AccountManager's explicit account, user data, password and token calls go through GuestAccounts; rewrites are made against path stand-ins and kept by content and rewriter (GuestDexStore), so a rebuilt container or another build reuses them, and the launch cache key no longer names the container APK; Process.is64Bit and System.getenv(String) go through GuestProcess, which answers as the 32-bit process the guest is.
// Also: Class.getDeclaredField goes through GuestReflection; UserManager.getApplicationRestrictions(String) and RestrictionsManager.getManifestRestrictions go through GuestRestrictions; DexFile.loadClass and loadClassBinaryName go through GuestDexFiles, so a dex the guest opens as a DexFile gets the run-time rewrite too.
// Also: Environment.isExternalStorageManager (both forms) goes through GuestEnvironment.
// Also: loadIcon of a PackageItemInfo (and of the classes made from it) goes through GuestIcons.
// Also: URL.openConnection() goes through GuestHttp.
// Also: the classes to change are found in the raw dex (GuestDexScan.suspects), the dex files of an archive are rewritten side by side, and an import prepares them ahead (Spare), which a launch takes over.
package dev.armbat

import android.content.Context
import android.os.Build
import android.os.SystemClock
import com.android.tools.smali.dexlib2.DexFileFactory
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.Opcodes
import com.android.tools.smali.dexlib2.dexbacked.DexBackedDexFile
import com.android.tools.smali.dexlib2.iface.ClassDef
import com.android.tools.smali.dexlib2.iface.Field
import com.android.tools.smali.dexlib2.iface.instruction.Instruction
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction12x
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction21c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction22x
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction32x
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction31c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction35c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction3rc
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.iface.reference.StringReference
import com.android.tools.smali.dexlib2.iface.reference.TypeReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction21c
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction31c
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableStringReference
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableTypeReference
import com.android.tools.smali.dexlib2.iface.value.StringEncodedValue
import com.android.tools.smali.dexlib2.immutable.ImmutableClassDef
import com.android.tools.smali.dexlib2.immutable.ImmutableDexFile
import com.android.tools.smali.dexlib2.immutable.ImmutableField
import com.android.tools.smali.dexlib2.immutable.value.ImmutableStringEncodedValue
import com.android.tools.smali.dexlib2.writer.io.MemoryDataStore
import com.android.tools.smali.dexlib2.writer.pool.DexPool
import com.android.tools.smali.dexlib2.rewriter.DexRewriter
import com.android.tools.smali.dexlib2.rewriter.FieldRewriter
import com.android.tools.smali.dexlib2.rewriter.InstructionRewriter
import com.android.tools.smali.dexlib2.rewriter.Rewriter
import com.android.tools.smali.dexlib2.rewriter.RewriterModule
import com.android.tools.smali.dexlib2.rewriter.Rewriters
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.concurrent.ConcurrentHashMap
import java.util.zip.ZipFile

/**
 * Makes the absolute paths an archive hardcodes in its Java code point at the
 * container's own storage.
 *
 * A guest is not an installed package. Its dex runs in this process, so a
 * literal File("/data/data/<package>") looks at a directory that does not
 * exist, and File.list() answers null; an installer that scans its own data
 * folder dies on that before it can say what it needs. Native code does not
 * have the problem: the runtime maps these paths. Java has no such mapper, so
 * the string constants are replaced here.
 *
 * A string is referenced by index, and the dex requires the string table to be
 * sorted, so a longer replacement cannot be written in place. dexlib2 rebuilds
 * a dex: it collects the new strings, sorts them and remaps every reference
 * that points into the table.
 *
 * Rebuilding a whole dex costs about 2.5 s per MB on a phone, and VLC carries
 * 40 MB of them, so only the classes the rewrite actually changes are rebuilt:
 * they go to a small `patch-<dex>` file that sits ahead of the archive's
 * untouched dex on the class path, and the loader takes a class from the first
 * file that defines it. The rewrite itself is made against stand-ins for the
 * container's own paths and kept by the dex bytes and the rewriter
 * ([GuestDexStore]), so a rebuilt container, or a second build installed beside
 * it, reuses it and only fills in its own paths. The class path a launch loads
 * is then cached under a path that stays the same across launches, which also
 * lets ART keep its profile and oat data next to the file.
 *
 * The same pass also redirects a few framework calls whose answer belongs to
 * the guest rather than to the container, and replaces direct DexClassLoader
 * allocations with Armbat's read-only staging loader for Android 14+.
 * The framework evaluates a behaviour change (PendingIntent mutability) against
 * the uid's target SDK, which is the
 * container's 36, not the archive's; an archive built before Android 12 passes
 * 0 and the factory throws. And `Environment` describes the real device's
 * shared storage, so an archive builds `Android/obb/...` paths that exist for
 * no package; the guest's tree lives under [GuestStorage]. Both go through
 * helpers in this package ([GuestPendingIntents], [GuestEnvironment]) with the
 * same name and prototype, so the call sites need no other change. A guest's
 * own `android.resource` video goes through [GuestMedia] the same way.
 */
object GuestDex {

    /**
     * Bump when the cache layout changes. A change to the rewrite rules needs
     * no bump: BuildConfig.DEX_REWRITER is a digest of this file.
     */
    private const val CACHE_VERSION = 15

    private const val CACHE_MARKER = ".ok"
    private const val PATCH_PREFIX = "patch-"
    private const val TEMPORARY_PREFIX = ".tmp-"

    /**
     * Stand-ins for this install's own paths in a stored rewrite. A path rule
     * writes these instead of the real folders, and [instantiate] puts in the
     * folders of the install that loads the rewrite: the real ones name the
     * container's package (its tree, its code cache), so a second build would
     * otherwise need a rewrite of its own. Nothing an archive ships starts
     * with them.
     */
    private const val CPU_INFO_TOKEN = "@@tb32-cpuinfo@@"
    private const val DATA_TOKEN = "@@tb32-data@@"
    private const val OBB_TOKEN = "@@tb32-obb@@"
    private const val EXTERNAL_TOKEN = "@@tb32-external@@"

    /** The folders a rewrite writes into a guest's code, as this install has them. */
    private class Paths(val data: String, val obb: String, val cpuInfo: String, val external: String) {
        val byToken: Map<String, String>
            get() = mapOf(
                CPU_INFO_TOKEN to cpuInfo,
                DATA_TOKEN to data,
                OBB_TOKEN to obb,
                EXTERNAL_TOKEN to external,
            )
    }

    private fun paths(host: Context, data: File, obb: File) = Paths(
        data.absolutePath,
        obb.absolutePath,
        // The runtime writes the description of the emulated core here for
        // native readers; Java readers get the same file (see rules).
        File(host.codeCacheDir, "cpuinfo").absolutePath,
        GuestStorage.root().absolutePath,
    )
    private const val DEX_CLASS_LOADER_CLASS = "Ldalvik/system/DexClassLoader;"
    private const val GUEST_DEX_CLASS_LOADER_CLASS = "Ldev/armbat/GuestDexClassLoader;"
    private const val IN_MEMORY_DEX_CLASS_LOADER_CLASS = "Ldalvik/system/InMemoryDexClassLoader;"
    private const val GUEST_IN_MEMORY_DEX_CLASS_LOADER_CLASS = "Ldev/armbat/GuestInMemoryDexClassLoader;"
    private const val REMOTE_VIEWS_CLASS = "Landroid/widget/RemoteViews;"
    private const val GUEST_REMOTE_VIEWS_CLASS = "Ldev/armbat/GuestRemoteViews;"
    private const val AUDIO_RECORD_CLASS = "Landroid/media/AudioRecord;"
    private const val GUEST_MICROPHONE_CLASS = "Ldev/armbat/GuestMicrophone;"

    // A class lookup on a dex the guest opened as a DexFile ([GuestDexFiles]);
    // by name and parameters (loadClassBinaryName is the platform's hidden
    // form, with a two-argument form on old releases).
    private const val DEX_FILE_CLASS = "Ldalvik/system/DexFile;"
    private const val GUEST_DEX_FILES = "Ldev/armbat/GuestDexFiles;"
    private val DEX_FILE_METHODS = setOf(
        "loadClass" to listOf("Ljava/lang/String;", "Ljava/lang/ClassLoader;"),
        "loadClassBinaryName" to listOf("Ljava/lang/String;", "Ljava/lang/ClassLoader;"),
        "loadClassBinaryName" to listOf("Ljava/lang/String;", "Ljava/lang/ClassLoader;", "Ljava/util/List;"),
    )

    /**
     * Framework classes whose `new` in the archive builds the container's
     * subclass instead: the allocation and its constructor both change, and
     * the subclass declares the same constructors.
     */
    private val CONSTRUCTOR_SUBSTITUTES = mapOf(
        DEX_CLASS_LOADER_CLASS to GUEST_DEX_CLASS_LOADER_CLASS,
        IN_MEMORY_DEX_CLASS_LOADER_CLASS to GUEST_IN_MEMORY_DEX_CLASS_LOADER_CLASS,
        REMOTE_VIEWS_CLASS to GUEST_REMOTE_VIEWS_CLASS,
        // Silence for an old archive whose player said no ([GuestMicrophone]).
        AUDIO_RECORD_CLASS to GUEST_MICROPHONE_CLASS,
    )

    // The archive's RemoteViews name layouts the notification shade cannot
    // inflate ([GuestRemoteViews]); the builder's setters drop them.
    private const val NOTIFICATION_BUILDER_CLASS = "Landroid/app/Notification\$Builder;"
    private val NOTIFICATION_BUILDER_METHODS = setOf(
        "setCustomContentView",
        "setCustomBigContentView",
        "setCustomHeadsUpContentView",
        "setContent",
    )
    private const val PLATFORM_DEX = "guestplatform.dex"

    private const val PENDING_INTENT_CLASS = "Landroid/app/PendingIntent;"
    private const val GUEST_PENDING_INTENTS = "Ldev/armbat/GuestPendingIntents;"
    private val PENDING_INTENT_FACTORIES = setOf(
        "getActivity",
        "getActivities",
        "getBroadcast",
        "getService",
        "getForegroundService",
    )

    private const val ENVIRONMENT_CLASS = "Landroid/os/Environment;"
    private const val GUEST_ENVIRONMENT = "Ldev/armbat/GuestEnvironment;"
    private val ENVIRONMENT_METHODS = setOf(
        "getExternalStorageDirectory",
        "getExternalStoragePublicDirectory",
        "isExternalStorageManager",
    )

    // Only while the `debug.armbat.javalog` switch names tags ([GuestLog]).
    private const val LOG_CLASS = "Landroid/util/Log;"
    private const val GUEST_LOG = "Ldev/armbat/GuestLog;"

    // A VideoView call is an instance call: the helper takes the view first,
    // which is the receiver register already, so only the opcode changes.
    private const val VIDEO_VIEW_CLASS = "Landroid/widget/VideoView;"
    private const val GUEST_MEDIA = "Ldev/armbat/GuestMedia;"
    private val VIDEO_VIEW_METHODS = setOf("setVideoPath", "setVideoURI")

    // How a guest ends its own process, and what it is told its process is.
    // Runtime's and ActivityManager's are instance calls, so they take the
    // VideoView route; the rest keep their static prototype.
    private const val GUEST_PROCESS = "Ldev/armbat/GuestProcess;"
    private const val PROCESS_CLASS = "Landroid/os/Process;"
    private val PROCESS_METHODS = setOf("killProcess", "sendSignal", "myProcessName", "is64Bit")
    private const val SYSTEM_CLASS = "Ljava/lang/System;"
    private const val RUNTIME_CLASS = "Ljava/lang/Runtime;"
    private val RUNTIME_METHODS = setOf("exit", "halt")
    private const val ACTIVITY_MANAGER_CLASS = "Landroid/app/ActivityManager;"
    private val ACTIVITY_MANAGER_METHODS = setOf("getHistoricalProcessExitReasons", "getRunningAppProcesses")
    private const val APPLICATION_CLASS = "Landroid/app/Application;"

    // A library the guest loads by its file path ([GuestLibraries]).
    private const val GUEST_LIBRARIES = "Ldev/armbat/GuestLibraries;"
    private const val STRING_CLASS = "Ljava/lang/String;"

    private fun isLoad(reference: MethodReference): Boolean =
        reference.name == "load" && reference.parameterTypes.map { it.toString() } == listOf(STRING_CLASS)

    // cancel(null) and the exact alarms with a PendingIntent answer by the
    // archive's target SDK ([GuestAlarms]); the methods by their parameters.
    private const val ALARM_MANAGER_CLASS = "Landroid/app/AlarmManager;"
    private const val GUEST_ALARMS = "Ldev/armbat/GuestAlarms;"
    private const val PENDING_INTENT = "Landroid/app/PendingIntent;"
    private val ALARM_MANAGER_METHODS = mapOf(
        "cancel" to listOf(PENDING_INTENT),
        "canScheduleExactAlarms" to emptyList(),
        "setExact" to listOf("I", "J", PENDING_INTENT),
        "setExactAndAllowWhileIdle" to listOf("I", "J", PENDING_INTENT),
        "setAlarmClock" to listOf("Landroid/app/AlarmManager\$AlarmClockInfo;", PENDING_INTENT),
    )

    // A notification posted without a channel by an archive that targets
    // below 26 goes to the platform's default channel on a phone ([GuestNotifications]).
    private const val NOTIFICATION_MANAGER_CLASS = "Landroid/app/NotificationManager;"
    private const val GUEST_NOTIFICATIONS = "Ldev/armbat/GuestNotifications;"
    private const val NOTIFICATION = "Landroid/app/Notification;"
    private val NOTIFICATION_MANAGER_METHODS = setOf(
        listOf("I", NOTIFICATION),
        listOf(STRING_CLASS, "I", NOTIFICATION),
    )

    // A lookup names the package of the context the geocoder was made with
    // ([GuestGeocoder]); shortcuts carry it as well ([GuestShortcuts]).
    private const val GEOCODER_CLASS = "Landroid/location/Geocoder;"
    private const val GUEST_GEOCODER = "Ldev/armbat/GuestGeocoder;"
    private const val SHORTCUT_MANAGER_CLASS = "Landroid/content/pm/ShortcutManager;"
    private const val GUEST_SHORTCUTS = "Ldev/armbat/GuestShortcuts;"
    private val GEOCODER_METHODS = setOf("getFromLocation", "getFromLocationName")
    private val SHORTCUT_MANAGER_METHODS = setOf(
        "setDynamicShortcuts",
        "addDynamicShortcuts",
        "pushDynamicShortcut",
        "updateShortcuts",
        "removeDynamicShortcuts",
        "removeAllDynamicShortcuts",
        "getDynamicShortcuts",
        "isRequestPinShortcutSupported",
        "requestPinShortcut",
    )

    // A guest's accounts of the types its own authenticator declares
    // ([GuestAccounts]); by name and parameters.
    private const val ACCOUNT_MANAGER_CLASS = "Landroid/accounts/AccountManager;"
    private const val GUEST_ACCOUNTS = "Ldev/armbat/GuestAccounts;"
    private const val ACCOUNT = "Landroid/accounts/Account;"
    private val ACCOUNT_MANAGER_METHODS = setOf(
        "addAccountExplicitly" to listOf(ACCOUNT, STRING_CLASS, "Landroid/os/Bundle;"),
        "addAccountExplicitly" to listOf(ACCOUNT, STRING_CLASS, "Landroid/os/Bundle;", "Ljava/util/Map;"),
        "removeAccountExplicitly" to listOf(ACCOUNT),
        "getAccountsByType" to listOf(STRING_CLASS),
        "getAccounts" to emptyList(),
        "getUserData" to listOf(ACCOUNT, STRING_CLASS),
        "setUserData" to listOf(ACCOUNT, STRING_CLASS, STRING_CLASS),
        "getPassword" to listOf(ACCOUNT),
        "setPassword" to listOf(ACCOUNT, STRING_CLASS),
        "clearPassword" to listOf(ACCOUNT),
        "peekAuthToken" to listOf(ACCOUNT, STRING_CLASS),
        "setAuthToken" to listOf(ACCOUNT, STRING_CLASS, STRING_CLASS),
        "invalidateAuthToken" to listOf(STRING_CLASS, STRING_CLASS),
    )

    // The page console a WebView client passes to its base class.
    private const val WEB_CHROME_CLIENT_CLASS = "Landroid/webkit/WebChromeClient;"
    private const val GUEST_WEB_CONSOLE = "Ldev/armbat/GuestWebConsole;"

    // A platform field the non-SDK policy hides from the container's target
    // SDK but not from the archive's ([GuestReflection]).
    private const val CLASS_CLASS = "Ljava/lang/Class;"
    private const val GUEST_REFLECTION = "Ldev/armbat/GuestReflection;"
    private const val USER_MANAGER_CLASS = "Landroid/os/UserManager;"
    private const val RESTRICTIONS_MANAGER_CLASS = "Landroid/content/RestrictionsManager;"
    private const val GUEST_RESTRICTIONS = "Ldev/armbat/GuestRestrictions;"

    // Follows a redirect from http to https ([GuestHttp]).
    private const val URL_CLASS = "Ljava/net/URL;"
    private const val GUEST_HTTP = "Ldev/armbat/GuestHttp;"

    // Google's push library inside an archive, which crashes where no Google services are ([GuestPush]).
    private const val CLOUD_MESSAGING_CLASS = "Lcom/google/android/gms/gcm/GoogleCloudMessaging;"
    private const val GUEST_PUSH = "Ldev/armbat/GuestPush;"

    // The theme of an app's next splash screen, kept by package ([GuestSplash]). An interface.
    private const val SPLASH_SCREEN_CLASS = "Landroid/window/SplashScreen;"
    private const val GUEST_SPLASH = "Ldev/armbat/GuestSplash;"
    private const val GUEST_AFFINITY = "Ldev/armbat/GuestAffinity;"

    // UI a guest shows from a thread whose Looper never loops ([GuestUi]).
    // Instance calls on whatever subclass the call site names, so the class
    // lineage decides; the helper takes the framework type first.
    private const val GUEST_UI = "Ldev/armbat/GuestUi;"
    private const val ACTIVITY_CLASS = "Landroid/app/Activity;"
    private const val DIALOG_CLASS = "Landroid/app/Dialog;"
    private const val TOAST_CLASS = "Landroid/widget/Toast;"
    private const val FRAGMENT_MANAGER_CLASS = "Landroid/app/FragmentManager;"
    private const val SUPPORT_FRAGMENT_MANAGER_CLASS = "Landroid/support/v4/app/FragmentManager;"
    private const val ANY_CLASS = "Ljava/lang/Object;"
    // Google Play services' own error fragments. Their show(FragmentManager,
    // String) is called by GooglePlayServicesUtil, not a framework dialog
    // path; a game-owned DialogFragment.show is left exactly as it is.
    private const val GOOGLE_ERROR_FRAGMENT_CLASS = "Lcom/google/android/gms/common/ErrorDialogFragment;"
    private const val GOOGLE_SUPPORT_ERROR_FRAGMENT_CLASS =
        "Lcom/google/android/gms/common/SupportErrorDialogFragment;"
    private val UI_METHODS = setOf("showDialog", "show", "finishAffinity")

    // Google's box, built from the game's own resources ([GuestErrorDialog]).
    private const val GOOGLE_API_AVAILABILITY_CLASS = "Lcom/google/android/gms/common/GoogleApiAvailability;"
    private const val GUEST_ERROR_DIALOG = "Ldev/armbat/GuestErrorDialog;"
    private val ERROR_DIALOG_PARAMETERS = listOf(ACTIVITY_CLASS, "I", "I").let {
        setOf(it, it + "Landroid/content/DialogInterface\$OnCancelListener;")
    }

    // An item's icon, asked with the guest's PackageManager ([GuestIcons]). The
    // helper takes the common base class: a dex names the subclass it holds.
    private const val PACKAGE_ITEM_CLASS = "Landroid/content/pm/PackageItemInfo;"
    private const val PACKAGE_MANAGER_CLASS = "Landroid/content/pm/PackageManager;"
    private const val GUEST_ICONS = "Ldev/armbat/GuestIcons;"
    private val PACKAGE_ITEM_CLASSES = setOf(
        PACKAGE_ITEM_CLASS,
        "Landroid/content/pm/ApplicationInfo;",
        "Landroid/content/pm/ActivityInfo;",
        "Landroid/content/pm/ServiceInfo;",
        "Landroid/content/pm/ProviderInfo;",
    )

    /** Every class some call of which [redirect] moves; it looks at no other. */
    private val MOVED_CLASSES = setOf(
        GOOGLE_API_AVAILABILITY_CLASS,
        VIDEO_VIEW_CLASS,
        RUNTIME_CLASS,
        ALARM_MANAGER_CLASS,
        ACTIVITY_MANAGER_CLASS,
        NOTIFICATION_BUILDER_CLASS,
        NOTIFICATION_MANAGER_CLASS,
        GEOCODER_CLASS,
        SHORTCUT_MANAGER_CLASS,
        ACCOUNT_MANAGER_CLASS,
        WEB_CHROME_CLIENT_CLASS,
        CLASS_CLASS,
        USER_MANAGER_CLASS,
        RESTRICTIONS_MANAGER_CLASS,
        URL_CLASS,
        CLOUD_MESSAGING_CLASS,
        SPLASH_SCREEN_CLASS,
        DEX_FILE_CLASS,
        PENDING_INTENT_CLASS,
        ENVIRONMENT_CLASS,
        PROCESS_CLASS,
        SYSTEM_CLASS,
        APPLICATION_CLASS,
        LOG_CLASS,
    ) + PACKAGE_ITEM_CLASSES

    private val CALLS = listOf(
        Opcode.INVOKE_VIRTUAL,
        Opcode.INVOKE_SUPER,
        Opcode.INVOKE_DIRECT,
        Opcode.INVOKE_STATIC,
        Opcode.INVOKE_INTERFACE,
    )
    private val RANGE_CALLS = listOf(
        Opcode.INVOKE_VIRTUAL_RANGE,
        Opcode.INVOKE_SUPER_RANGE,
        Opcode.INVOKE_DIRECT_RANGE,
        Opcode.INVOKE_STATIC_RANGE,
        Opcode.INVOKE_INTERFACE_RANGE,
    )

    /**
     * One per archive root: its monitor is held by whoever builds the class
     * path, so a launch and an import that prepares cannot race. A launch does
     * not wait at the import's pace: it hurries the work first ([Spare]).
     */
    private class Gate {
        private var waiting = 0
        private val ahead = HashSet<Spare>()

        fun <T> pass(spare: Spare?, work: () -> T): T {
            enter(spare)
            try {
                return synchronized(this) { work() }
            } finally {
                leave(spare)
            }
        }

        private val door = Any()

        private fun enter(spare: Spare?) = synchronized(door) {
            if (spare == null) {
                waiting++
                ahead.forEach { it.hurry() }
            } else {
                ahead += spare
                if (waiting > 0) {
                    spare.hurry()
                }
            }
        }

        private fun leave(spare: Spare?) = synchronized(door) {
            if (spare == null) waiting-- else ahead -= spare
        }
    }

    private val gates = ConcurrentHashMap<String, Gate>()

    private data class DexEntry(val name: String, val crc: Long, val size: Long)

    /**
     * Extracts the archive's dex files, rewriting the paths only when the
     * string table actually contains one.
     *
     * The result is cached under `files/dex/<apk>/<key>/`; `guestplatform.dex`
     * is part of the same directory because it is loaded through the same
     * class loader and changes with the container build. The key names the
     * rewriter and the platform dex, not the container APK, so a rebuilt
     * container that changed neither loads the same directory. A new
     * directory takes its rewrite from [GuestDexStore] when one exists.
     *
     * [spare] is set by an import that prepares a game nobody started yet: the
     * work then ends with [Spare.Stopped] when it has to, and leaves nothing.
     */
    fun prepare(
        host: Context,
        apkPath: String,
        packageName: String,
        data: File,
        obb: File,
        onStage: ((LaunchStage) -> Unit)? = null,
        withoutCode: Boolean = false,
        spare: Spare? = null,
    ): List<File> {
        val apk = File(apkPath)
        val entries = dexEntries(apk)
        // An archive with android:hasCode="false" is a bare NativeActivity: it
        // carries no dex at all, and the container's own guestplatform.dex,
        // which defines android.app.NativeActivity, is the whole class path.
        if (entries.isEmpty() && !withoutCode) {
            return emptyList()
        }
        onStage?.invoke(LaunchStage.DEX)
        val root = File(host.filesDir, "dex/${apk.nameWithoutExtension}")
        val paths = paths(host, data, obb)
        val key = cacheKey(packageName, paths, platformDexDigest(host), entries)
        val gate = gates.computeIfAbsent(root.absolutePath) { Gate() }
        // Several dex files are at different stages at once: the screen shows the furthest.
        val steps = Any()
        var reached = LaunchStage.DEX
        val onStep: ((LaunchStage) -> Unit)? = onStage?.let { show ->
            { stage ->
                synchronized(steps) {
                    if (stage > reached) {
                        reached = stage
                        show(stage)
                    }
                }
            }
        }
        return gate.pass(spare) {
            val directory = File(root, key)
            val names = entries.map { it.name } + PLATFORM_DEX
            val started = SystemClock.elapsedRealtime()
            if (isComplete(directory, names)) {
                val files = classPath(directory, entries)
                files.forEach { file ->
                    if (file.canWrite()) {
                        file.setReadOnly()
                    }
                }
                ArmbatLog.i(
                    "Armbat",
                    "dex cache: hit ${entries.size} files in ${SystemClock.elapsedRealtime() - started} ms",
                )
                return@pass files
            }
            val files = build(host, apk, packageName, paths, root, directory, entries, onStep, spare)
            val ahead = when {
                spare == null -> ""
                spare.hurried -> ", begun ahead of the start that waited for it"
                else -> ", ahead of the first start"
            }
            ArmbatLog.i(
                "Armbat",
                "dex cache: built ${entries.size} files in ${SystemClock.elapsedRealtime() - started} ms$ahead",
            )
            files
        }
    }

    /** Whether [prepare] made this archive's class path once, and has to make it again: the container is another build now. */
    internal fun isOutdated(host: Context, apkPath: String, packageName: String): Boolean = runCatching {
        val apk = File(apkPath)
        val root = File(host.filesDir, "dex/${apk.nameWithoutExtension}")
        if (root.list().isNullOrEmpty()) {
            return false
        }
        val entries = dexEntries(apk)
        val paths = paths(host, GuestStorage.dataDir(packageName), GuestStorage.obbDir(packageName))
        val directory = File(root, cacheKey(packageName, paths, platformDexDigest(host), entries))
        !isComplete(directory, entries.map { it.name } + PLATFORM_DEX)
    }.getOrDefault(false)

    /** Takes away the class paths made for the archives [apkPaths] of a game, and its rewrites. */
    internal fun forget(host: Context, packageName: String, apkPaths: List<String>) {
        for (path in apkPaths) {
            val root = File(host.filesDir, "dex/${File(path).nameWithoutExtension}")
            gates.computeIfAbsent(root.absolutePath) { Gate() }.pass(Spare()) { root.deleteRecursively() }
        }
        GuestDexStore.forget(host, packageName)
    }

    /** What [rewriteDynamic] rewrites against: the running archive's inputs. */
    private class DynamicInputs(
        val host: Context,
        val packageName: String,
        val paths: Paths,
        val key: String,
    )

    @Volatile
    private var dynamic: DynamicInputs? = null
    private val dynamicLock = Any()
    private const val DYNAMIC_PREFIX = "rewrite-"

    /**
     * Records the archive this process runs, for the dex its code loads later
     * ([rewriteDynamic]). Called at launch, not from [prepare]: the launcher
     * also prepares archives it only imports.
     */
    fun attachDynamic(host: Context, packageName: String, data: File, obb: File) {
        val paths = paths(host, data, obb)
        // A run-time dex's class path holds no platform dex.
        val key = cacheKey(packageName, paths, "", emptyList())
        dynamic = DynamicInputs(host.applicationContext ?: host, packageName, paths, key)
    }

    /**
     * The patch for a dex the guest loads at run time, or null when nothing in
     * it changes. Such a dex never passed through [prepare], so its calls reach
     * the framework as the container's: Facebook Audience Network keeps its SDK
     * in assets/audience_network.dex, loads it with InMemoryDexClassLoader, and
     * its PendingIntent.getActivity without a mutability flag threw (My Talking
     * Tom, target SDK 28).
     *
     * `file` is a staged, content-addressed copy (GuestDexRuntime). The result
     * is kept beside it per rewrite inputs, so the next launch reuses it, and
     * the rewrite itself goes through [GuestDexStore] like an archive's. Only
     * the dex's own classes are in the lineage; a class that extends one of the
     * archive's falls back to the container's class loader, which does not know
     * it, and its instance calls stay unredirected.
     */
    internal fun rewriteDynamic(file: File): File? {
        val inputs = dynamic ?: return null
        val root = file.parentFile ?: return null
        val directory = File(root, DYNAMIC_PREFIX + inputs.key)
        val patch = File(directory, PATCH_PREFIX + file.name)
        val marker = File(directory, file.name + CACHE_MARKER)
        return synchronized(dynamicLock) {
            val sizes = readSizes(marker)
            if (sizes != null && sizes.all { (name, size) -> File(directory, name).length() == size }) {
                return@synchronized patch.takeIf { sizes.isNotEmpty() }
            }
            marker.delete()
            // Rewrites from an older container build or another archive.
            root.listFiles { sibling -> sibling.name.startsWith(DYNAMIC_PREFIX) && sibling != directory }
                ?.forEach { it.deleteRecursively() }
            if (!directory.isDirectory && !directory.mkdirs()) {
                throw IOException("Cannot create ${directory.absolutePath}")
            }
            val stored = storedRewrite(inputs.host, inputs.packageName, inputs.paths, listOf(file), Crew(1), null)
            if (stored.isEmpty()) {
                writeSizes(marker, emptyList())
                return@synchronized null
            }
            val temporary = File(directory, "$TEMPORARY_PREFIX${System.nanoTime()}-${android.os.Process.myPid()}")
            instantiate(stored.single(), temporary, inputs.paths)
            if (!temporary.renameTo(patch)) {
                throw IOException("Cannot write ${patch.absolutePath}")
            }
            writeSizes(marker, listOf(patch))
            patch
        }
    }

    /**
     * The stored rewrite of `files` (one archive's dex set, or one dex loaded
     * at run time): the patch files, with stand-ins for this install's paths,
     * named `patch-<name>` after the dex each one shadows. Taken from
     * [GuestDexStore] when this install or another build made it already;
     * made and stored otherwise.
     */
    private fun storedRewrite(
        host: Context,
        packageName: String,
        paths: Paths,
        files: List<File>,
        crew: Crew,
        onStage: ((LaunchStage) -> Unit)?,
    ): List<File> {
        if (packageName.isEmpty() || files.isEmpty()) {
            return emptyList()
        }
        val name = GuestDexStore.name(packageName, contentKey(packageName, paths.external, files, crew))
        GuestDexStore.find(host, name)?.let { stored ->
            ArmbatLog.i("Armbat", "dex store: $name reused, ${stored.size} patches")
            return stored
        }
        val rules = rules(packageName, paths.external, DATA_TOKEN, OBB_TOKEN, CPU_INFO_TOKEN, EXTERNAL_TOKEN)
        // A class in one dex may extend a class in another, and the lineage
        // reads them all.
        val lineage = Lineage(files, crew)
        return GuestDexStore.publish(host, name) { staging ->
            crew.map(files) { file ->
                rewrite(file, packageName, rules, lineage, File(staging, PATCH_PREFIX + file.name), onStage)
            }
        }
    }

    /**
     * What a stored rewrite of `files` depends on: the rewriter, the dex bytes
     * of the whole set (the lineage of one reads the others), the guest's
     * package (its path rules), the switch-chosen log tags, and the platform
     * the lineage asks about a framework class. Not this install's paths,
     * which the rewrite holds as stand-ins, except where a dex already names a
     * path inside this install's tree: that rule keeps the path as it is.
     */
    private fun contentKey(packageName: String, external: String, files: List<File>, crew: Crew): String {
        val digest = MessageDigest.getInstance("SHA-256")
        fun add(text: String) = digest.update("$text|".toByteArray(Charsets.UTF_8))
        add("v$CACHE_VERSION")
        add(BuildConfig.DEX_REWRITER)
        add(Build.FINGERPRINT)
        add(packageName)
        add(GuestLog.tags.sorted().joinToString(","))
        val each = crew.map(files) { file ->
            val bytes = file.readBytes()
            hex(MessageDigest.getInstance("SHA-256").digest(bytes)) to GuestDexScan.containsAny(bytes, listOf(external))
        }
        for ((file, about) in files.zip(each)) {
            add(file.name)
            add(about.first)
            if (about.second) {
                add("external=$external")
            }
        }
        return hex(digest.digest())
    }

    /**
     * Writes `stored` to `target` with this install's folders in place of the
     * stand-ins, read-only. Only the const-string instructions a path rule
     * wrote can hold one, and a patch without any is copied as it is.
     */
    private fun instantiate(stored: File, target: File, paths: Paths) {
        val values = paths.byToken
        target.delete()
        if (!GuestDexScan.containsAny(stored, values.keys.toList())) {
            stored.copyTo(target)
        } else {
            fun fillIn(value: String): String {
                for ((token, path) in values) {
                    if (value.startsWith(token)) {
                        return path + value.substring(token.length)
                    }
                }
                return value
            }
            val dex = DexFileFactory.loadDexFile(stored, null)
            val rewriter = DexRewriter(object : RewriterModule() {
                override fun getFieldRewriter(rewriters: Rewriters) = firstValues(rewriters, ::fillIn)

                override fun getInstructionRewriter(rewriters: Rewriters): Rewriter<Instruction> =
                    object : InstructionRewriter(rewriters) {
                        override fun rewrite(instruction: Instruction): Instruction {
                            val value = pathOf(instruction) ?: return super.rewrite(instruction)
                            val filled = fillIn(value)
                            return when {
                                filled == value -> super.rewrite(instruction)
                                instruction is Instruction21c -> ImmutableInstruction21c(
                                    Opcode.CONST_STRING,
                                    instruction.registerA,
                                    ImmutableStringReference(filled),
                                )
                                instruction is Instruction31c -> ImmutableInstruction31c(
                                    Opcode.CONST_STRING_JUMBO,
                                    instruction.registerA,
                                    ImmutableStringReference(filled),
                                )
                                else -> super.rewrite(instruction)
                            }
                        }
                    }
            })
            write(target, dex.opcodes, dex.classes.map { rewriter.classDefRewriter.rewrite(it) })
        }
        target.setReadOnly()
    }

    /**
     * Writes a dex of `classes`. A rewriter's classes are lazy and the writer
     * walks them many times, so each is made once first; and the file is
     * written whole, not piece by piece where each belongs.
     */
    private fun write(target: File, opcodes: Opcodes, classes: List<ClassDef>) {
        val store = MemoryDataStore()
        DexPool.writeTo(store, ImmutableDexFile(opcodes, classes.map(ImmutableClassDef::of)))
        target.outputStream().use { it.write(store.buffer, 0, store.size) }
    }

    private fun hex(bytes: ByteArray): String = buildString(bytes.size * 2) {
        for (byte in bytes) {
            append("%02x".format(byte.toInt() and 0xFF))
        }
    }

    /**
     * Rewrites every string constant that names one of the guest's paths
     * (`rules`, see [rules]), and the framework calls in [redirect]. `file`
     * itself is left as it is; the classes that change are written to `patch`,
     * which is returned, or null when no class changes.
     */
    private fun rewrite(
        file: File,
        packageName: String,
        rules: List<Pair<String, String>>,
        lineage: Lineage,
        patch: File,
        onStage: ((LaunchStage) -> Unit)? = null,
    ): File? {
        if (packageName.isEmpty()) {
            return null
        }
        onStage?.invoke(LaunchStage.DEX_READ)
        val dex = try {
            // null: the instructions of the format the file names.
            DexFileFactory.loadDexFile(file, null)
        } catch (error: Exception) {
            ArmbatLog.w("Armbat", "dex ${file.name} not readable: $error")
            return null
        }
        val changed = suspects(dex, rules, lineage).filter { type -> classChanges(type, rules, lineage) }
        if (changed.isEmpty()) {
            ArmbatLog.i("Armbat", "dex paths: ${file.name} unchanged")
            return null
        }
        // `parent`: for the constructors of a class that extends a substituted
        // one, whose super(...) call names the same constructor and has to stay.
        fun rewriter(substitutes: Map<String, String>, parent: String?) = DexRewriter(object : RewriterModule() {
            private val always = if (parent == null) substitutes else substitutes - parent

            override fun getFieldRewriter(rewriters: Rewriters) = firstValues(rewriters) { rewritePath(it, rules) }

            override fun getInstructionRewriter(rewriters: Rewriters): Rewriter<Instruction> {
                // Track uninitialized allocations of a substituted class
                // (CONSTRUCTOR_SUBSTITUTES) by register. Constructor arguments
                // can contain other allocations, so keep independent identities
                // for nested objects and follow move-object aliases until the
                // matching invoke-direct initializes each one.
                val pendingDexLoaderObjects = mutableMapOf<Int, Int>()
                var nextDexLoaderObjectId = 0
                return object : InstructionRewriter(rewriters) {
                    override fun rewrite(instruction: Instruction): Instruction {
                        if (instruction is Instruction21c && instruction.opcode == Opcode.NEW_INSTANCE) {
                            pendingDexLoaderObjects.remove(instruction.registerA)
                            val substitute = substitutes[(instruction.reference as? TypeReference)?.type]
                            if (substitute != null) {
                                val objectId = nextDexLoaderObjectId++
                                pendingDexLoaderObjects[instruction.registerA] = objectId
                                return ImmutableInstruction21c(
                                    Opcode.NEW_INSTANCE,
                                    instruction.registerA,
                                    ImmutableTypeReference(substitute),
                                )
                            }
                        }

                        // Everywhere else such a constructor call belongs to a `new`,
                        // whatever path of the code it is on.
                        rewriteDexLoaderConstructor(instruction, always)?.let { return it }

                        val move = when (instruction) {
                            is Instruction12x -> if (instruction.opcode == Opcode.MOVE_OBJECT) {
                                instruction.registerA to instruction.registerB
                            } else null
                            is Instruction22x -> if (instruction.opcode == Opcode.MOVE_OBJECT_FROM16) {
                                instruction.registerA to instruction.registerB
                            } else null
                            is Instruction32x -> if (instruction.opcode == Opcode.MOVE_OBJECT_16) {
                                instruction.registerA to instruction.registerB
                            } else null
                            else -> null
                        }
                        if (move != null) {
                            val objectId = pendingDexLoaderObjects[move.second]
                            pendingDexLoaderObjects.remove(move.first)
                            if (objectId != null) {
                                pendingDexLoaderObjects[move.first] = objectId
                            }
                        } else if (pendingDexLoaderObjects.isNotEmpty()) {
                            val receiver = when (instruction) {
                                is Instruction35c -> if (instruction.opcode == Opcode.INVOKE_DIRECT &&
                                    instruction.registerCount > 0
                                ) instruction.registerC else null
                                is Instruction3rc -> if (instruction.opcode == Opcode.INVOKE_DIRECT_RANGE &&
                                    instruction.registerCount > 0
                                ) instruction.startRegister else null
                                else -> null
                            }
                            val objectId = receiver?.let { pendingDexLoaderObjects[it] }
                            if (objectId != null) {
                                val rewrittenConstructor = rewriteDexLoaderConstructor(instruction, substitutes)
                                if (rewrittenConstructor != null) {
                                    pendingDexLoaderObjects.entries.removeAll { it.value == objectId }
                                    return rewrittenConstructor
                                }
                            }
                        }
                        redirect(instruction, lineage)?.let { return it }
                        val path = pathOf(instruction) ?: return super.rewrite(instruction)
                        val replacement = rewritePath(path, rules)
                        if (replacement == path) {
                            return super.rewrite(instruction)
                        }
                        return when (instruction) {
                            is Instruction21c -> ImmutableInstruction21c(
                                Opcode.CONST_STRING,
                                instruction.registerA,
                                ImmutableStringReference(replacement),
                            )
                            is Instruction31c -> ImmutableInstruction31c(
                                Opcode.CONST_STRING_JUMBO,
                                instruction.registerA,
                                ImmutableStringReference(replacement),
                            )
                            else -> super.rewrite(instruction)
                        }
                    }
                }
            }
        })
        onStage?.invoke(LaunchStage.DEX_REWRITE)
        // GuestInMemoryDexClassLoader cannot extend the final platform class,
        // so a class that names InMemoryDexClassLoader anywhere but its `new`
        // keeps the platform's: the verifier would reject it otherwise.
        val (keepsInMemory, rest) = changed.partition(::namesInMemoryLoader)
        fun rewriteAll(types: List<ClassDef>, substitutes: Map<String, String>) =
            types.map { type ->
                val moved = rewriter(substitutes, null).classDefRewriter.rewrite(type)
                if (type.superclass !in substitutes) {
                    return@map moved
                }
                val constructors = rewriter(substitutes, type.superclass).classDefRewriter.rewrite(type).methods
                    .filter { it.name == "<init>" }
                ImmutableClassDef(
                    moved.type, moved.accessFlags, moved.superclass, moved.interfaces, moved.sourceFile,
                    moved.annotations, moved.fields, moved.methods.filter { it.name != "<init>" } + constructors,
                )
            }
        write(
            patch,
            dex.opcodes,
            rewriteAll(rest, CONSTRUCTOR_SUBSTITUTES) +
                rewriteAll(keepsInMemory, CONSTRUCTOR_SUBSTITUTES - IN_MEMORY_DEX_CLASS_LOADER_CLASS),
        )
        onStage?.invoke(LaunchStage.DEX_WRITE)
        ArmbatLog.i(
            "Armbat",
            "dex paths: ${file.name} patched, ${changed.size} of ${dex.classes.size} classes " +
                "in ${patch.name} (${patch.length() / 1024} KB)",
        )
        return patch
    }

    /**
     * Whether `type` uses InMemoryDexClassLoader as a type anywhere but in
     * `new` and its constructor call: a field, a signature, a cast or a call
     * on it. Such code needs the platform's class, which is final.
     */
    private fun namesInMemoryLoader(type: com.android.tools.smali.dexlib2.iface.ClassDef): Boolean {
        fun names(descriptor: String?) = descriptor?.trimStart('[') == IN_MEMORY_DEX_CLASS_LOADER_CLASS
        if (names(type.superclass) || type.interfaces.any(::names) || type.fields.any { names(it.type) }) {
            return true
        }
        for (method in type.methods) {
            if (names(method.returnType) || method.parameterTypes.any { names(it.toString()) }) {
                return true
            }
            for (instruction in method.implementation?.instructions ?: continue) {
                when (val reference = (instruction as? ReferenceInstruction)?.reference) {
                    is TypeReference -> if (names(reference.type) && instruction.opcode != Opcode.NEW_INSTANCE) {
                        return true
                    }
                    is MethodReference -> if (
                        (names(reference.definingClass) && reference.name != "<init>") ||
                        names(reference.returnType) ||
                        reference.parameterTypes.any { names(it.toString()) }
                    ) {
                        return true
                    }
                    is com.android.tools.smali.dexlib2.iface.reference.FieldReference ->
                        if (names(reference.type) || names(reference.definingClass)) {
                            return true
                        }
                }
            }
        }
        return false
    }

    /** Every class of `dex` that [classChanges] says yes to, and few others. */
    internal fun suspects(dex: DexBackedDexFile, rules: List<Pair<String, String>>, lineage: Lineage): Collection<ClassDef> {
        val sizes = IntArray(256) { dex.opcodes.getOpcodeByValue(it)?.format?.size ?: 0 }
        val wanted = GuestDexScan.Wanted(rules.map { it.first }, CONSTRUCTOR_SUBSTITUTES.keys, MOVED_CLASSES, UI_METHODS)
        val found = GuestDexScan.suspects(dex.buffer.buf, wanted, sizes) { moves(dex.methodSection[it], lineage) }
            ?: return dex.classes
        return found.indices.filter { found[it] }.map { dex.classSection[it] }
    }

    /**
     * Whether the rewrite changes any instruction of `type`: the same tests
     * the instruction rewriter applies. A DexClassLoader constructor is only
     * rewritten after its allocation, so the allocation alone marks the class.
     */
    internal fun classChanges(
        type: com.android.tools.smali.dexlib2.iface.ClassDef,
        rules: List<Pair<String, String>>,
        lineage: Lineage,
    ): Boolean {
        if (type.staticFields.any { field -> firstText(field)?.let { rewritePath(it, rules) != it } == true }) {
            return true
        }
        for (method in type.methods) {
            val code = method.implementation ?: continue
            for (instruction in code.instructions) {
                if (instruction is Instruction21c && instruction.opcode == Opcode.NEW_INSTANCE &&
                    (instruction.reference as? TypeReference)?.type in CONSTRUCTOR_SUBSTITUTES
                ) {
                    return true
                }
                if (redirect(instruction, lineage) != null) {
                    return true
                }
                val path = pathOf(instruction) ?: continue
                if (rewritePath(path, rules) != path) {
                    return true
                }
            }
        }
        return false
    }

    /**
     * The class path of a cache directory: the archive's dex in the order a
     * device reads them, each behind its own patch, whose classes shadow the
     * originals, then the container's platform dex. A patch ahead of an
     * earlier dex would hide that dex's class of the same name.
     */
    private fun classPath(directory: File, entries: List<DexEntry>): List<File> =
        entries.flatMap { entry ->
            listOfNotNull(File(directory, PATCH_PREFIX + entry.name).takeIf { it.isFile }, File(directory, entry.name))
        } + File(directory, PLATFORM_DEX)

    /** The dex files ART loads: classes.dex, classes2.dex, ... up to the first number missing. */
    private fun dexEntries(apk: File): List<DexEntry> = ZipFile(apk).use { zip ->
        generateSequence(1) { it + 1 }
            .map { zip.getEntry(if (it == 1) "classes.dex" else "classes$it.dex") }
            .takeWhile { it != null }
            .map { DexEntry(it!!.name, it.crc, it.size) }
            .toList()
    }

    /**
     * The launch directory's key: what the class path a launch loads depends
     * on. That is the stored rewrite's inputs (rewriter, platform, archive dex,
     * package, log tags) plus this install's own paths, which the class path
     * holds filled in, and the digest of the container's platform dex, which it
     * holds a copy of. The archive's dex is named by the CRCs in its ZIP
     * directory here, so a launch that hits reads no dex bytes; the stored
     * rewrite hashes them.
     */
    private fun cacheKey(
        packageName: String,
        paths: Paths,
        platformDex: String,
        entries: List<DexEntry>,
    ): String {
        val raw = buildString {
            append(CACHE_VERSION).append('|')
            append(BuildConfig.DEX_REWRITER).append('|')
            append(Build.FINGERPRINT).append('|')
            append(platformDex).append('|')
            append(packageName).append('|')
            append(paths.data).append('|')
            append(paths.obb).append('|')
            append(paths.cpuInfo).append('|')
            append(paths.external).append('|')
            append(GuestLog.tags.sorted().joinToString(",")).append('|')
            for (entry in entries) {
                append(entry.name).append(':').append(entry.crc).append(':').append(entry.size).append('|')
            }
        }
        return hex(MessageDigest.getInstance("SHA-256").digest(raw.toByteArray(Charsets.UTF_8))).take(32)
    }

    @Volatile
    private var platformDex: String? = null

    /** The digest of the container's guestplatform.dex, read once per process. */
    private fun platformDexDigest(host: Context): String = platformDex ?: run {
        val digest = MessageDigest.getInstance("SHA-256")
        host.assets.open(PLATFORM_DEX).use { digest.update(it.readBytes()) }
        hex(digest.digest()).also { platformDex = it }
    }

    /** Whether every file the marker lists is there and as long as it was: a phone that dies leaves short ones. */
    private fun isComplete(directory: File, names: List<String>): Boolean {
        val sizes = readSizes(File(directory, CACHE_MARKER)) ?: return false
        return names.all { it in sizes } && sizes.all { (name, size) -> File(directory, name).length() == size }
    }

    /** A marker: "<size> <file>" lines and a last one that tells a whole marker from a cut one. */
    private fun writeSizes(marker: File, files: List<File>) =
        marker.writeText(files.joinToString("") { "${it.length()} ${it.name}\n" } + "end\n")

    private fun readSizes(marker: File): Map<String, Long>? {
        val text = runCatching { marker.readText() }.getOrNull()?.takeIf { it.endsWith("end\n") } ?: return null
        return text.removeSuffix("end\n").lines().filter { it.isNotEmpty() }
            .associate { it.substringAfter(' ') to it.substringBefore(' ').toLong() }
    }

    private fun build(
        host: Context,
        apk: File,
        packageName: String,
        paths: Paths,
        root: File,
        directory: File,
        entries: List<DexEntry>,
        onStage: ((LaunchStage) -> Unit)?,
        spare: Spare?,
    ): List<File> {
        val temporary = File(root, "$TEMPORARY_PREFIX${System.nanoTime()}-${android.os.Process.myPid()}")
        temporary.deleteRecursively()
        if (!temporary.mkdirs()) {
            throw IOException(host.getString(R.string.error_dex_create, temporary.path))
        }
        // A dex takes its own size twice while it is rewritten, and the classes
        // made of it some more.
        val crew = Crew.of(3 * (entries.maxOfOrNull { it.size } ?: 0), spare)
        try {
            ZipFile(apk).use { zip ->
                crew.map(entries) { entry ->
                    val target = File(temporary, entry.name)
                    val source = zip.getEntry(entry.name)
                        ?: throw IOException(host.getString(R.string.error_dex_missing, entry.name))
                    zip.getInputStream(source).use { input ->
                        target.outputStream().use { output -> input.copyTo(output) }
                    }
                }
            }
            // Every dex is out before the first rewrite: a class in one may
            // extend a class in another, and the lineage reads them all.
            val dexFiles = entries.map { File(temporary, it.name) }
            val patches = storedRewrite(host, packageName, paths, dexFiles, crew, onStage)
            crew.map(patches) { stored -> instantiate(stored, File(temporary, stored.name), paths) }
            dexFiles.forEach { it.setReadOnly() }
            val platform = File(temporary, PLATFORM_DEX)
            host.assets.open(PLATFORM_DEX).use { input ->
                platform.outputStream().use { output -> input.copyTo(output) }
            }
            platform.setReadOnly()
            // The marker is written last: a crash in the middle leaves a
            // directory that the next launch deletes instead of loading.
            writeSizes(File(temporary, CACHE_MARKER), temporary.listFiles().orEmpty().toList())
            val names = entries.map { it.name } + PLATFORM_DEX
            if (isComplete(directory, names)) {
                // A guest service slot's process built the same directory
                // meanwhile; it may already be loading from it.
                temporary.deleteRecursively()
            } else {
                directory.deleteRecursively()
                if (!temporary.renameTo(directory) && !isComplete(directory, names)) {
                    throw IOException(host.getString(R.string.error_dex_publish, directory.path))
                }
                temporary.deleteRecursively()
            }
            val now = System.currentTimeMillis()
            root.listFiles()?.forEach { sibling ->
                // Another process's build in progress is left alone; one that
                // died long ago is not.
                val building = sibling.name.startsWith(TEMPORARY_PREFIX) && GuestDexStore.isInWork(sibling) &&
                    now - sibling.lastModified() < STALE_BUILD_MS
                if (sibling != directory && !building) {
                    sibling.deleteRecursively()
                }
            }
            return classPath(directory, entries)
        } catch (error: Throwable) {
            temporary.deleteRecursively()
            throw error
        }
    }

    private const val STALE_BUILD_MS = 60 * 60 * 1000L

    /**
     * Changes the constructor paired with a rewritten allocation of a
     * CONSTRUCTOR_SUBSTITUTES class. The replacement subclasses the framework
     * class, so guest code can continue to hold it and pass it anywhere the
     * framework type is expected.
     */
    private fun rewriteDexLoaderConstructor(
        instruction: Instruction,
        substitutes: Map<String, String>,
    ): Instruction? {
        val reference = (instruction as? ReferenceInstruction)?.reference as? MethodReference
            ?: return null
        val substitute = substitutes[reference.definingClass]
        if (substitute == null || reference.name != "<init>") {
            return null
        }
        val target = ImmutableMethodReference(
            substitute,
            reference.name,
            reference.parameterTypes,
            reference.returnType,
        )
        return when (instruction) {
            is Instruction35c -> if (
                instruction.opcode == Opcode.INVOKE_DIRECT &&
                instruction.registerCount > 0
            ) {
                ImmutableInstruction35c(
                    instruction.opcode,
                    instruction.registerCount,
                    instruction.registerC,
                    instruction.registerD,
                    instruction.registerE,
                    instruction.registerF,
                    instruction.registerG,
                    target,
                )
            } else null
            is Instruction3rc -> if (
                instruction.opcode == Opcode.INVOKE_DIRECT_RANGE &&
                instruction.registerCount > 0
            ) {
                ImmutableInstruction3rc(
                    instruction.opcode,
                    instruction.startRegister,
                    instruction.registerCount,
                    target,
                )
            } else null
            else -> null
        }
    }

    /** The text a static field starts with: `static String DIR = "/sdcard/x"` has no const-string. */
    private fun firstText(field: Field): String? = (field.initialValue as? StringEncodedValue)?.value

    /** Passes the text each static field starts with through `change`. */
    private fun firstValues(rewriters: Rewriters, change: (String) -> String): Rewriter<Field> =
        object : FieldRewriter(rewriters) {
            override fun rewrite(field: Field): Field {
                val text = firstText(field)
                val changed = text?.let(change)
                if (changed == null || changed == text) {
                    return super.rewrite(field)
                }
                return ImmutableField(
                    field.definingClass,
                    field.name,
                    field.type,
                    field.accessFlags,
                    ImmutableStringEncodedValue(changed),
                    field.annotations,
                    field.hiddenApiRestrictions,
                )
            }
        }

    /** The value of a const-string/const-string/jumbo, or null for anything else. */
    private fun pathOf(instruction: Instruction): String? {
        if (instruction is Instruction21c && instruction.opcode == Opcode.CONST_STRING) {
            return (instruction.reference as? StringReference)?.string
        }
        if (instruction is Instruction31c && instruction.opcode == Opcode.CONST_STRING_JUMBO) {
            return (instruction.reference as? StringReference)?.string
        }
        return null
    }

    /**
     * Redirects a framework call whose answer must describe the guest.
     *
     * PendingIntent: the archive predates explicit mutability, the framework
     *   reads the requirement from the process (the container's current SDK)
     *   and the factory throws before the guest sees an object, so
     *   [GuestPendingIntents] supplies the flags.
     * Environment: the shared storage root is the real device's, so paths the
     *   archive builds from it name no package; [GuestEnvironment] answers
     *   with the guest's tree instead.
     * Log.isLoggable, only while [GuestLog]'s switch is on: a guest SDK's
     *   debug lines are gated on a system property the guest cannot set.
     *
     * VideoView: the platform opens `android.resource://<package>/...`
     *   through the device's package manager, where a guest is not installed;
     *   [GuestMedia] plays the archive's own copy.
     *
     * Process.killProcess/sendSignal, System.exit, Runtime.exit/halt: an
     *   archive that ends its own process leaves nothing behind but the
     *   platform's "signal 9", and the log records still queued die with it;
     *   [GuestProcess] writes why and from where, flushes, then does the call.
     *
     * ActivityManager.getHistoricalProcessExitReasons/getRunningAppProcesses,
     *   Application.getProcessName, Process.myProcessName: the process is the
     *   container's while the guest's context names the archive's package;
     *   [GuestProcess] answers as the archive's process.
     *
     * PackageItemInfo.loadIcon: a maker's framework may ask the PackageManager
     *   through a hidden method of its own, which the guest's does not have;
     *   [GuestIcons] hands the platform its own manager.
     *
     * Process.is64Bit, System.getenv(String): the process is 64-bit, the guest
     *   a 32-bit ARM one; [GuestProcess] answers false and, for LD_LIBRARY_PATH,
     *   the guest's 32-bit system library folder, so SoLoader picks the
     *   armeabi-v7a libraries and finds the system libraries they need.
     *
     * WebChromeClient.onConsoleMessage, as a super call: the page's console
     *   reaches logcat only, where a phone's per-process quota drops it during
     *   a busy start; a client that hands the message on to its base class
     *   (Cordova's does) gives it to [GuestWebConsole], which writes it into
     *   the log and then does what the base class does.
     *
     * Activity.showDialog, Dialog.show, Toast.show: a guest thread that
     *   prepared a Looper and never loops it cannot show a window. [GuestUi]
     *   moves a managed dialog to the main thread and logs the rest. These are
     *   instance calls named on any subclass, so [Lineage] decides which
     *   framework type the call site's class is.
     *
     * Notification.Builder.setCustomContentView/setCustomBigContentView/
     *   setCustomHeadsUpContentView/setContent: views with the archive's
     *   layout make a notification the shade cannot inflate, and the system
     *   kills the app that posts one; [GuestRemoteViews] drops them.
     *
     * AlarmManager.cancel(PendingIntent), canScheduleExactAlarms and the exact
     *   PendingIntent alarms: the platform answers by the process's target
     *   SDK; [GuestAlarms] answers by the archive's.
     *
     * NotificationManager.notify and cancel(int): a notification without a channel from an
     *   archive that targets below 26 goes to a default channel on a phone and
     *   is dropped for the container; [GuestNotifications] gives it one.
     *
     * AccountManager calls that add, remove or read accounts: the platform
     *   gives a type to the installed package whose authenticator declares
     *   it, and the archive is not installed, so even its own type refuses
     *   it; [GuestAccounts] keeps the accounts of the archive's own types.
     *
     * Class.getDeclaredField(String): the platform hides its private fields by
     *   the caller's target SDK, which in the container is the current one;
     *   [GuestReflection] finds a platform field the archive's older target
     *   could still see (Adobe Reader's Calligraphy: LayoutInflater's
     *   mConstructorArgs).
     *
     * UserManager.getApplicationRestrictions(String),
     *   RestrictionsManager.getManifestRestrictions: the platform answers by
     *   package name and the archive's is not the process's, so asking about
     *   itself throws (Dropbox, Adobe Reader); [GuestRestrictions] answers.
     *
     * DexFile.loadClass/loadClassBinaryName: a dex the guest unpacks and opens
     *   as a DexFile for a loader of its own never passes through a
     *   DexClassLoader, so nothing rewrote it (Facebook Lite's
     *   PendingIntent.getBroadcast threw); [GuestDexFiles] asks its rewrite
     *   first.
     *
     * Geocoder.getFromLocation/getFromLocationName: the location service
     *   refuses the archive's package name for this uid (Opera Mini);
     *   [GuestGeocoder] has the geocoder ask as the container.
     *
     * ShortcutManager's dynamic and pinned shortcuts: the platform refuses a
     *   shortcut built from the archive's context; [GuestShortcuts] keeps them.
     *
     * URL.openConnection(): HttpURLConnection follows no redirect from http to
     *   https, which is all some game servers still answer (Asphalt 8's data);
     *   [GuestHttp] follows that one too.
     *
     * GoogleCloudMessaging.register(String...): the archive's own copy of
     *   Google's push library throws a NullPointerException where no Google
     *   services are installed (Kendall & Kylie); [GuestPush] gives the
     *   IOException the library promises. It takes the receiver as Object,
     *   because the class is the archive's.
     *
     * SplashScreen.setSplashScreenTheme(int): the platform looks the theme up
     *   in the resources of the activity it knows, the container's, and throws
     *   (ZArchiver 1.0.10); [GuestSplash] leaves it out.
     *
     * The static replacements keep the same name and prototype, so the call
     * site needs no other change; the instance ones (VideoView, Runtime,
     * AlarmManager, ActivityManager, NotificationManager, AccountManager,
     * WebChromeClient, Notification.Builder, Class, UserManager,
     * RestrictionsManager, DexFile, Geocoder, ShortcutManager, SplashScreen) take the
     * receiver as their first argument and become a static call on the same
     * registers.
     */
    internal fun redirect(instruction: Instruction, lineage: Lineage): Instruction? {
        val reference = (instruction as? ReferenceInstruction)?.reference
            as? MethodReference ?: return null
        uiRedirect(instruction, reference, lineage)?.let { return it }
        if (reference.definingClass !in MOVED_CLASSES) {
            return null
        }
        // Which instance calls move, and through which opcode: a VideoView or
        // Runtime call from a subclass's invoke-super stays a super call, while
        // for WebChromeClient the super call is the only one that moves.
        val (instanceHelper, opcode, rangeOpcode) = when (reference.definingClass) {
            GOOGLE_API_AVAILABILITY_CLASS -> Triple(
                GUEST_ERROR_DIALOG.takeIf {
                    reference.name == "getErrorDialog" && reference.returnType == DIALOG_CLASS &&
                        reference.parameterTypes.map { it.toString() } in ERROR_DIALOG_PARAMETERS
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            VIDEO_VIEW_CLASS -> Triple(
                GUEST_MEDIA.takeIf { reference.name in VIDEO_VIEW_METHODS },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            RUNTIME_CLASS -> Triple(
                when {
                    reference.name in RUNTIME_METHODS -> GUEST_PROCESS
                    isLoad(reference) -> GUEST_LIBRARIES
                    else -> null
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            ALARM_MANAGER_CLASS -> Triple(
                GUEST_ALARMS.takeIf {
                    reference.parameterTypes.map { it.toString() } == ALARM_MANAGER_METHODS[reference.name]
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            ACTIVITY_MANAGER_CLASS -> Triple(
                GUEST_PROCESS.takeIf { reference.name in ACTIVITY_MANAGER_METHODS },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            NOTIFICATION_BUILDER_CLASS -> Triple(
                GUEST_REMOTE_VIEWS_CLASS.takeIf {
                    reference.name in NOTIFICATION_BUILDER_METHODS &&
                        reference.parameterTypes.map { it.toString() } == listOf(REMOTE_VIEWS_CLASS)
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            NOTIFICATION_MANAGER_CLASS -> Triple(
                GUEST_NOTIFICATIONS.takeIf {
                    val parameters = reference.parameterTypes.map { it.toString() }
                    when (reference.name) {
                        "notify" -> parameters in NOTIFICATION_MANAGER_METHODS
                        "cancel" -> parameters == listOf("I") || parameters == listOf(STRING_CLASS, "I")
                        else -> false
                    }
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            GEOCODER_CLASS -> Triple(
                GUEST_GEOCODER.takeIf { reference.name in GEOCODER_METHODS },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            SHORTCUT_MANAGER_CLASS -> Triple(
                GUEST_SHORTCUTS.takeIf { reference.name in SHORTCUT_MANAGER_METHODS },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            ACCOUNT_MANAGER_CLASS -> Triple(
                GUEST_ACCOUNTS.takeIf {
                    (reference.name to reference.parameterTypes.map { it.toString() }) in ACCOUNT_MANAGER_METHODS
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            WEB_CHROME_CLIENT_CLASS -> Triple(
                GUEST_WEB_CONSOLE.takeIf { reference.name == "onConsoleMessage" },
                Opcode.INVOKE_SUPER,
                Opcode.INVOKE_SUPER_RANGE,
            )
            CLASS_CLASS -> Triple(
                GUEST_REFLECTION.takeIf {
                    reference.name == "getDeclaredField" &&
                        reference.parameterTypes.map { it.toString() } == listOf(STRING_CLASS)
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            USER_MANAGER_CLASS -> Triple(
                GUEST_RESTRICTIONS.takeIf {
                    reference.name == "getApplicationRestrictions" &&
                        reference.parameterTypes.map { it.toString() } == listOf(STRING_CLASS)
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            RESTRICTIONS_MANAGER_CLASS -> Triple(
                GUEST_RESTRICTIONS.takeIf { reference.name == "getManifestRestrictions" },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            URL_CLASS -> Triple(
                GUEST_HTTP.takeIf { reference.name == "openConnection" && reference.parameterTypes.isEmpty() },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            CLOUD_MESSAGING_CLASS -> Triple(
                GUEST_PUSH.takeIf {
                    reference.name == "register" &&
                        reference.parameterTypes.map { it.toString() } == listOf("[$STRING_CLASS")
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            SPLASH_SCREEN_CLASS -> Triple(
                GUEST_SPLASH.takeIf {
                    reference.name == "setSplashScreenTheme" && reference.parameterTypes.map { it.toString() } == listOf("I")
                },
                Opcode.INVOKE_INTERFACE,
                Opcode.INVOKE_INTERFACE_RANGE,
            )
            DEX_FILE_CLASS -> Triple(
                GUEST_DEX_FILES.takeIf {
                    (reference.name to reference.parameterTypes.map { it.toString() }) in DEX_FILE_METHODS
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            in PACKAGE_ITEM_CLASSES -> Triple(
                GUEST_ICONS.takeIf {
                    reference.name == "loadIcon" &&
                        reference.parameterTypes.map { it.toString() } == listOf(PACKAGE_MANAGER_CLASS)
                },
                Opcode.INVOKE_VIRTUAL,
                Opcode.INVOKE_VIRTUAL_RANGE,
            )
            else -> Triple(null, null, null)
        }
        if (opcode != null) {
            instanceHelper ?: return null
            val receiver = when (instanceHelper) {
                GUEST_ICONS -> PACKAGE_ITEM_CLASS
                GUEST_PUSH, GUEST_ERROR_DIALOG -> ANY_CLASS
                else -> reference.definingClass
            }
            val target = ImmutableMethodReference(
                instanceHelper,
                reference.name,
                listOf(receiver) + reference.parameterTypes.map { it.toString() },
                reference.returnType,
            )
            return when {
                instruction is Instruction35c && instruction.opcode == opcode ->
                    ImmutableInstruction35c(
                        Opcode.INVOKE_STATIC,
                        instruction.registerCount,
                        instruction.registerC,
                        instruction.registerD,
                        instruction.registerE,
                        instruction.registerF,
                        instruction.registerG,
                        target,
                    )
                instruction is Instruction3rc && instruction.opcode == rangeOpcode ->
                    ImmutableInstruction3rc(
                        Opcode.INVOKE_STATIC_RANGE,
                        instruction.startRegister,
                        instruction.registerCount,
                        target,
                    )
                else -> null
            }
        }
        val helper = when (reference.definingClass) {
            PENDING_INTENT_CLASS ->
                GUEST_PENDING_INTENTS.takeIf { reference.name in PENDING_INTENT_FACTORIES }
            ENVIRONMENT_CLASS ->
                GUEST_ENVIRONMENT.takeIf { reference.name in ENVIRONMENT_METHODS }
            PROCESS_CLASS ->
                GUEST_PROCESS.takeIf { reference.name in PROCESS_METHODS }
            SYSTEM_CLASS -> when {
                reference.name == "exit" -> GUEST_PROCESS
                // getenv() with no name returns the whole map and is left alone.
                reference.name == "getenv" && reference.parameterTypes.size == 1 -> GUEST_PROCESS
                isLoad(reference) -> GUEST_LIBRARIES
                else -> null
            }
            APPLICATION_CLASS ->
                GUEST_PROCESS.takeIf { reference.name == "getProcessName" && reference.parameterTypes.isEmpty() }
            LOG_CLASS ->
                GUEST_LOG.takeIf { reference.name == "isLoggable" && GuestLog.tags.isNotEmpty() }
            else -> null
        } ?: return null
        val target = ImmutableMethodReference(
            helper,
            reference.name,
            reference.parameterTypes,
            reference.returnType,
        )
        return when (instruction) {
            is Instruction35c -> ImmutableInstruction35c(
                instruction.opcode,
                instruction.registerCount,
                instruction.registerC,
                instruction.registerD,
                instruction.registerE,
                instruction.registerF,
                instruction.registerG,
                target,
            )
            is Instruction3rc -> ImmutableInstruction3rc(
                instruction.opcode,
                instruction.startRegister,
                instruction.registerCount,
                target,
            )
            else -> null
        }
    }

    /** Whether [redirect] moves any call of the method. */
    private fun moves(reference: MethodReference, lineage: Lineage): Boolean =
        CALLS.any { redirect(ImmutableInstruction35c(it, 0, 0, 0, 0, 0, 0, reference), lineage) != null } ||
            RANGE_CALLS.any { redirect(ImmutableInstruction3rc(it, 0, 0, reference), lineage) != null }

    /** Only Google's two error fragments, with their manager and tag. */
    private fun isGoogleErrorFragmentShow(reference: MethodReference, parameters: List<String>): Boolean =
        reference.name == "show" && reference.returnType == "V" &&
            when (reference.definingClass) {
                GOOGLE_ERROR_FRAGMENT_CLASS -> parameters == listOf(FRAGMENT_MANAGER_CLASS, STRING_CLASS)
                GOOGLE_SUPPORT_ERROR_FRAGMENT_CLASS ->
                    parameters == listOf(SUPPORT_FRAGMENT_MANAGER_CLASS, STRING_CLASS)
                else -> false
            }

    /** A call can name the game's subclass even when it inherits the platform method. */
    private fun uiRedirect(
        instruction: Instruction,
        reference: MethodReference,
        lineage: Lineage,
    ): Instruction? {
        val superCall = instruction.opcode == Opcode.INVOKE_SUPER || instruction.opcode == Opcode.INVOKE_SUPER_RANGE
        if (superCall) {
            // A game's override can call Activity directly. Never dispatch that call back to the override.
            if (reference.name != "finishAffinity" || reference.definingClass != ACTIVITY_CLASS) return null
        } else if (instruction.opcode != Opcode.INVOKE_VIRTUAL && instruction.opcode != Opcode.INVOKE_VIRTUAL_RANGE) {
            return null
        }
        if (reference.name !in UI_METHODS) {
            return null
        }
        val parameters = reference.parameterTypes.map { it.toString() }
        if (isGoogleErrorFragmentShow(reference, parameters)) {
            // The Google classes live in the game's dex, so the helper takes
            // Object for both the fragment and the manager. It calls the
            // fragment's own onCancel after GuestPlayBox closes the dialog.
            val target = ImmutableMethodReference(
                GUEST_UI,
                "show",
                listOf(ANY_CLASS, ANY_CLASS, STRING_CLASS),
                "V",
            )
            return when (instruction) {
                is Instruction35c -> ImmutableInstruction35c(
                    Opcode.INVOKE_STATIC,
                    instruction.registerCount,
                    instruction.registerC,
                    instruction.registerD,
                    instruction.registerE,
                    instruction.registerF,
                    instruction.registerG,
                    target,
                )
                is Instruction3rc -> ImmutableInstruction3rc(
                    Opcode.INVOKE_STATIC_RANGE,
                    instruction.startRegister,
                    instruction.registerCount,
                    target,
                )
                else -> null
            }
        }
        val candidates = when (reference.name) {
            "finishAffinity" -> if (parameters.isEmpty() && reference.returnType == "V") listOf(ACTIVITY_CLASS) else return null
            "showDialog" -> when {
                parameters == listOf("I") && reference.returnType == "V" -> listOf(ACTIVITY_CLASS)
                parameters == listOf("I", "Landroid/os/Bundle;") && reference.returnType == "Z" ->
                    listOf(ACTIVITY_CLASS)
                else -> return null
            }
            "show" -> if (parameters.isEmpty() && reference.returnType == "V") {
                listOf(DIALOG_CLASS, TOAST_CLASS)
            } else {
                return null
            }
            else -> return null
        }
        val receiver = candidates.firstOrNull { lineage.extends(reference.definingClass, it) } ?: return null
        val target = ImmutableMethodReference(
            if (reference.name == "finishAffinity") GUEST_AFFINITY else GUEST_UI,
            if (superCall) "finishSuper" else reference.name,
            listOf(receiver) + parameters,
            reference.returnType,
        )
        return when (instruction) {
            is Instruction35c -> ImmutableInstruction35c(
                Opcode.INVOKE_STATIC,
                instruction.registerCount,
                instruction.registerC,
                instruction.registerD,
                instruction.registerE,
                instruction.registerF,
                instruction.registerG,
                target,
            )
            is Instruction3rc -> ImmutableInstruction3rc(
                Opcode.INVOKE_STATIC_RANGE,
                instruction.startRegister,
                instruction.registerCount,
                target,
            )
            else -> null
        }
    }

    /**
     * Which framework class an archive's class descends from. The archive's
     * own classes are read from its dex files, all of them, once and only when
     * a call site needs it; the chain ends at a class the archive does not
     * define, which the container's class loader knows.
     */
    internal class Lineage(private val files: List<File>, private val crew: Crew = Crew(1)) {
        /** What the classes of each dex extend. A class in two of them is the first one's. */
        private val supers: List<Map<String, String?>> by lazy {
            crew.map(files) { file ->
                val dex = runCatching { DexFileFactory.loadDexFile(file, null) }.getOrNull()
                HashMap<String, String?>().apply { dex?.classes?.forEach { putIfAbsent(it.type, it.superclass) } }
            }
        }
        private val answers = ConcurrentHashMap<Pair<String, String>, Boolean>()

        fun extends(type: String, framework: String): Boolean =
            answers.getOrPut(type to framework) { walk(type, framework) }

        private fun walk(type: String, framework: String): Boolean {
            var current = type
            repeat(MAX_DEPTH) {
                if (current == framework) {
                    return true
                }
                val dex = supers.firstOrNull { current in it }
                if (dex == null) {
                    val loaded = platformClass(current) ?: return false
                    val target = platformClass(framework) ?: return false
                    return target.isAssignableFrom(loaded)
                }
                current = dex[current] ?: return false
            }
            return false
        }

        private fun platformClass(descriptor: String): Class<*>? {
            if (!descriptor.startsWith("L") || !descriptor.endsWith(";")) {
                return null
            }
            val name = descriptor.substring(1, descriptor.length - 1).replace('/', '.')
            return runCatching { Class.forName(name, false, GuestDex::class.java.classLoader) }.getOrNull()
        }

        private companion object {
            // Deeper than any real chain; a cycle in a broken dex ends here.
            const val MAX_DEPTH = 64
        }
    }

    private fun rewritePath(value: String, rules: List<Pair<String, String>>): String {
        for ((from, to) in rules) {
            if (!value.startsWith(from)) {
                continue
            }
            // A package path ends at a separator, not in the middle of a
            // longer name.
            if (value.length > from.length && value[from.length] != '/') {
                continue
            }
            return to + value.substring(from.length)
        }
        return value
    }

    /**
     * The path rules: each literal prefix and what it becomes. `root` is this
     * install's tree as it really is; `data`, `obb`, `cpuInfo` and `external`
     * are what the rules write, the stand-ins for a stored rewrite.
     */
    private fun rules(
        packageName: String,
        root: String,
        data: String,
        obb: String,
        cpuInfo: String,
        external: String,
    ): List<Pair<String, String>> {
        // Every spelling of the shared storage root names the container's folder:
        // the same path the framework's answer is redirected to (GuestEnvironment),
        // so a literal and a composed path reach the same files. A path already
        // inside the folder is matched first and kept, or it would end up
        // nested inside itself.
        return listOf(
            // A guest that asks the kernel what its CPU can do from Java reads
            // this process's /proc/cpuinfo, which describes the phone's AArch64
            // core: an architecture of 8 and a Features line without "vfp".
            // Unity's loader reads it exactly that way, concludes the hardware is
            // unsupported and never loads its engine. The runtime writes the core
            // the JIT emulates for native readers, and this is the same file, so
            // both halves of a guest describe one CPU.
            "/proc/cpuinfo" to cpuInfo,
            // Android/data/<package> needs no rule of its own: it is a folder
            // of the tree in either layout (GuestStorage.isApart).
            root to external,
            "/data/user/0/$packageName" to data,
            "/data/data/$packageName" to data,
            "/storage/emulated/0/Android/obb/$packageName" to obb,
            "/mnt/sdcard/Android/obb/$packageName" to obb,
            "/sdcard/Android/obb/$packageName" to obb,
            "/storage/emulated/0" to external,
            "/storage/self/primary" to external,
            "/storage/sdcard0" to external,
            "/storage/sdcard" to external,
            "/mnt/sdcard" to external,
            "/sdcard" to external,
        )
    }
}
