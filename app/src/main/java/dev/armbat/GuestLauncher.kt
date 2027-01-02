// Modified for Throwback32: launch() forwards extras to the guest's start intent; each launch step is logged; NativeActivity archives without dex (hasCode=false) launch; an activity a packed archive's Application provides is loaded after that Application runs; guest activity results are logged and taken at finish(), as the platform does; guest WebViews get an empty applicationCache; finish() on an activity already ended is ignored, as the platform does; the shown activity's SurfaceViews are watched (GuestSurfaces); the guest's Resources include the WebView package's APKs; guest classes load platform first, then the archive's dex, then the container's; a guest's configuration context keeps the archive's resources, built once per configuration; the archive's own services run in this process (GuestServices); a guest context's getApplicationContext() is the archive's Application once it exists, as on the platform; a split install's libraries come from every APK of it and the guest's ApplicationInfo lists its splits; the guest class loader serves every APK entry as a resource, getResources included (ServiceLoader); GuestProcess learns the archive's package at launch; the guest's ApplicationInfo carries the archive's manifest flags (a game is not debuggable); a hosted activity's window inflater has the activity as its private factory, as Activity.attach does, so <fragment> and FragmentContainerView tags inflate; Build.CPU_ABI, CPU_ABI2, SUPPORTED_ABIS and SUPPORTED_32_BIT_ABIS name 32-bit ARM, the CPU the guest runs on; a guest activity's or fragment's requestPermissions is asked through the container's activity and its answer is dispatched back to the guest activity, which hands it to the fragment that asked (it used to reach the container's activity and stop there); a guest context's job scheduler runs the archive's jobs through the container's GuestJobService (GuestJobScheduler) where the platform's threw at their uninstalled job service; a service the archive puts in a process of its own runs in a container slot process (GuestSlots, GuestSlotService), every bindService form, bindIsolatedService and updateServiceGroup are routed, and the world helpers a slot shares (class loader, guest context, Application, ABI, stand-in libraries, process assets) are internal; the stand-in directory is rewritten only when it differs; the dev extra dev.armbat.activity starts another of the archive's activities first; an orientation a guest activity requests from code in onCreate or onResume reshapes the canvas before its window is laid out, as the platform shows such a window already turned, and a rotation hands the guest the canvas's configuration rather than the panel's; guestApplication installs the archive's content providers of its process (GuestProviders) between attachBaseContext and onCreate, as the platform does, and its manifest receivers (GuestReceivers); a guest context's getContentResolver reaches the archive's own providers (GuestContentResolver); its sendBroadcast and sendOrderedBroadcast forms reach the archive's manifest receivers; file:// URIs are allowed for archives targeting below 24, as the platform allowed them; a guest activity start that leaves the container carries the archive's own content URIs through GuestUriProxy; a guest activity's start of another application for a result (activity or IntentSender) is made under a container code and its answer dispatched back to it, and a process ended meanwhile brings the waiting activity back with its saved state; when another application started the container for a result, the archive's last activity's result goes back to it; the lifecycle steps run the platform's Pre and Post lifecycle callbacks, which AndroidX's Lifecycle needs; getObbDirs answers the guest's obb folder like getObbDir; a guest context's private storage (preferences, databases, files by name, getDir, data/no-backup/code-cache roots, ApplicationInfo.dataDir) is the guest's own tree, the folder native code maps /data/data/<package> to, with a guest's old files moved over from the container's folder by name on first use (GuestPrivateStorage); its device-protected context is the guest's too; its WINDOW_SERVICE answers the virtual screen; createPackageContext for the archive's own package answers a guest context (the platform has no such package, or has the phone's own copy); the registerReceiver forms with a permission and a handler get the same export flag as the short forms; the archive's library names (GuestLibraries) and target SDK (GuestAlarms) are recorded at launch; the guest's ApplicationInfo.nativeLibraryDir is the host directory holding the extracted armv7 libraries (guestLibraryDir), and its name is the archive's Application class; GuestDex learns the running archive at launch for the dex its code loads later (attachDynamic); a 0-byte .so entry is a placeholder and not one of the archive's library names; an activity that finished in onCreate gets no decor, as on the platform; the archive's requested permissions (archivePermissions) are recorded at launch for GuestAlarms too; a dev launch's data URI and dev.armbat.action extra become the first guest intent's data and action; GuestAccounts learns the archive at launch; presentGuestAbi also gives GuestProcess the guest's 32-bit system library folder (the runtime's sysroot), for its LD_LIBRARY_PATH.
// Also: an archive that targets below API 28 gets the platform's org.apache.http.legacy ahead of its own dex, as a device's loader has it (GuestClassLoader). The platform's read-only rule for dex files loaded at run time follows the archive's target SDK (applyReadOnlyDexRule), in slot processes too. GuestService is started when the launch begins, and the guest's first code waits until it is in the foreground (GuestService.whenForeground). An archive with an Application has no class of its activity loaded before that Application ran, so a superclass the Application provides is in place (Facebook's dex stores). A guest activity's setTheme keeps its own theme and applies the new style with force, as for a top-level activity (childTheme), and the guest context's theme starts from the platform default for the archive's target SDK. The guest class loader's parent is the platform plus, of the container, only its own classes and the platform libraries it declares (ContainerClasses), not the container's loader, so a loader the archive builds on that parent finds its own androidx (Facebook Lite). The guest context's widget service answers the archive's own providers as a device does for an app with no widgets placed (GuestAppWidgets), and its base context is a platform ContextImpl carrying the archive's resources, not the container's activity, so code that walks up to an Activity from the guest's Application does not find the container's (TikTok) and code that walks down to the bottom context reads the archive's resources there (Chrome). An implicit activity start the archive's own intent filters answer is hosted when it names the archive's package, or names none with an action of the app's own that no installed app answers (implicitArchiveActivity; Viber's splash).
// Also: dex the archive adds to its own loader's path by reflection gets its rewrite ahead of it (GuestDexElements).
// Also: a guest's start of the "all files access" Settings screen is answered inside the container (startExternal), never shown for the container.
// Also: the guest lifecycle moves the platform fragment manager as Activity.perform* does (platformFragments), so an android.app.DialogFragment shows its dialog.
// Also: the guest's onPostCreate follows its first onStart (firstStart).
// Also: the guest's onPostResume follows its onResume (platformFragments), and its DisplayManager answers the virtual screen as display 0 (GuestDisplays).
// Also: the media read permissions the platform splits from READ_EXTERNAL_STORAGE are answered from all files access like their parent (STORAGE_FROM_ALL_FILES), so Unity 5's startup permission check finds nothing to ask.
// Also: the dev launch takes `-e dev.armbat.type <mime>` with its data URI, as a file manager sends both (setDataAndType).
// Also: a launch parses the archive's manifest once instead of four times (prepare), and opens the class path on a thread of its own while the native world boots; its log line says how long that took and whether Android compiled any of it.
// Also: while a guest runs, the window asks for the panel's 60 Hz mode and not only for the rate, and the log follows the panel (GuestFrameRate); a rate chosen for the game replaces 60, for the window and for the virtual screen the guest reads.
// Also: the flags of the API 34 bindService forms are read from their field (GuestReflection); the platform blocks the getter.
// Also: an exception the archive's own activity callback throws ends the process as on a phone (crash dialog, then our crash report), instead of being logged as a failed launch.
// Also: a game stays alive behind the library (cover, bringBack; GuestPresence): it gets onPause and onStop, there and when the player leaves the container, and its surfaces go as on a phone; a second start of it only resumes it. Preferences the archive still had to write are written before the process ends (flushPreferences). Its lifecycle steps hold its own requests until they are done, and the process holds one game over all copies of the activity (GuestRequests.kt).
// Also: a guest activity has its title before its onCreate, the manifest label, as attach() gives it (giveTitle).
// Also: every activity of an archive gets the orientation its manifest declares, before its onCreate, and the one below gets its own back (GuestOrientation).
// Also: a guest's popups open on Android 12 to 15 too (GuestPopups), and its windows get Back the way its own manifest asks for (takeBackRule).
// Also: the guest's decor opens the soft keyboard while no view has the focus, keys reach the archive's input queue, and a window that asks for it makes room for the keyboard (GuestFrame).
// Also: the size of the virtual screen is GuestScreen's, and "Sharp picture" is read once per launch, so a rotation keeps the size the game started with.
// Also: a tested game starts with its tested settings (TestedSettings), and one that is too slow with them is found out (SlowGame).
// Also: a touch has the guest's pixels in every value it answers, getRawX and the finger's size too (GuestFrame.inGame).
// Also: the soft keyboard has no full-screen page of its own over the guest (GuestWindows.keepInlineIme).
package dev.armbat

import android.app.Activity
import android.app.Application
import android.app.Instrumentation
import android.app.Service
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.ContextWrapper
import android.content.Intent
import android.content.IntentFilter
import android.content.IntentSender
import android.content.ServiceConnection
import android.content.SharedPreferences
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.content.res.Resources
import android.graphics.SurfaceTexture
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.hardware.display.VirtualDisplayConfig
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import android.os.Looper
import android.view.Display
import android.view.FocusFinder
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.LayoutInflater
import android.view.MotionEvent
import android.view.Surface
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.WindowManager
import android.widget.FrameLayout
import dalvik.system.DexClassLoader
import dalvik.system.PathClassLoader
import java.io.File
import java.io.FileOutputStream
import java.net.URL
import java.util.Collections
import java.util.Enumeration
import java.util.concurrent.ExecutionException
import java.util.concurrent.FutureTask
import java.util.zip.ZipFile
import kotlin.math.ceil
import kotlin.math.min

/**
 * Runs an APK's Java part inside this process.
 *
 * The dex is loaded with DexClassLoader; the launchable Activity is instantiated
 * and given the pieces Activity.attach() would normally give it: a base context
 * whose resources come from the archive, a PhoneWindow, the application, the
 * main thread, the host's window token. The guest's decor view is then placed
 * into the host Activity's own content, so both windows share one real
 * ViewRootImpl and the framework handles drawing and touch.
 *
 * Activity.attach itself is not used: it is hidden and its parameter list changes
 * between releases. Everything here is either public API or a field that a
 * container has to set anyway.
 *
 * The guest sees a virtual display sized after the application's own era (see
 * [GuestScreen.size]), not the physical one. Old games read the display size to lay
 * out their interface and then compare raw touch coordinates against it, so both
 * have to agree, and the physical screen of a current phone is far too tall for
 * them. The guest's picture is scaled to fit and the leftover space is left
 * black; touches are translated back into the virtual space.
 *
 * The app must be debuggable: fields like Activity.mWindow and the PhoneWindow
 * class are non-SDK interfaces, and Android only lets a debuggable process reach
 * them.
 */
class GuestLauncher(private val host: Activity) {

    /**
     * DexClassLoader over the archive's dex files, plus the archive itself as a
     * source of class-path resources.
     *
     * Old games (Doodle Jump included) read their game data with
     * Class.getResourceAsStream("/assets/data/..."), which asks the defining
     * class loader, not the package's AssetManager, and ServiceLoader finds a
     * library's providers through getResources("META-INF/services/..."): ktor
     * picks its HTTP engine that way. A plain DexClassLoader only looks at its
     * parent and at the extracted dex directory, so every lookup is answered
     * from the APK's zip first, as the loader of an installed package does.
     */
    internal class GuestClassLoader(
        dexPath: String,
        optimizedDirectory: String,
        libraryPath: String?,
        container: ClassLoader,
        private val apkPath: String,
        httpLegacyJar: String? = null,
    ) : DexClassLoader(dexPath, optimizedDirectory, libraryPath, ContainerClasses(container)) {
        private val archive: String = File(apkPath).toURI().toURL().toString()

        // The platform's own loader, below the container's: on a device it is
        // the only thing between an application's dex and the boot class path,
        // apart from the shared libraries below.
        private val platform: ClassLoader = platformOf(container)

        // The platform's Apache HTTP client ([apacheHttpLegacy]): a device puts
        // it ahead of the dex of an archive that targets below API 28. Clash of
        // Clans ships the SDK's stub copies of those classes in its own dex,
        // and each of them throws "Stub!".
        private val httpLegacy: SharedLibrary? = httpLegacyJar?.let { SharedLibrary(it, platform) }

        // Dex the archive adds to this loader's path itself (Facebook's dex
        // store); each gets its rewrite ahead of it before a class is looked
        // up on the path.
        private val addedDex = GuestDexElements(this)

        override fun findClass(name: String): Class<*> {
            addedDex.sync()
            return super.findClass(name)
        }

        /**
         * An archive whose activity derives from NativeActivity expects the
         * platform class to own the native side. The platform class only knows
         * how to dlopen an arm64 library, which an armeabi-v7a archive does not
         * have, so the container ships its own: a dex next to the archive's that
         * defines android.app.NativeActivity. The runtime insists that the
         * loader resolves the name to the very class it is defining, so the
         * parent has to be skipped here and the class defined by this loader.
         *
         * Every other name is looked up as an installed application's loader
         * would: the platform first, then its shared libraries (the Apache
         * HTTP client for an archive that targets below 28), then the
         * archive's own dex. The container's libraries must not come before
         * the archive's: a guest that bundles a different androidx than ours
         * would get half its classes from each copy, and package-private
         * access between them fails (Firefox's FragmentActivity on our
         * ComponentActivity: IllegalAccessError).
         *
         * The parent is asked last, and it is not the container's loader
         * ([ContainerClasses]): an archive may put a loader of its own there
         * and build it on the parent it found.
         */
        override fun loadClass(name: String, resolve: Boolean): Class<*> {
            // Both names have to come from this dex rather than from the
            // platform: the platform's NativeActivity cannot host an arm32
            // library, and the platform's TelephonyManager refuses to answer a
            // process that targets a current SDK (see the class itself).
            if (name == NATIVE_ACTIVITY || name == TELEPHONY_MANAGER) {
                return findClass(name)
            }
            findLoadedClass(name)?.let { return it }
            try {
                return platform.loadClass(name)
            } catch (_: ClassNotFoundException) {
                // Not a platform class.
            }
            httpLegacy?.own(name)?.let { return it }
            try {
                return findClass(name)
            } catch (_: ClassNotFoundException) {
                // Not the archive's either: the parent's.
            }
            return parent.loadClass(name)
        }

        // The archive's entry names, read once.
        private val entries: Set<String> by lazy {
            runCatching {
                ZipFile(apkPath).use { zip -> zip.entries().asSequence().map { it.name }.toHashSet() }
            }.getOrDefault(emptySet())
        }

        private fun archiveResource(name: String): URL? =
            if (name in entries) URL("jar:$archive!/$name") else null

        override fun findResource(name: String): URL? =
            archiveResource(name) ?: super.findResource(name)

        override fun findResources(name: String): Enumeration<URL> =
            Collections.enumeration(listOfNotNull(archiveResource(name)) + super.findResources(name).toList())

        /**
         * The platform runs a library's JNI_OnLoad when System.loadLibrary
         * loads it, after the archive's Java code has set up the state the
         * entry reads. The stand-ins here are empty files, so the archive's own
         * entry is run now, at that same point; a library without one passes
         * through untouched.
         */
        override fun findLibrary(name: String): String? {
            ArmbatLog.i(TAG, "launch: guest System.loadLibrary($name)")
            GuestNatives.libraryLoaded(name, GuestLibraries.requester())
            return super.findLibrary(name)
        }
    }

    /**
     * A shared library's jar, asked for its own classes only: the guest
     * loader has asked the platform already.
     */
    private class SharedLibrary(jar: String, platform: ClassLoader) : PathClassLoader(jar, platform) {
        fun own(name: String): Class<*>? =
            findLoadedClass(name) ?: try {
                findClass(name)
            } catch (_: ClassNotFoundException) {
                null
            }
    }

    /**
     * The guest loader's parent: the platform, and of the container only its
     * own classes (dev.armbat.*, which the rewritten dex calls) and the
     * platform libraries it declares (org.apache.http.legacy and
     * android.test.base, each defined by a loader of its own), which
     * archives used to get from the container's loader.
     *
     * On a device an application's loader has the boot class path as its
     * parent, and archives build on that. Facebook Lite's dex loader takes
     * the parent it finds as its own parent, puts itself in its place, and
     * asks that parent before the dex it unpacked at run time, which holds
     * Facebook Lite's androidx. With the container's loader there it was
     * handed our androidx: AccessibilityNodeInfoCompat's constructor, made
     * public in Facebook's build and private in ours, threw IllegalAccessError
     * the first time accessibility asked its views. A class of the container's
     * own libraries is therefore not found here, as on a device.
     */
    private class ContainerClasses(private val container: ClassLoader) : ClassLoader(platformOf(container)) {
        override fun findClass(name: String): Class<*> {
            val type = container.loadClass(name)
            if (name.startsWith(CONTAINER_PACKAGE) || type.classLoader !== container) {
                return type
            }
            throw ClassNotFoundException(name)
        }
    }

    /** The archive's Application, shared by a guest context and every copy of it. */
    internal class ApplicationSlot {
        @Volatile var application: Application? = null

        /** What every receiver of the guest is registered with; see [GuestContext.receivers]. */
        var receivers: Context? = null
    }

    internal class GuestContext(
        base: Context,
        private val guestResources: Resources,
        private val guestLoader: ClassLoader,
        private val guestApkPath: String,
        private val guestArchive: android.content.pm.ApplicationInfo?,
        private val guestLibraryDir: String?,
        private val guestDisplay: Display,
        private val guestPackage: String,
        private val startGuest: (Intent) -> Boolean,
        private val services: GuestServices,
        private val slots: GuestSlots,
        private val guestResourcesFor: (android.content.res.Configuration) -> Resources?,
        val applicationSlot: ApplicationSlot = ApplicationSlot(),
    ) : ContextWrapper(base) {
        private var guestTheme: Resources.Theme? = null

        /**
         * Below this context is a context of the platform's own class that
         * carries the archive's resources: never the container's activity, and
         * never the container's resources.
         *
         * The guest's Application and services sit on this context. TikTok's
         * toast helper walks getBaseContext() from its Application up to "its"
         * Activity and reads "Unstable network connection" through it; Chrome's
         * launcher activity walks getBaseContext() down to the first context
         * that is no ContextWrapper and reads its own integer
         * (min_screen_width_bucket) through that context's resources. Both died
         * with Resources.NotFoundException on the container's. On a device the
         * bottom of an Application or Activity is the app's ContextImpl, with
         * the app's resources. The answer is a fresh ContextImpl of the
         * container (createConfigurationContext makes one) whose resources are
         * the archive's; when those cannot be set, the context below the
         * container's activity.
         */
        private val guestBase: Context by lazy {
            var below = super.getBaseContext()
            while (below is Activity) {
                below = below.baseContext
            }
            runCatching {
                val impl = below.createConfigurationContext(guestResources.configuration)
                check(impl !is ContextWrapper) { "${impl.javaClass.name} is a wrapper" }
                GuestReflection.getDeclaredField(impl.javaClass, "mResources")
                    .apply { isAccessible = true }
                    .set(impl, guestResources)
                impl
            }.onFailure { ArmbatLog.w(TAG, "guest context: base keeps the container's resources: $it") }
                .getOrDefault(below)
        }

        override fun getBaseContext(): Context = guestBase

        /** The context this wraps, for this context's own calls to the platform. */
        private val container: Context
            get() = super.getBaseContext()

        /**
         * A context for another configuration is still the archive's.
         *
         * Applications that pick their own language wrap their base context
         * with createConfigurationContext in attachBaseContext (Firefox's
         * LocaleAwareApplication does), and AppCompat does the same for a
         * night-mode override. Passed through to the container's context, the
         * answer carries the container's resources, and the archive's first
         * getString throws NotFoundException for an id of its own.
         */
        override fun createConfigurationContext(
            overrideConfiguration: android.content.res.Configuration,
        ): Context {
            val configuration = android.content.res.Configuration(guestResources.configuration)
            configuration.updateFrom(overrideConfiguration)
            return withBase(
                super.createConfigurationContext(overrideConfiguration),
                guestResourcesFor(configuration) ?: guestResources,
            )
        }

        /**
         * The device-protected context is the guest's too. The platform's
         * answer keeps its files in the container's device-protected folder,
         * one for every guest; the guest has no second storage area, so the
         * copy answers the same tree as this context.
         */
        override fun createDeviceProtectedStorageContext(): Context =
            withBase(super.createDeviceProtectedStorageContext(), guestResources)

        private fun withBase(base: Context, resources: Resources): Context = GuestContext(
            base,
            resources,
            guestLoader,
            guestApkPath,
            guestArchive,
            guestLibraryDir,
            guestDisplay,
            guestPackage,
            startGuest,
            services,
            slots,
            guestResourcesFor,
            applicationSlot,
        )

        /**
         * Package queries from a guest describe the archive, not the container:
         * an SDK reads its own <meta-data> and its own version through this, and
         * the platform would answer both from the container's manifest.
         */
        private val guestPackageManager: GuestPackageManager by lazy {
            GuestPackageManager(
                container.packageManager,
                guestArchive,
                guestApkPath,
                guestLibraryDir,
                container.packageName,
                File(container.filesDir, "guest-components/$guestPackage"),
            )
        }

        override fun getPackageManager(): android.content.pm.PackageManager = guestPackageManager

        /** The archive's own authorities answer from its providers (GuestProviders). */
        override fun getContentResolver(): android.content.ContentResolver = GuestProviders.resolver(container)

        /**
         * A package the device does not have answers the way the platform
         * answers for one that is not installed: with NameNotFoundException.
         *
         * The context may otherwise be built by the host, and the guest would
         * then read the phone's own copy of that package -- its resources, its
         * data, its code. An old game's bundled Google+ button asks Play
         * services for the context, resolves its own icon there, and calls
         * Resources.getDrawable(0) when only the modern package is present;
         * that exception is on the main thread and ends the process.
         *
         * The archive's own package is the guest's: the platform has no package
         * by that name (Facebook's apps ask for their own context while loading
         * their libraries and stop at "Application package ... not found"), or
         * it has the phone's native install, which is not this archive. The
         * answer is a fresh context of the container's package carrying the
         * archive's resources, as the platform gives a fresh context of the
         * same package.
         */
        override fun createPackageContext(packageName: String, flags: Int): Context {
            if (packageName == guestPackage) {
                return withBase(container.createPackageContext(container.packageName, flags), guestResources)
            }
            if (GuestPackageManager.isAbsentPackage(packageName)) {
                throw android.content.pm.PackageManager.NameNotFoundException(
                    "$packageName is not installed",
                )
            }
            return super.createPackageContext(packageName, flags)
        }

        /**
         * Granted without the platform: storage under all files access, and the
         * permissions a phone grants the archive at install that the container
         * cannot declare (GuestPackageManager.grantedAtInstall).
         */
        private fun grantedHere(permission: String): Boolean =
            grantedByAllFiles(permission) || guestPackageManager.grantedAtInstall(permission)

        /** The container holds permissions for every archive; this one has only what its manifest asks for. */
        private fun deniedHere(permission: String): Boolean =
            !grantedHere(permission) && !guestPackageManager.mayHold(permission)

        private fun refuse(permission: String, message: String?): Nothing =
            throw SecurityException("${message?.plus(": ").orEmpty()}$guestPackage does not have $permission.")

        override fun checkPermission(permission: String, pid: Int, uid: Int): Int =
            if (GuestOffline.refusesWebView(permission)) {
                android.content.pm.PackageManager.PERMISSION_DENIED
            } else if (grantedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_GRANTED
            } else if (uid == android.os.Process.myUid() && deniedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_DENIED
            } else {
                super.checkPermission(permission, pid, uid)
            }

        override fun checkCallingPermission(permission: String): Int =
            if (grantedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_GRANTED
            } else {
                super.checkCallingPermission(permission)
            }

        override fun checkCallingOrSelfPermission(permission: String): Int =
            if (grantedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_GRANTED
            } else if (android.os.Binder.getCallingUid() == android.os.Process.myUid() && deniedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_DENIED
            } else {
                super.checkCallingOrSelfPermission(permission)
            }

        override fun checkSelfPermission(permission: String): Int =
            if (GuestOffline.refusesWebView(permission)) {
                android.content.pm.PackageManager.PERMISSION_DENIED
            } else if (grantedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_GRANTED
            } else if (deniedHere(permission)) {
                android.content.pm.PackageManager.PERMISSION_DENIED
            } else {
                super.checkSelfPermission(permission)
            }

        override fun enforcePermission(
            permission: String,
            pid: Int,
            uid: Int,
            message: String?,
        ) {
            if (!grantedHere(permission)) {
                if (uid == android.os.Process.myUid() && deniedHere(permission)) refuse(permission, message)
                super.enforcePermission(permission, pid, uid, message)
            }
        }

        override fun enforceCallingPermission(permission: String, message: String?) {
            if (!grantedHere(permission)) {
                super.enforceCallingPermission(permission, message)
            }
        }

        override fun enforceCallingOrSelfPermission(permission: String, message: String?) {
            if (!grantedHere(permission)) {
                if (android.os.Binder.getCallingUid() == android.os.Process.myUid() && deniedHere(permission)) {
                    refuse(permission, message)
                }
                super.enforceCallingOrSelfPermission(permission, message)
            }
        }

        /**
         * The application info the guest sees is the archive's, with the paths
         * the container answers for it. nativeLibraryDir matters most: a Unity
         * application hands it to its native loader, which dlopens libunity.so
         * from it, and the container's own directory holds 64-bit stand-ins
         * instead of the guest's libraries.
         *
         * The presentation fields are resource ids in the archive's table and
         * have to come from the archive as well. Left as the container's they
         * point into the container's table while the platform resolves them
         * against the archive's -- Corona asks for the application name to put
         * it into its own alert and printed a colour instead.
         */
        private val guestApplicationInfo: android.content.pm.ApplicationInfo by lazy {
            val info = android.content.pm.ApplicationInfo(container.applicationInfo)
            val archive = guestArchive
            if (archive != null) {
                if (archive.metaData != null) {
                    info.metaData = android.os.Bundle(archive.metaData)
                }
                info.className = archive.className
                // The Application class name. Play services' own dialog text
                // names the app by it before trying the label (YouTube's
                // ify.a), so the container's dev.armbat.ArmbatApp showed up
                // in a guest's "relies on Google Play services" dialog.
                info.name = archive.name
                info.packageName = archive.packageName
                info.labelRes = archive.labelRes
                info.nonLocalizedLabel = archive.nonLocalizedLabel
                info.icon = archive.icon
                info.logo = archive.logo
                info.banner = archive.banner
                info.descriptionRes = archive.descriptionRes
                info.theme = archive.theme
                info.flags = GuestPackageManager.guestFlags(info.flags, archive.flags)
                // The archive's target SDK, as the package manager already
                // answers it. Framework code in the guest's own process picks
                // its compatibility behaviour from this field: FragmentManager
                // refuses an anonymous fragment only for a target above 25,
                // and Unity 5.6's permission fragment is one, so with the
                // container's target Granny never got past its permission
                // check and stayed black. Unknown (0) keeps the container's.
                if (archive.targetSdkVersion > 0) {
                    info.targetSdkVersion = archive.targetSdkVersion
                }
                takeBackRule(info, archive)
            }
            info.sourceDir = guestApkPath
            info.publicSourceDir = guestApkPath
            ApkSplits.applyTo(info, guestApkPath)
            if (guestLibraryDir != null) {
                info.nativeLibraryDir = guestLibraryDir
            }
            info.dataDir = storage.root.absolutePath
            info
        }

        /**
         * How Back reaches the guest's windows: as a key, or as the callback
         * that took its place, which the container asks for. Android looks it up
         * in the application info of a window's context. With the container's
         * answer a guest's dialog or popup never sees the key an old
         * application closes it with: Minecraft PE ends its typing on it.
         */
        private fun takeBackRule(info: android.content.pm.ApplicationInfo, archive: android.content.pm.ApplicationInfo) {
            if (android.os.Build.VERSION.SDK_INT < android.os.Build.VERSION_CODES.TIRAMISU) {
                return
            }
            runCatching {
                val flags = GuestReflection.getDeclaredField(android.content.pm.ApplicationInfo::class.java, "privateFlagsExt")
                    .apply { isAccessible = true }
                flags.setInt(
                    info,
                    flags.getInt(info) and BACK_IS_A_CALLBACK.inv() or (flags.getInt(archive) and BACK_IS_A_CALLBACK),
                )
            }.onFailure { ArmbatLog.w(TAG, "guest windows get Back as the container's do: $it") }
        }

        override fun getApplicationInfo(): android.content.pm.ApplicationInfo = guestApplicationInfo

        /**
         * The package the guest believes it is.
         *
         * Library code resolves its own resources by name -- Nimble asks the
         * framework for "components.xml" of the package it thinks it is -- and
         * the framework would look for the container's package instead, find
         * nothing and hand back a null map. Paths the guest builds from this
         * name also have to be the archive's, or they point at the container's
         * (nonexistent) external directory.
         */
        override fun getPackageName(): String = guestPackage

        /** The virtual screen the application was written for, not the panel. */
        override fun getDisplay(): Display = guestDisplay

        override fun getResources(): Resources = guestResources

        /**
         * The application context is the archive's Application, as on the
         * platform: Firefox casts it to FenixApplication from its own
         * Application.onCreate. Until that Application exists this context
         * stands in, because the application context of a guest has to resolve
         * the archive's resources: SDKs inflate their own layouts and read
         * their own strings through it, and the container's resources do not
         * contain those ids.
         */
        override fun getApplicationContext(): Context = applicationSlot.application ?: this

        /**
         * A cloned inflater, so layouts referenced by the archive's ids are
         * inflated with the archive's resources instead of the container's.
         */
        private val guestInflater: android.view.LayoutInflater by lazy {
            android.view.LayoutInflater.from(container).cloneInContext(this)
        }

        /**
         * The phone the archive sees. It has to be the guest's own class, not
         * the platform's: the archive's code casts what it gets to the
         * TelephonyManager its class loader resolves, and on a current platform
         * the real one throws a SecurityException at the identifiers that this
         * era of application reads before it does anything else.
         */
        private val guestTelephony: Any? by lazy {
            runCatching {
                guestLoader.loadClass(TELEPHONY_MANAGER)
                    .getDeclaredConstructor()
                    .newInstance()
            }.getOrNull()
        }

        /**
         * The archive's job services are not installed, so its jobs are
         * scheduled for the container's GuestJobService, which runs them in
         * the archive's service here; see GuestJobScheduler.
         */
        private val guestJobScheduler by lazy { GuestJobScheduler(this, guestPackage) }

        /**
         * The window manager of an Application or Service context answers the
         * virtual screen, like the guest Activity's ([guestWindowManager]):
         * engines size their surface and map touches from whichever context
         * they hold, and the container's answer is the panel. Views added
         * through it go to the virtual screen as well.
         */
        private val guestWindows: WindowManager? by lazy {
            runCatching {
                container.createDisplayContext(guestDisplay).getSystemService(WindowManager::class.java)
            }.onFailure { ArmbatLog.w(TAG, "guest context keeps the container's window manager: $it") }
                .getOrNull()
        }

        /** Display 0 is the virtual screen too; a slot's guest has the panel itself. */
        private val guestDisplays: DisplayManager? by lazy {
            if (guestDisplay.displayId == Display.DEFAULT_DISPLAY) null else GuestDisplays.manager(container, guestDisplay)
        }

        override fun getSystemService(name: String): Any? = when (name) {
            LAYOUT_INFLATER_SERVICE -> guestInflater
            android.content.Context.TELEPHONY_SERVICE -> guestTelephony ?: super.getSystemService(name)
            android.content.Context.JOB_SCHEDULER_SERVICE -> guestJobScheduler
            WINDOW_SERVICE -> guestWindows ?: super.getSystemService(name)
            DISPLAY_SERVICE -> guestDisplays ?: super.getSystemService(name)
            APPWIDGET_SERVICE -> (super.getSystemService(name) as? android.appwidget.AppWidgetManager)
                ?.let { GuestAppWidgets.install(it, guestPackage) }
            APP_OPS_SERVICE -> (super.getSystemService(name) as? android.app.AppOpsManager)
                ?.let { GuestAppOps.install(it, guestPackage) { permission -> grantedHere(permission) } }
            CONNECTIVITY_SERVICE -> (super.getSystemService(name) as? android.net.ConnectivityManager)
                ?.let { GuestOffline.connectivity(it) }
            else -> super.getSystemService(name)
        }

        override fun getAssets() = guestResources.assets

        override fun getClassLoader(): ClassLoader = guestLoader

        /**
         * Old games locate their raw data inside the package by seeking in the
         * package file: they take the asset's offset from the real asset manager
         * and read it from getPackageResourcePath(). Answering with the container
         * would point those reads into the container's own APK  Doodle Jump
         * reads its sound bank that way and turns into white noise without this.
         */
        /**
         * The framework always answers with an existing private directory and
         * creates it on demand; a portable runtime such as HockeyApp's setup
         * code stores the path at startup and dies later if it is null.
         *
         * The directory is the guest's own folder on the shared storage rather
         * than the container's private one: the guest's Java code runs in this
         * process and touches the host filesystem directly, so a path the
         * native side maps would never be reached from here. Both sides answer
         * the same tree instead, [GuestStorage.dataDir].
         */
        override fun getFilesDir(): File {
            val dir = File(GuestStorage.dataDir(guestPackage), "files")
            if (!dir.exists()) {
                GuestStorage.ensure(guestPackage)
            }
            return dir
        }

        override fun getCacheDir(): File {
            val dir = File(GuestStorage.dataDir(guestPackage), "cache")
            if (!dir.exists()) {
                GuestStorage.ensure(guestPackage)
            }
            return dir
        }

        /**
         * The framework keeps the internal and the external files directory
         * apart, and the difference is not cosmetic: an application is free to
         * wipe its external tree, because everything in it is data the user
         * could have put there, and old builds of several games delete it on
         * first run to drop what an earlier download left behind. They delete
         * the directory through the path this call hands them.
         */
        override fun getExternalFilesDir(type: String?): File {
            val root = GuestStorage.externalFilesDir(guestPackage)
            val dir = if (type == null) root else File(root, type)
            if (!dir.exists()) {
                GuestStorage.ensure(guestPackage)
                dir.mkdirs()
            }
            return dir
        }

        override fun getExternalFilesDirs(type: String?): Array<File?> =
            arrayOf(getExternalFilesDir(type))

        override fun getExternalCacheDir(): File {
            val dir = GuestStorage.externalCacheDir(guestPackage)
            if (!dir.exists()) {
                GuestStorage.ensure(guestPackage)
                dir.mkdirs()
            }
            return dir
        }

        override fun getExternalCacheDirs(): Array<File?> = arrayOf(getExternalCacheDir())

        /**
         * Where an application looks for its expansion files. Answered with the
         * shared tree so both a game that asks the framework and one that builds
         * /sdcard/Android/obb/<package> itself (the kernel maps that path, and
         * a path composed from the redirected Environment root is this same
         * folder) find the files the user put there.
         */
        override fun getObbDir(): File = GuestStorage.obbDir(guestPackage).also {
            if (!it.exists()) {
                GuestStorage.ensure(guestPackage)
            }
        }

        /**
         * The platform's list form of [getObbDir]: without it the container's
         * own obb folders answer, which hold nothing for the guest. PvZ 2's
         * and Halfbrick's support libraries call it.
         */
        override fun getObbDirs(): Array<File?> = arrayOf(getObbDir())

        override fun getPackageResourcePath(): String = guestApkPath

        override fun getPackageCodePath(): String = guestApkPath

        /**
         * Old applications still pass MODE_WORLD_READABLE/MODE_WORLD_WRITEABLE,
         * which the framework has rejected since Android 7. The container has its
         * own private directory, so dropping those bits keeps the files private
         * and lets the application run.
         */
        private fun legacyMode(mode: Int): Int =
            mode and (MODE_WORLD_READABLE or MODE_WORLD_WRITEABLE).inv()

        /**
         * The rest of the private storage answers the guest's tree as well
         * (see [GuestPrivateStorage]): preferences, databases, files opened by
         * name, getDir folders, and the data, no-backup and code-cache roots.
         */
        private val storage by lazy {
            GuestPrivateStorage(guestPackage, runCatching { container.dataDir }.getOrNull())
        }

        private val guestPreferences: Context? by lazy {
            GuestPrivateStorage.preferencesContext(container, storage.dir("shared_prefs"))
        }

        override fun getDataDir(): File = storage.root.also {
            if (!it.isDirectory) {
                GuestStorage.ensure(guestPackage)
            }
        }

        override fun getNoBackupFilesDir(): File = storage.dir("no_backup")

        override fun getCodeCacheDir(): File = storage.dir("code_cache")

        override fun getDir(name: String, mode: Int): File = storage.appDir(name)

        override fun getFileStreamPath(name: String): File = storage.file(name)

        override fun openFileInput(name: String): java.io.FileInputStream =
            java.io.FileInputStream(storage.file(name))

        override fun openFileOutput(name: String, mode: Int): FileOutputStream =
            FileOutputStream(storage.file(name), (mode and MODE_APPEND) != 0)

        override fun deleteFile(name: String): Boolean = storage.file(name).delete()

        override fun fileList(): Array<String> = filesDir.list() ?: emptyArray()

        override fun getSharedPreferences(name: String?, mode: Int): SharedPreferences {
            storage.preferences(name)
            return (guestPreferences ?: container).getSharedPreferences(name, legacyMode(mode))
        }

        override fun deleteSharedPreferences(name: String): Boolean {
            storage.preferences(name)
            return (guestPreferences ?: container).deleteSharedPreferences(name)
        }

        /** Another context of this guest keeps its preferences in the same folder. */
        override fun moveSharedPreferencesFrom(sourceContext: Context, name: String): Boolean =
            if (sourceContext is GuestContext && sourceContext.guestPackage == guestPackage) {
                true
            } else {
                super.moveSharedPreferencesFrom(sourceContext, name)
            }

        override fun getDatabasePath(name: String): File = storage.database(name)

        override fun openOrCreateDatabase(
            name: String,
            mode: Int,
            factory: android.database.sqlite.SQLiteDatabase.CursorFactory?,
        ): android.database.sqlite.SQLiteDatabase = openOrCreateDatabase(name, mode, factory, null)

        /** The platform's flags for the mode bits, on the guest's file. */
        override fun openOrCreateDatabase(
            name: String,
            mode: Int,
            factory: android.database.sqlite.SQLiteDatabase.CursorFactory?,
            errorHandler: android.database.DatabaseErrorHandler?,
        ): android.database.sqlite.SQLiteDatabase {
            var flags = android.database.sqlite.SQLiteDatabase.CREATE_IF_NECESSARY
            if ((mode and MODE_ENABLE_WRITE_AHEAD_LOGGING) != 0) {
                flags = flags or android.database.sqlite.SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING
            }
            if ((mode and MODE_NO_LOCALIZED_COLLATORS) != 0) {
                flags = flags or android.database.sqlite.SQLiteDatabase.NO_LOCALIZED_COLLATORS
            }
            val file = getDatabasePath(name)
            file.parentFile?.mkdirs()
            return android.database.sqlite.SQLiteDatabase.openDatabase(file.path, factory, flags, errorHandler)
        }

        override fun deleteDatabase(name: String): Boolean = runCatching {
            android.database.sqlite.SQLiteDatabase.deleteDatabase(getDatabasePath(name))
        }.getOrDefault(false)

        override fun databaseList(): Array<String> = storage.dir("databases").list() ?: emptyArray()

        override fun moveDatabaseFrom(sourceContext: Context, name: String): Boolean =
            if (sourceContext is GuestContext && sourceContext.guestPackage == guestPackage) {
                true
            } else {
                super.moveDatabaseFrom(sourceContext, name)
            }

        /**
         * The container presents a device without Google services: nothing in it
         * ships the Play Store, Play services or the licensing service, and the
         * guest has to take the same "store unavailable" path it takes on such a
         * device. On a phone that happens to have them installed the guest would
         * otherwise connect to the real billing service and run a code path no
         * offline container can support.
         */
        private fun isUnavailableService(service: Intent): Boolean {
            // The billing helper binds with an implicit intent (no package), so
            // the action has to be checked as well as an explicit package or
            // component.
            if (isAbsentTarget(service)) {
                return true
            }
            val packageName = service.`package`
            if (packageName == "com.google.android.gms.phenotype" || packageName == "com.bda.controller") {
                return true
            }
            val action = service.action ?: return false
            return action.startsWith("com.android.vending.") ||
                action.startsWith("com.google.android.gms.") ||
                action.startsWith("com.google.android.finsky.") ||
                action == "com.bda.controller.IControllerService" ||
                action.startsWith("com.bda.controller.")
        }

        /** An intent addressed, by package or component, to a package the device does not have. */
        private fun isAbsentTarget(intent: Intent): Boolean =
            GuestPackageManager.isAbsentPackage(intent.component?.packageName ?: intent.`package`)

        private fun unavailableName(service: Intent): String? =
            service.component?.packageName ?: service.`package` ?: service.action

        /**
         * Connections whose bind was refused here. A phone notes the
         * connection before it looks for the service, so an old game may
         * unbind it although bindService said false (Chroisen2's onStop). By
         * equality and weakly held, as LoadedApk's own map goes with its context.
         */
        private val refused = java.util.Collections.synchronizedMap(java.util.WeakHashMap<ServiceConnection, Unit>())

        /**
         * [service] with the component a phone finds for it, or null when
         * nobody has it. Below target 21 a phone takes a service named by its
         * action alone, and the platform judges by the container's target. The
         * archive's own services are found by their filters, which the platform
         * does not know. What a phone refuses too stays as it is, for the
         * platform to refuse.
         */
        private fun named(service: Intent): Intent? {
            if (service.component != null) return service
            val old = (guestArchive?.targetSdkVersion ?: android.os.Build.VERSION.SDK_INT) < android.os.Build.VERSION_CODES.LOLLIPOP
            if (service.`package` == null && !old) return service
            val found = guestPackageManager.resolveService(service, 0)?.serviceInfo
            if (found != null) return Intent(service).setClassName(found.packageName, found.name)
            if (service.`package` != null) return service
            ArmbatLog.i(TAG, "service: nobody on this device answers ${service.action}")
            return null
        }

        override fun bindService(service: Intent, conn: ServiceConnection, flags: Int): Boolean =
            bind(service, conn, flags, null, null) { super.bindService(it, conn, flags) }

        override fun bindServiceAsUser(service: Intent, conn: ServiceConnection, flags: Int, user: android.os.UserHandle): Boolean =
            bind(service, conn, flags, null, null) { super.bindServiceAsUser(it, conn, flags, user) }

        /**
         * The API 34 forms carry their flags in a BindServiceFlags whose only
         * reader, getValue, is blocked, so its field is read instead. When that
         * fails too, the call goes to the platform, and the log says so.
         */
        private fun flagsOf(flags: Context.BindServiceFlags): Int? = runCatching {
            GuestReflection.getDeclaredField(Context.BindServiceFlags::class.java, "mValue")
                .apply { isAccessible = true }.getLong(flags).toInt()
        }.onFailure { ArmbatLog.w(TAG, "bindService: BindServiceFlags unreadable, the platform takes the call: $it") }
            .getOrNull()

        override fun bindService(
            service: Intent,
            conn: ServiceConnection,
            flags: Context.BindServiceFlags,
        ): Boolean {
            val value = flagsOf(flags) ?: return super.bindService(service, conn, flags)
            return bind(service, conn, value, null, null) { super.bindService(it, conn, flags) }
        }

        override fun bindService(
            service: Intent,
            flags: Int,
            executor: java.util.concurrent.Executor,
            conn: ServiceConnection,
        ): Boolean = bind(service, conn, flags, executor, null) {
            super.bindService(it, flags, executor, conn)
        }

        override fun bindService(
            service: Intent,
            flags: Context.BindServiceFlags,
            executor: java.util.concurrent.Executor,
            conn: ServiceConnection,
        ): Boolean {
            val value = flagsOf(flags) ?: return super.bindService(service, flags, executor, conn)
            return bind(service, conn, value, executor, null) { super.bindService(it, flags, executor, conn) }
        }

        override fun bindIsolatedService(
            service: Intent,
            flags: Int,
            instanceName: String,
            executor: java.util.concurrent.Executor,
            conn: ServiceConnection,
        ): Boolean = bind(service, conn, flags, executor, instanceName) {
            super.bindIsolatedService(it, flags, instanceName, executor, conn)
        }

        override fun bindIsolatedService(
            service: Intent,
            flags: Context.BindServiceFlags,
            instanceName: String,
            executor: java.util.concurrent.Executor,
            conn: ServiceConnection,
        ): Boolean {
            val value = flagsOf(flags)
                ?: return super.bindIsolatedService(service, flags, instanceName, executor, conn)
            return bind(service, conn, value, executor, instanceName) {
                super.bindIsolatedService(it, flags, instanceName, executor, conn)
            }
        }

        /**
         * Every form of bindService lands here. A service the archive puts in a
         * process of its own goes to a slot process ([GuestSlots]), one of this
         * process to [GuestServices], anything else to the platform. Gecko binds
         * its content processes with the Executor form; before, only the plain
         * form was routed and those binds reached the platform, which has no
         * such service.
         */
        private fun bind(
            service: Intent,
            conn: ServiceConnection,
            flags: Int,
            executor: java.util.concurrent.Executor?,
            instanceName: String?,
            platform: (Intent) -> Boolean,
        ): Boolean {
            if (isUnavailableService(service)) {
                ArmbatLog.i(TAG, "bindService refused: ${unavailableName(service)} is not part of this device")
                refused[conn] = Unit
                return false
            }
            val named = named(service)
            val bound = if (named == null) {
                false
            } else {
                slots.bind(named, conn, flags, executor, instanceName)
                    ?: services.bind(named, conn, flags, executor)
                    ?: return platform(named)
            }
            if (!bound) refused[conn] = Unit
            return bound
        }

        override fun updateServiceGroup(conn: ServiceConnection, group: Int, importance: Int) {
            // A service of this process has no process to rank.
            if (slots.updateServiceGroup(conn, group, importance) || services.owns(conn)) {
                return
            }
            super.updateServiceGroup(conn, group, importance)
        }

        override fun unbindService(conn: ServiceConnection) {
            // One unbind takes every bind of the connection away, whoever has it.
            val known = listOf(refused.remove(conn) != null, slots.unbind(conn), services.unbind(conn)).any { it }
            try {
                super.unbindService(conn)
            } catch (unknown: IllegalArgumentException) {
                // The platform never saw this connection; a phone would have.
                if (!known) throw unknown
            }
        }

        override fun startService(service: Intent): ComponentName? {
            if (isUnavailableService(service)) {
                ArmbatLog.i(TAG, "startService refused: ${unavailableName(service)} is not part of this device")
                return null
            }
            val named = named(service) ?: return null
            slots.start(named)?.let { return it }
            services.start(named)?.let { return it }
            return super.startService(named)
        }

        override fun startForegroundService(service: Intent): ComponentName? {
            if (isUnavailableService(service)) {
                ArmbatLog.i(TAG, "startForegroundService refused: ${unavailableName(service)} is not part of this device")
                return null
            }
            val named = named(service) ?: return null
            slots.start(named)?.let { return it }
            services.start(named, promised = true)?.let { return it }
            return super.startForegroundService(named)
        }

        override fun stopService(service: Intent): Boolean {
            val named = named(service) ?: return false
            slots.stop(named)?.let { return it }
            services.stop(named)?.let { return it }
            return super.stopService(named)
        }

        /**
         * An archive can also open one of its own screens through a Context a
         * helper only holds; Activity.startActivity goes through the guest
         * Instrumentation, this is the same rule for the other door.
         */
        override fun startActivity(intent: Intent) {
            if (startGuest(intent) || keepsAllFilesAccessInside(intent)) return
            super.startActivity(GuestUriProxy.export(intent))
        }

        override fun startActivity(intent: Intent, options: android.os.Bundle?) {
            if (startGuest(intent) || keepsAllFilesAccessInside(intent)) return
            super.startActivity(GuestUriProxy.export(intent), options)
        }

        /**
         * The platform hands a receiver the context it was registered with:
         * ContextImpl's outer context, which for the container's is its
         * activity. Hilt's receivers ask that context for the application and
         * end the process when it is not the archive's (Activity Launcher), so
         * the guest's receivers are registered with a ContextImpl that has the
         * guest's context on the outside. One for all of the guest's contexts:
         * the platform finds a receiver to unregister by the same context.
         */
        private val receivers: Context
            get() = synchronized(applicationSlot) {
                applicationSlot.receivers ?: runCatching {
                    var impl = container.createAttributionContext(container.attributionTag)
                    while (impl is ContextWrapper) {
                        impl = impl.baseContext
                    }
                    GuestReflection.getDeclaredField(impl.javaClass, "mOuterContext")
                        .apply { isAccessible = true }
                        .set(impl, this)
                    impl
                }.onFailure { ArmbatLog.w(TAG, "guest receivers get the container's context: $it") }
                    .getOrDefault(container)
                    .also { applicationSlot.receivers = it }
            }

        override fun unregisterReceiver(receiver: BroadcastReceiver?) = receivers.unregisterReceiver(receiver)

        /**
         * A receiver registered for a non-system broadcast must name EXPORTED or
         * NOT_EXPORTED since Android 14, and that rule is checked against the
         * process's own target SDK - which is the container's, not the archive's.
         * An archive written for an older platform therefore throws
         * SecurityException on a call that was legal when it was built, so the
         * container answers as the platform did then.
         */
        override fun registerReceiver(
            receiver: BroadcastReceiver?,
            filter: IntentFilter?,
        ): Intent? {
            if (Build.VERSION.SDK_INT < 33) {
                return receivers.registerReceiver(receiver, filter)
            }
            return try {
                receivers.registerReceiver(receiver, filter, RECEIVER_EXPORTED)
            } catch (error: SecurityException) {
                receivers.registerReceiver(receiver, filter, RECEIVER_NOT_EXPORTED)
            }
        }

        override fun registerReceiver(
            receiver: BroadcastReceiver?,
            filter: IntentFilter?,
            flags: Int,
        ): Intent? {
            if (Build.VERSION.SDK_INT < 33) {
                return receivers.registerReceiver(receiver, filter, flags)
            }
            if ((flags and (RECEIVER_EXPORTED or RECEIVER_NOT_EXPORTED)) != 0) {
                return receivers.registerReceiver(receiver, filter, flags)
            }
            return receivers.registerReceiver(receiver, filter, flags or RECEIVER_EXPORTED)
        }

        // The same rule for the forms with a permission and a handler, which
        // WhatsApp's message handler and Facebook's MQTT client use; without a
        // flag the platform threw where the archive's platform did not.
        override fun registerReceiver(
            receiver: BroadcastReceiver?,
            filter: IntentFilter?,
            broadcastPermission: String?,
            scheduler: android.os.Handler?,
        ): Intent? {
            if (Build.VERSION.SDK_INT < 33) {
                return receivers.registerReceiver(receiver, filter, broadcastPermission, scheduler)
            }
            return try {
                receivers.registerReceiver(receiver, filter, broadcastPermission, scheduler, RECEIVER_EXPORTED)
            } catch (error: SecurityException) {
                receivers.registerReceiver(receiver, filter, broadcastPermission, scheduler, RECEIVER_NOT_EXPORTED)
            }
        }

        override fun registerReceiver(
            receiver: BroadcastReceiver?,
            filter: IntentFilter?,
            broadcastPermission: String?,
            scheduler: android.os.Handler?,
            flags: Int,
        ): Intent? {
            if (Build.VERSION.SDK_INT < 33 ||
                (flags and (RECEIVER_EXPORTED or RECEIVER_NOT_EXPORTED)) != 0
            ) {
                return receivers.registerReceiver(receiver, filter, broadcastPermission, scheduler, flags)
            }
            return receivers.registerReceiver(receiver, filter, broadcastPermission, scheduler, flags or RECEIVER_EXPORTED)
        }

        /**
         * The guest's broadcasts: the archive's manifest receivers get theirs
         * through GuestReceivers, and the platform a copy addressed to the
         * container, which the guest's dynamic receivers are registered in.
         * [result] marks the ordered forms with a result receiver, which the
         * platform must still call when only archive receivers were addressed.
         * A broadcast addressed to a package the device does not have reaches
         * nobody, as on a device without it: Firebase's and GCM's token
         * requests to Play services would otherwise reach the phone's own copy.
         */
        private fun broadcast(intent: Intent, permission: String?, result: Boolean, send: (Intent, String?) -> Unit) {
            val platform = if (isAbsentTarget(intent)) {
                null
            } else {
                GuestReceivers.send(intent)
            } ?: if (result) GuestReceivers.nobody(intent) else return
            val (routed, allowed) = GuestReceivers.permission(platform, permission)
            send(routed, allowed)
        }

        // The forms for a user: a guest has only its own.
        override fun sendBroadcastAsUser(intent: Intent, user: android.os.UserHandle) =
            broadcast(intent, null, false) { routed, _ -> super.sendBroadcastAsUser(routed, user) }

        override fun sendBroadcastAsUser(intent: Intent, user: android.os.UserHandle, receiverPermission: String?) =
            broadcast(intent, receiverPermission, false) { routed, allowed -> super.sendBroadcastAsUser(routed, user, allowed) }

        override fun sendOrderedBroadcastAsUser(
            intent: Intent,
            user: android.os.UserHandle,
            receiverPermission: String?,
            resultReceiver: BroadcastReceiver?,
            scheduler: android.os.Handler?,
            initialCode: Int,
            initialData: String?,
            initialExtras: Bundle?,
        ) = broadcast(intent, receiverPermission, resultReceiver != null) { routed, allowed ->
            super.sendOrderedBroadcastAsUser(
                routed, user, allowed, resultReceiver, scheduler, initialCode, initialData, initialExtras,
            )
        }

        @Deprecated("Deprecated in Java")
        override fun sendStickyBroadcast(intent: Intent) {
            if (!isAbsentTarget(intent)) super.sendStickyBroadcast(intent)
        }

        override fun sendBroadcast(intent: Intent) =
            broadcast(intent, null, false) { routed, _ -> super.sendBroadcast(routed) }

        override fun sendBroadcast(intent: Intent, receiverPermission: String?) =
            broadcast(intent, receiverPermission, false) { routed, allowed -> super.sendBroadcast(routed, allowed) }

        override fun sendBroadcast(intent: Intent, receiverPermission: String?, options: Bundle?) =
            broadcast(intent, receiverPermission, false) { routed, allowed ->
                super.sendBroadcast(routed, allowed, options)
            }

        override fun sendOrderedBroadcast(intent: Intent, receiverPermission: String?) =
            broadcast(intent, receiverPermission, false) { routed, allowed ->
                super.sendOrderedBroadcast(routed, allowed)
            }

        override fun sendOrderedBroadcast(intent: Intent, receiverPermission: String?, options: Bundle?) =
            broadcast(intent, receiverPermission, false) { routed, allowed ->
                super.sendOrderedBroadcast(routed, allowed, options)
            }

        override fun sendOrderedBroadcast(
            intent: Intent,
            receiverPermission: String?,
            resultReceiver: BroadcastReceiver?,
            scheduler: android.os.Handler?,
            initialCode: Int,
            initialData: String?,
            initialExtras: Bundle?,
        ) = broadcast(intent, receiverPermission, resultReceiver != null) { routed, allowed ->
            super.sendOrderedBroadcast(routed, allowed, resultReceiver, scheduler, initialCode, initialData, initialExtras)
        }

        override fun sendOrderedBroadcast(
            intent: Intent,
            receiverPermission: String?,
            receiverAppOp: String?,
            resultReceiver: BroadcastReceiver?,
            scheduler: android.os.Handler?,
            initialCode: Int,
            initialData: String?,
            initialExtras: Bundle?,
        ) = broadcast(intent, receiverPermission, resultReceiver != null) { routed, allowed ->
            super.sendOrderedBroadcast(
                routed, allowed, receiverAppOp, resultReceiver, scheduler, initialCode, initialData, initialExtras,
            )
        }

        override fun sendOrderedBroadcast(
            intent: Intent,
            receiverPermission: String?,
            options: Bundle?,
            resultReceiver: BroadcastReceiver?,
            scheduler: android.os.Handler?,
            initialCode: Int,
            initialData: String?,
            initialExtras: Bundle?,
        ) = broadcast(intent, receiverPermission, resultReceiver != null) { routed, allowed ->
            super.sendOrderedBroadcast(
                routed, allowed, options, resultReceiver, scheduler, initialCode, initialData, initialExtras,
            )
        }

        override fun sendOrderedBroadcast(
            intent: Intent,
            initialCode: Int,
            receiverPermission: String?,
            receiverAppOp: String?,
            resultReceiver: BroadcastReceiver?,
            scheduler: android.os.Handler?,
            initialData: String?,
            initialExtras: Bundle?,
            options: Bundle?,
        ) = broadcast(intent, receiverPermission, resultReceiver != null) { routed, allowed ->
            super.sendOrderedBroadcast(
                routed, initialCode, allowed, receiverAppOp, resultReceiver, scheduler, initialData, initialExtras, options,
            )
        }

        override fun getTheme(): Resources.Theme {
            var current = guestTheme
            if (current == null) {
                current = guestResources.newTheme()
                // ContextImpl starts a context's theme from the platform's
                // default for the application's target SDK, and every activity
                // theme is built on top of it: a guest style without a
                // platform parent still gets the platform's attributes.
                current.applyStyle(
                    defaultTheme(guestArchive?.targetSdkVersion ?: android.os.Build.VERSION.SDK_INT),
                    true,
                )
                guestTheme = current
            }
            return current
        }

        /**
         * The context's theme as the next activity gets it: [style] on the
         * platform's default and on nothing of the activity before. On a phone
         * each activity has a context of its own. Left on top of each other,
         * Vine's start screen gave its home screen the windowNoTitle that no
         * style of the home screen's names, and its AppCompat ran in a circle
         * between "no title" and "has an action bar" until the stack was full.
         * A theme handed out before stays as it is.
         */
        fun themeFor(style: Int) {
            guestTheme = null
            if (style != 0) {
                theme.applyStyle(style, true)
            }
        }
    }

    /**
     * The window manager a guest Activity sees.
     *
     * The platform answers getDefaultDisplay() from the manager's own context,
     * so a manager that belongs to the container's activity answers for the
     * panel -- 2772x1272 -- while the guest draws into a virtual screen of
     * 1280x720. Engines of the 2.x era read the display to map input: N.O.V.A 3
     * scales every touch by 1920/screenHeight before it hit-tests its own
     * canvas, so with the panel's size no touch reached the button it landed on.
     *
     * The manager for the virtual display is the platform's own: a display
     * context answers getDisplayNoVerify() with that display, which is exactly
     * what the guest has to see. It used to be a WindowManagerImpl subclass with
     * getDefaultDisplay() overridden, but the constructor such a subclass needs
     * is gone from the runtime on API 36 (NoSuchMethodError), so the guest
     * silently kept the container's manager.
     */
    private fun guestWindowManager(screen: Display): WindowManager {
        val manager = runCatching {
            host.createDisplayContext(screen).getSystemService(WindowManager::class.java)
        }.getOrNull()
        if (manager == null) {
            // A platform that refuses a display context still has to run the
            // guest: the panel's answers are then wrong, but only for a guest
            // that asks the window manager how big its screen is.
            ArmbatLog.w(TAG, "guest keeps the container's window manager")
            return host.windowManager
        }
        GuestPopups.install(host)
        return manager
    }

    /**
     * Hosts the guest's decor view at the virtual aspect ratio and maps touches
     * into its coordinate space.
     *
     * The guest's own decor is laid out at the virtual size and then scaled, so
     * the framework maps window coordinates into the guest's pixels for us, per
     * pointer, keeping the action index, pressure and event time a native
     * activity reads. A gesture that starts in the letterbox belongs to no guest
     * window and never reaches the guest; a gesture the view tree did not take is
     * offered to the activity itself (see dispatchTouchEvent).
     */
    internal class GuestFrame(
        context: Context,
        private var virtualWidth: Int,
        private var virtualHeight: Int,
        private val guest: Activity,
    ) : FrameLayout(context) {
        private var factor = 1f
        private var shiftX = 0f
        private var shiftY = 0f

        private var covered = false
        private var focused: View? = null

        // How much of the container's window the soft keyboard covers, from the bottom.
        private var keyboard = 0
        private var contentGap = 0

        // The focus while no view of the guest has it. Android lets only the
        // focused view open the keyboard, or one that view speaks for; with
        // none focused it is the top view of the window. That is the guest's
        // decor on a phone and the container's here, so a game that asked with
        // its decor got no keyboard (Assassin's Creed Pirates).
        init {
            isFocusableInTouchMode = true
            descendantFocusability = FOCUS_BEFORE_DESCENDANTS
            defaultFocusHighlightEnabled = false
        }

        /** Every focus in the guest's own window passes here before the keyboard hears of it, also one taken before the frame is shown. */
        override fun requestChildFocus(child: View?, focused: View?) {
            GuestWindows.keepInlineIme(focused)
            super.requestChildFocus(child, focused)
        }

        override fun checkInputConnectionProxy(view: View): Boolean =
            (isFocused && view === getChildAt(0)) || super.checkInputConnectionProxy(view)

        /** The arrow keys lead from here to the guest's own views, as from no focus at all. */
        override fun focusSearch(direction: Int): View? =
            (getChildAt(0) as? ViewGroup)?.let { FocusFinder.getInstance().findNextFocus(it, null, direction) }
                ?: super.focusSearch(direction)

        override fun onAttachedToWindow() {
            super.onAttachedToWindow()
            // Under the library a view of the library may have it.
            if (rootView.findFocus() == null) {
                requestFocus()
            }
        }

        /**
         * Another screen lies over this one. The guest's views are told what
         * the platform tells a window that is covered, so its surfaces go;
         * they stay attached, because a GLSurfaceView that is detached ends
         * its render thread and loses its context.
         */
        fun cover() {
            focused = findFocus()
            covered = true
            dispatchWindowVisibilityChanged(View.GONE)
            visibility = View.INVISIBLE
        }

        fun uncover() {
            if (!covered) {
                return
            }
            covered = false
            visibility = View.VISIBLE
            dispatchWindowVisibilityChanged(windowVisibility)
            (focused ?: this).requestFocus()
            focused = null
        }

        // The container's window comes and goes under the library too; that
        // must not give a covered guest its surfaces back.
        override fun dispatchWindowVisibilityChanged(visibility: Int) {
            super.dispatchWindowVisibilityChanged(if (covered) View.GONE else visibility)
        }

        /**
         * Gives the guest the canvas of a new shape, after the window rotated.
         *
         * The decor was laid out at the old size, so it is measured again at
         * the new one: the guest's own views then re-layout for the screen they
         * now describe, and the picture fills the window instead of sitting in
         * a letterbox.
         */
        fun resize(width: Int, height: Int) {
            virtualWidth = width
            virtualHeight = height
            val child = getChildAt(0) ?: return
            child.layoutParams = FrameLayout.LayoutParams(width, height)
            requestLayout()
            fit()
        }

        fun fit() {
            if (width == 0 || height == 0) {
                return
            }
            factor = min(width / virtualWidth.toFloat(), height / virtualHeight.toFloat())
            shiftX = (width - virtualWidth * factor) / 2f
            shiftY = (height - virtualHeight * factor) / 2f
            val child = getChildAt(0) ?: return
            child.pivotX = 0f
            child.pivotY = 0f
            child.scaleX = factor
            child.scaleY = factor
            child.translationX = shiftX
            child.translationY = shiftY
            ArmbatLog.i(TAG, "guest surface ${virtualWidth}x$virtualHeight at ${factor}x, shift $shiftX,$shiftY")
            GuestWindows.moved()
            leaveRoom()
        }

        /** The soft keyboard covers the lowest [height] pixels of the container's window, 0 when it is closed. */
        fun keyboard(height: Int) {
            keyboard = height
            leaveRoom()
        }

        /**
         * A window that asks for it (adjustResize) gets a smaller content while
         * the keyboard is open, and a full-screen one never does. A native game
         * hears of the keyboard's size in no other way.
         */
        private fun leaveRoom() {
            val window = guest.window ?: return
            val asks = window.attributes.softInputMode and WindowManager.LayoutParams.SOFT_INPUT_MASK_ADJUST ==
                WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE
            val fullScreen = window.attributes.flags and WindowManager.LayoutParams.FLAG_FULLSCREEN != 0
            val covered = (shiftY + virtualHeight * factor - (height - keyboard)) / factor
            val gap = if (keyboard > 0 && asks && !fullScreen) ceil(covered).toInt().coerceIn(0, virtualHeight) else 0
            if (gap != contentGap) {
                contentGap = gap
                window.findViewById<View>(android.R.id.content)?.run { setPadding(paddingLeft, paddingTop, paddingRight, gap) }
            }
        }

        /**
         * One key the container's window got, from a keyboard, a gamepad or the
         * soft keyboard (which types as keys when no text field is open).
         *
         * [queue] is the archive's input queue, and it comes first. Else the
         * activity gets the key when no view of the guest has the focus; when
         * one has, Android's own way leads there. Answers false for the keys
         * nobody here took, and for the phone's own (volume, media): a game
         * that swallows every key must not take those away.
         */
        fun key(event: KeyEvent, queue: (KeyEvent) -> Boolean): Boolean {
            if (event.isSystem && event.keyCode != KeyEvent.KEYCODE_MENU) {
                return false
            }
            if (queue(event)) {
                return true
            }
            val decor = getChildAt(0) ?: return false
            return !decor.hasFocus() && decor.dispatchKeyEvent(event)
        }

        /**
         * A gamepad's stick, hat or trigger: the archive's input [queue] first,
         * then its activity, which leads it to the view with the focus. Android
         * makes arrow keys of one that neither takes; they come as keys.
         */
        fun stick(event: MotionEvent, queue: (MotionEvent) -> Boolean): Boolean =
            queue(event) || guest.dispatchGenericMotionEvent(event)

        /** Where the guest's screen is on the panel, for the windows the guest opens over it. */
        fun picture(): GuestWindows.Picture? {
            if (width == 0 || height == 0) {
                return null
            }
            val at = IntArray(2).also(::getLocationOnScreen)
            return GuestWindows.Picture(at[0] + shiftX, at[1] + shiftY, factor, virtualWidth, virtualHeight)
        }

        override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
            super.onSizeChanged(w, h, oldw, oldh)
            fit()
        }

        private var forwarding = false
        private val fingers = Array(MAX_FINGERS) { MotionEvent.PointerProperties() }
        private val places = Array(MAX_FINGERS) { MotionEvent.PointerCoords() }

        /**
         * [event] as the guest's own screen would have made it.
         *
         * Built anew: MotionEvent.transform changes getX and leaves getRawX and
         * the finger's size in the panel's pixels. On a phone getRawX is getX in
         * a window that fills the screen. Talking Larry measures with it how far
         * a finger slid, and took a still finger for a stroke.
         */
        fun inGame(event: MotionEvent): MotionEvent {
            val count = event.pointerCount
            for (index in 0 until count) {
                event.getPointerProperties(index, fingers[index])
            }
            fun read(sample: Int) {
                for (index in 0 until count) {
                    val place = places[index]
                    if (sample < event.historySize) {
                        event.getHistoricalPointerCoords(index, sample, place)
                    } else {
                        event.getPointerCoords(index, place)
                    }
                    place.x = (place.x - shiftX) / factor
                    place.y = (place.y - shiftY) / factor
                    place.touchMajor /= factor
                    place.touchMinor /= factor
                    place.toolMajor /= factor
                    place.toolMinor /= factor
                }
            }
            fun time(sample: Int) = if (sample < event.historySize) event.getHistoricalEventTime(sample) else event.eventTime
            read(0)
            val made = MotionEvent.obtain(
                event.downTime, time(0), event.action, count, fingers, places, event.metaState, event.buttonState,
                event.xPrecision, event.yPrecision, event.deviceId, event.edgeFlags, event.source, event.flags,
            )
            for (sample in 1..event.historySize) {
                read(sample)
                made.addBatch(time(sample), places, event.metaState)
            }
            return made
        }

        override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
            // This frame is the guest's window: the one place an event enters
            // the archive, already in the archive's own pixels.
            if (ev.actionMasked == MotionEvent.ACTION_DOWN) {
                forwarding = false
                val x = (ev.x - shiftX) / factor
                val y = (ev.y - shiftY) / factor
                if (x < 0f || y < 0f || x >= virtualWidth || y >= virtualHeight) {
                    // The letterbox belongs to no window of the guest; a gesture
                    // begun there must not reach it.
                    return false
                }
            } else if (!forwarding) {
                // Only a gesture this frame started belongs to the activity: a
                // view tree that consumed the down is not offered the rest of it.
                return false
            }
            val scaled = inGame(ev)
            val handled = try {
                // A window whose activity took the input queue reads touches
                // there and nowhere else; the platform stops dispatching such a
                // queue to the Java view tree, and the activity reaches Java
                // only with the event it dispatches back itself. An activity
                // that took no queue is an ordinary Java window: the event goes
                // to it and it hands the event to its views.
                GuestNatives.touch(scaled) || guest.dispatchTouchEvent(scaled)
            } finally {
                scaled.recycle()
            }
            // The activity's own dispatchTouchEvent may report false after it has
            // already fed the engine. The host stops sending a gesture to a view
            // that returned false on the down, so the frame has to keep it: an up
            // that never arrives leaves the guest's button stuck pressed.
            forwarding = ev.actionMasked != MotionEvent.ACTION_UP &&
                ev.actionMasked != MotionEvent.ACTION_CANCEL
            return handled || forwarding
        }
    }

    /**
     * One archive activity being hosted, with the window and the frame its
     * decor is placed in.
     *
     * An activity an archive started with startActivityForResult stays alive
     * until it is finished, exactly as a real back stack keeps the caller: the
     * result it waits for arrives from the activity above it.
     */
    private inner class Hosted(
        val info: ActivityInfo,
        val activity: Activity,
        val window: Window,
        val frame: GuestFrame,
        /** The code the caller asked for this activity's result with. */
        val requestCode: Int,
        /** The state a recreated process brings the activity back with. */
        val savedState: Bundle?,
    ) : GuestSteps() {
        /**
         * The result as it stood when the archive called finish(). The platform
         * takes it at that moment: a setResult in onPause or onDestroy changes
         * nothing for the caller.
         */
        var finishedResult: Pair<Int, Intent?>? = null

        /** What the window was asked for when another activity opened over this one. */
        var orientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED

        override fun onStart(again: Boolean) {
            if (again) {
                lifecycle(activity, "onRestart")
            }
            lifecycle(activity, "onStart")
            ArmbatLog.i(TAG, "lifecycle: onStart returned")
        }

        override fun onFirstStart() = firstStart(activity, savedState)

        override fun onResume() {
            lifecycle(activity, "onResume")
            ArmbatLog.i(TAG, "lifecycle: onResume returned")
        }

        override fun onFront() {
            session?.let { followRequestedOrientation(it, this) }
            GuestWebView.prepare(window.decorView)
            // The platform reports the focus of the window to the activity right
            // after the resume, and an archive may drive its whole engine from
            // there: Unity's player only wakes up in onWindowFocusChanged. The
            // guest's decor never sees the host's focus, so the call is made here.
            windowFocus(activity, true)
        }

        override fun onPause() {
            windowFocus(activity, false)
            lifecycle(activity, "onPause")
        }

        override fun onStop() {
            lifecycle(activity, "onStop")
            ArmbatLog.i(TAG, "lifecycle: onStop returned")
        }
    }

    /** One request the archive made about its own activities. */
    private sealed interface Action {
        class Start(
            val className: String,
            val intent: Intent,
            val requestCode: Int,
            /** The state a recreated process brings the activity back with. */
            val savedState: Bundle? = null,
        ) : Action

        class Finish(val hosted: Hosted) : Action
    }

    /**
     * One launch of an archive: everything that outlives a single activity.
     *
     * An archive may hand its startup from a permission screen to its engine's
     * own activity, and a game may open another one of its own later. All of
     * them share the guest userland, the Application object and the virtual
     * display; only the activity, its window and the frame in the host change.
     */
    private class Session(
        val prepared: Prepared,
        val context: GuestContext,
        val application: Application,
        val screen: VirtualScreen,
        var virtualWidth: Int,
        var virtualHeight: Int,
    ) {
        /** The archive's activities, bottom first; the last one is on screen. */
        val stack = ArrayDeque<Hosted>()

        /** The archive's activity intent filters by class name, read on first use. */
        val activityFilters: Map<String, List<android.content.IntentFilter>> by lazy {
            runCatching { GuestReceivers.activityFilters(prepared.apkPath, prepared.packageName) }
                .onFailure { ArmbatLog.w(TAG, "activity filters not read: $it") }
                .getOrDefault(emptyMap())
        }
    }

    private class VirtualScreen(
        val display: VirtualDisplay,
        val surface: Surface,
        val texture: SurfaceTexture,
    )

    private var session: Session? = null
    private var hosted: Hosted? = null
    private val frameRate = GuestFrameRate(host)
    private val mainCheck = MainThreadCheck { ArmbatLog.w(TAG, it) }

    /** The task the game runs in, when it is one of ours: another app may have opened the container in its own. */
    @Volatile
    private var ownTask: Int? = null

    /** Set while a heavy setting that [TestedGames] turned on is in use. */
    private var slowGame: SlowGame? = null

    // The archive's windows are the host's to the platform, which stops the host.
    private val threadWindows = runCatching {
        GuestNatives.threadWindows(ThreadWindows::class.java) { ArmbatLog.i(TAG, it) }
    }
        .onFailure { ArmbatLog.w(TAG, "windows: the platform's list is not known: $it") }
        .getOrNull()

    /**
     * Activities of the archive the container already ended. The platform
     * ignores finish() on an activity that is finishing or destroyed; here such
     * a call would reach the host's own finishFromChild and end the container
     * with it. Gameloft's installer calls finish() a second time from its own
     * onDestroy, and that took the game down with it.
     */
    private val retired: MutableSet<Activity> =
        java.util.Collections.synchronizedSet(
            java.util.Collections.newSetFromMap(java.util.WeakHashMap()),
        )

    /**
     * Activity requests the archive made, in the order it made them.
     *
     * startActivity and finish run inside a guest callback, so the activity
     * that asked cannot be replaced in the middle of its own onCreate: the
     * request is queued and applied between lifecycle steps. A request that
     * arrives from an event handler is drained from the looper instead, once
     * that handler has unwound.
     *
     * A request runs the lifecycle steps the platform would run and asks after
     * each of them whether the archive has already moved on: an activity that
     * hands over to another one from its own onCreate is never started, and one
     * that finishes itself is never resumed.
     */
    private val pending: GuestRequests<Action> = GuestRequests({ session != null }, ::requestFailed) { action ->
        session?.let { session ->
            when (action) {
                is Action.Start -> open(session, action)
                is Action.Finish -> close(session, action.hosted)
            }
        }
    }

    /**
     * Called once the archive has no activity left: the guest is done and the
     * host should show its own screen again.
     */
    var onFinished: (() -> Unit)? = null

    /** Called when the archive has no activity left but runs on in a foreground service (see [GuestBackground]). */
    var onHeld: (() -> Unit)? = null

    /** The player wants the archive that is alive here back; the request may come from another copy of the activity. */
    var onWanted: (() -> Unit)? = null

    private val presence = GuestPresence()

    private val lastSteps = LastSteps { step, after -> host.window.decorView.postDelayed(step, after) }

    /** Over a game that is ending, until the process goes or the archive opens another screen. */
    private var closing: View? = null

    // The archive ended while the player was in the library: the process, and
    // the library with it, ends once the player has left (see stop).
    private var over = false

    // The archive's dialogs and popups, while the library lies over it.
    private val hiddenWindows = HiddenWindows()
    private val watchWindows = Runnable(::hideLateWindows)
    private val windowKeys = WindowKeys(host::getWindowManager)

    init {
        // The last moment before the platform tells the windows, and with them
        // the archive's surfaces, that the activity stops.
        host.registerActivityLifecycleCallbacks(object : LifecycleCallbacks() {
            override fun onActivityPreStopped(activity: Activity) {
                if (session != null) {
                    windowKeys.settle()
                }
                threadWindows?.paused(host)
            }
        })
    }

    private open class LifecycleCallbacks : Application.ActivityLifecycleCallbacks {
        override fun onActivityCreated(activity: Activity, savedInstanceState: Bundle?) = Unit
        override fun onActivityStarted(activity: Activity) = Unit
        override fun onActivityResumed(activity: Activity) = Unit
        override fun onActivityPaused(activity: Activity) = Unit
        override fun onActivityStopped(activity: Activity) = Unit
        override fun onActivitySaveInstanceState(activity: Activity, outState: Bundle) = Unit
        override fun onActivityDestroyed(activity: Activity) = Unit
    }

    /** Called on the UI thread for every step of the boot sequence. */
    var onStage: ((LaunchStage) -> Unit)? = null

    /**
     * The guest's Instrumentation.
     *
     * Activity.startActivityForResult always hands the intent to
     * Instrumentation.execStartActivity. The platform marks that method hidden,
     * so it is absent from the SDK, but it is public and virtual in the runtime:
     * a method of the same name and descriptor below overrides it, and the
     * framework's call lands here instead of in the platform's implementation.
     * An archive is not installed, so the platform has no record of its
     * activities and answers an explicit intent naming one with
     * ActivityNotFoundException; the container hosts the requested activity
     * itself and never asks the platform for it.
     *
     * Anything the archive does not own still leaves the process through the
     * container's own activity, exactly as it did when the guest borrowed the
     * container's Instrumentation.
     */
    private inner class GuestInstrumentation : Instrumentation() {
        @Suppress("UNUSED_PARAMETER")
        fun execStartActivity(
            who: Context,
            contextThread: IBinder?,
            token: IBinder?,
            target: Activity?,
            intent: Intent,
            requestCode: Int,
            options: android.os.Bundle?,
        ): Instrumentation.ActivityResult? {
            if (startGuestActivity(intent, requestCode)) {
                return null
            }
            startExternal(target, null, intent, requestCode, options)
            return null
        }

        /**
         * The form Activity.startActivityForResult(String who, ...) uses, which
         * is how an activity's and a fragment's requestPermissions leave
         * (who = "@android:requestPermissions:" plus the fragment's id). The
         * guest activity carries the container's token, so the platform would
         * hand the answer to the container's activity, whose fragments are not
         * the guest's: it was dropped there, and an engine that waits for it
         * (Unity 2018 does before it resumes) never drew.
         */
        @Suppress("UNUSED_PARAMETER")
        fun execStartActivity(
            who: Context,
            contextThread: IBinder?,
            token: IBinder?,
            target: String?,
            intent: Intent,
            requestCode: Int,
            options: android.os.Bundle?,
        ): Instrumentation.ActivityResult? {
            val activity = who as? Activity
            if (activity != null && target != null && target.startsWith(PERMISSIONS_WHO_PREFIX)) {
                requestGuestPermissions(activity, target, intent, requestCode)
                return null
            }
            if (startGuestActivity(intent, requestCode)) {
                return null
            }
            startExternal(activity, target, intent, requestCode, options)
            return null
        }
    }

    private val instrumentation by lazy { GuestInstrumentation() }

    /**
     * Everything a launch needs that does not touch the view hierarchy, done on
     * a worker thread.
     *
     * Booting the guest userland, mapping the archive's ARMv7 libraries and
     * running their JNI_OnLoad take seconds, and the platform kills an activity
     * whose main thread is unavailable for 5. The framework's input dispatcher
     * is what enforces that, so the work has to happen off the main thread.
     */
    private class Prepared(
        val name: String,
        val activityActivity: android.content.pm.ActivityInfo,
        val loader: ClassLoader,
        val resources: Resources,
        val archiveInfo: android.content.pm.ApplicationInfo?,
        val targetSdk: Int,
        val apkPath: String,
        val screenOrientation: Int,
        val packageName: String,
        /** "Sharp picture" as it was when the game started. */
        val sharp: TestedSettings.Decision,
        val versionCode: Long,
        val virtualWidth: Int,
        val virtualHeight: Int,
        val densityDpi: Int,
    )

    private fun prepare(apkPath: String): Prepared {
        // A game that quit or crashed may have left a service in a slot process.
        SavedTranslations.stopGameProcesses(host)
        // Everything the launch needs from the manifest, in one parse: each
        // call reads and parses the whole of it again.
        @Suppress("DEPRECATION")
        val archive = host.packageManager.getPackageArchiveInfo(
            apkPath,
            PackageManager.GET_ACTIVITIES or PackageManager.GET_META_DATA or PackageManager.GET_PERMISSIONS,
        )
        val activity = archive?.let { launchableActivity(it, apkPath) }
            ?: throw IllegalStateException(host.getString(R.string.error_no_activity))
        val name = activity.name
        // The archive's package names its data and obb folder on the shared
        // storage. The guest itself answers as the container's package, so this
        // is read from the manifest rather than from the guest's context.
        val archivePackage = archive.packageName.orEmpty()
        GuestStorage.start(archivePackage)
        UnityCache.start(archivePackage, archive.longVersionCode)
        LinkedFiles.start(host, archivePackage)
        GuestProcess.guestPackage = archivePackage
        ArmbatLog.i(TAG, "guest package: $archivePackage")
        presentGuestAbi(host)
        ArmbatLog.i(TAG, "guest activity: $name theme=0x${archiveTheme(activity).toString(16)}")
        // The window is rotated while the archive is being prepared, not once
        // it starts: mapping its libraries takes seconds and the platform
        // rotates asynchronously, so asking here means the guest opens on a
        // window that already has the shape its manifest asked for.
        if (activity.screenOrientation != ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) {
            ArmbatLog.i(TAG, "guest requests orientation ${activity.screenOrientation}")
            host.requestedOrientation = activity.screenOrientation
        }

        // A bare NativeActivity archive (android:hasCode="false") has no dex of
        // its own; the container's NativeActivity is then all the Java it needs.
        val withoutCode = name == NATIVE_ACTIVITY
        val dexFiles = GuestDex.prepare(
            host,
            apkPath,
            archivePackage,
            GuestStorage.dataDir(archivePackage),
            GuestStorage.obbDir(archivePackage),
            ::stage,
            withoutCode,
        )
        if (dexFiles.isEmpty()) {
            throw IllegalStateException(host.getString(R.string.error_no_dex))
        }
        GuestDex.attachDynamic(
            host,
            archivePackage,
            GuestStorage.dataDir(archivePackage),
            GuestStorage.obbDir(archivePackage),
        )
        ArmbatLog.i(
            TAG,
            "launch: dex ready, ${dexFiles.size} files" +
                if (dexFiles.size == 1 && withoutCode) " (no archive dex: NativeActivity only)" else "",
        )
        // The archive's own target SDK, read before anything native happens: the
        // guest's linker needs it to keep the behaviour this build was tested
        // against.
        val targetSdk = activity.applicationInfo?.targetSdkVersion ?: 0
        GuestAlarms.targetSdk = targetSdk
        GuestAlarms.requestedPermissions = archive.requestedPermissions?.toSet().orEmpty()
        GuestAccounts.start(host, apkPath, archivePackage)
        stage(LaunchStage.NATIVE)
        // Android checks every dex file as it opens it, and no class is loaded
        // before the native world exists, so the two run side by side.
        val classPath = FutureTask { openClassPath(dexFiles, apkPath, targetSdk) }
        Thread(classPath, "armbat-classpath").start()
        applyReadOnlyDexRule(targetSdk)
        // The archive's own libraries have to be mapped before its static
        // initializers run: they call System.loadLibrary and then straight
        // into native code. The two data roots are the guest's folders on the
        // shared storage; the runtime answers /data/data/<package> and
        // /sdcard/Android/obb/<package> from them, and /sdcard in general from
        // the container's own folder, which is the root its Java half sees.
        GuestNatives.loadArchive(
            apkPath,
            ApkSplits.paths(apkPath).toTypedArray(),
            host.codeCacheDir.absolutePath,
            targetSdk,
            GuestStorage.dataDir(archivePackage).absolutePath,
            GuestStorage.obbDir(archivePackage).absolutePath,
            archivePackage,
            GuestStorage.root().absolutePath,
        )
        // From here the process belongs to this guest world; a second launch
        // cannot build another one (see GuestClaim).
        claim.used = true
        ArmbatLog.i(TAG, "launch: native world loaded")
        val loader = try {
            classPath.get()
        } catch (error: ExecutionException) {
            throw error.cause ?: error
        }
        // The archive's native methods have to be bound before its Java part
        // calls any of them, which starts with onCreate.
        GuestNatives.registerNatives(loader)
        ArmbatLog.i(TAG, "launch: natives registered")
        // The platform loads an activity only after the archive's Application
        // ran, and an Application may be what makes the activity loadable: a
        // packed archive (Qihoo Jiagu, Bangcle and the like) ships only a stub
        // dex and decrypts the real classes in attachBaseContext, and Facebook
        // keeps the activity in its dex but its superclass in a dex store its
        // Application installs as the loader's parent. Loading the class any
        // earlier is not just a failed check: ART keeps a class whose superclass
        // did not resolve as erroneous, and every later load of that name fails
        // the same way, after the Application put the superclass in place. So
        // with an Application, createHosted is the first to load the activity,
        // and fails there if it never became loadable.
        val applicationName = activity.applicationInfo?.className
        if (applicationName.isNullOrEmpty()) {
            ArmbatLog.i(TAG, "launch: loading $name")
            requireActivity(loader.loadClass(name), name)
        } else {
            ArmbatLog.i(TAG, "launch: $name is loaded after its Application $applicationName runs")
        }
        // The screen the guest is going to draw on is fixed here, before its
        // resources exist: an archive layouts its interface from the screen the
        // resources describe, and those have to be the pixels of the surface it
        // renders into, not the panel's.
        val landscape = wantsLandscape(activity.screenOrientation)
        val sharp = GuestScreen.sharp(host, archivePackage, archive.longVersionCode)
        val (virtualWidth, virtualHeight) = GuestScreen.size(host, targetSdk, sharp.on, landscape)
        val densityDpi = virtualDensity(minOf(virtualWidth, virtualHeight))
        val screen = ApkResources.Screen(virtualWidth, virtualHeight, densityDpi)
        stage(LaunchStage.RESOURCES)
        val resources =
            ApkResources.of(host, apkPath, screen, ApkResources.webViewPaths()) ?: host.resources
        // A copy: the activity's own applicationInfo is this very object.
        val archiveInfo = archive.applicationInfo?.let { android.content.pm.ApplicationInfo(it) }
        return Prepared(
            name = name,
            activityActivity = activity,
            loader = loader,
            resources = resources,
            archiveInfo = archiveInfo,
            targetSdk = targetSdk,
            apkPath = apkPath,
            screenOrientation = activity.screenOrientation,
            packageName = archivePackage,
            sharp = sharp,
            versionCode = archive.longVersionCode,
            virtualWidth = virtualWidth,
            virtualHeight = virtualHeight,
            densityDpi = densityDpi,
        )
    }

    /**
     * The guest's class loader over [dexFiles], with the stand-ins its
     * System.loadLibrary finds. The log line says what it cost and how many of
     * the files Android has compiled code for: the background job of an idle,
     * charging phone puts it in an oat folder beside the dex, and a debuggable
     * process runs without it even then.
     */
    private fun openClassPath(dexFiles: List<File>, apkPath: String, targetSdk: Int): GuestClassLoader {
        val started = android.os.SystemClock.elapsedRealtime()
        val nativeDir = nativeLibraries(host, apkPath)
        val standIns = android.os.SystemClock.elapsedRealtime()
        val loader = GuestClassLoader(
            dexFiles.joinToString(File.pathSeparator) { it.absolutePath },
            host.codeCacheDir.absolutePath,
            nativeDir,
            host.classLoader,
            apkPath,
            apacheHttpLegacy(host.applicationInfo.sharedLibraryFiles, targetSdk),
        )
        val opened = android.os.SystemClock.elapsedRealtime()
        val compiled = dexFiles.count {
            File(it.parentFile, "oat/arm64/${it.nameWithoutExtension}.odex").isFile
        }
        val debuggable =
            host.applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE != 0
        ArmbatLog.i(
            TAG,
            "launch: class path open, stand-ins ${standIns - started} ms, " +
                "${dexFiles.size} dex files ${opened - standIns} ms " +
                "($compiled compiled by Android, debuggable=$debuggable)",
        )
        return loader
    }

    /**
     * Builds the guest's world and hosts the archive's first activity. Runs on
     * the main thread: everything it creates belongs to the view hierarchy.
     */
    private fun start(prepared: Prepared, extras: Bundle?) {
        // The process already carries an application here: GuestService was
        // started when the launch began (see launch).
        stage(LaunchStage.SURFACE)
        val targetSdk = prepared.targetSdk
        // An application that declares an orientation gets the window it asked
        // for. The platform rotates the whole activity for an application
        // installed on the device, and a guest that asked for a landscape screen
        // but was handed a portrait surface draws a rotated picture -- or a
        // letterboxed strip -- however correct its own layout is. The virtual
        // screen takes the same aspect, so the picture fills the window at the
        // resolution the application was written for.
        val landscape = wantsLandscape(prepared.screenOrientation)
        ArmbatLog.i(TAG, "guest orientation ${prepared.screenOrientation} landscape=$landscape")
        if (prepared.screenOrientation != ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) {
            host.requestedOrientation = prepared.screenOrientation
        }
        frameRate.start(GuestProcess.guestPackage)
        followTested(prepared)
        val (virtualWidth, virtualHeight) = prepared.virtualWidth to prepared.virtualHeight
        ArmbatLog.i(
            TAG,
            "guest screen ${virtualWidth}x$virtualHeight at ${prepared.densityDpi}dpi " +
                "for targetSdk $targetSdk" + if (prepared.sharp.on) ", sharp picture" else "",
        )
        installProcessAssets(prepared.apkPath)
        val screen = createVirtualDisplay(virtualWidth, virtualHeight, prepared.densityDpi)
        // AppCompat and locale-aware Applications ask for a configuration
        // context per activity and per wrapper; each Resources is a new
        // AssetManager over the archive and the WebView APKs, so one is built
        // per configuration and kept.
        val configured = java.util.concurrent.ConcurrentHashMap<Configuration, Resources>()
        val slots = GuestSlots(
            host,
            prepared.apkPath,
            prepared.packageName,
            GuestServiceProcesses.read(host, prepared.apkPath),
            ownProcess = null,
        )
        // A context below the guest's reaches the platform directly; the
        // archive's services and toasts are handled there too.
        GuestActivityManager.install(prepared.packageName, slots, services)
        GuestToasts.install(host)
        val context = GuestContext(
            host,
            prepared.resources,
            prepared.loader,
            prepared.apkPath,
            prepared.archiveInfo,
            guestLibraryDir(host),
            screen.display.display,
            prepared.packageName,
            startGuest = { startGuestActivity(it, -1) },
            services = services,
            slots = slots,
            guestResourcesFor = { configuration ->
                configured[configuration] ?: ApkResources.of(
                    host,
                    prepared.apkPath,
                    ApkResources.Screen(virtualWidth, virtualHeight, prepared.densityDpi),
                    ApkResources.webViewPaths(),
                    configuration,
                )?.let { configured.putIfAbsent(configuration, it) ?: it }
            },
        )
        // The platform creates the archive's Application before its first
        // activity and answers getApplication() with it. An archive keeps
        // process-wide state there (Fruit Ninja's Application caches its own
        // instance, and every helper that needs a ContentResolver reads it), so
        // the container's Application is not a substitute: that state stays
        // null and the guest's first framework call throws.
        val application = guestApplication(
            prepared.archiveInfo?.className,
            prepared.loader,
            context,
            context.applicationSlot,
            prepared.archiveInfo?.processName ?: prepared.packageName,
        )
        val session = Session(prepared, context, application, screen, virtualWidth, virtualHeight)
        this.session = session
        stage(LaunchStage.ACTIVITY)
        val restoring = restore?.takeIf { it.apkPath == prepared.apkPath }
        restore = null
        if (restoring != null) {
            // The process was ended while another application was in front
            // for this activity's result: it comes back first, with the state
            // it saved, and the result is handed to it (see open).
            ArmbatLog.i(TAG, "guest restore: ${restoring.className} comes back for its result")
            val intent = restoring.intent ?: Intent().setClassName(prepared.packageName, restoring.className)
            intent.setExtrasClassLoader(prepared.loader)
            restoring.state?.classLoader = prepared.loader
            request(Action.Start(restoring.className, intent, -1, restoring.state))
            return
        }
        // Dev hook: `-e dev.armbat.activity <class>` starts one of the
        // archive's other activities first, as `am start -n` reaches any
        // exported activity of an installed application (RetroArch's
        // RetroActivityFuture takes its core and content as extras). The
        // launch's data URI, `-e dev.armbat.type <mime>` and
        // `-e dev.armbat.action <action>` become the intent's data, type and
        // action, as a file manager opening a file with the application sends
        // them. VLC's StartActivity opens its video player only for a video
        // type; with a bare URI it plays without a UI and finishes.
        val first = extras?.getString(DEV_ACTIVITY_EXTRA) ?: prepared.name
        if (first != prepared.name) {
            ArmbatLog.i(TAG, "dev launch: first activity $first")
        }
        @Suppress("DEPRECATION")
        val data = extras?.getParcelable<android.net.Uri>(DEV_DATA_EXTRA)
        val action = extras?.getString(DEV_ACTION_EXTRA)
        val type = extras?.getString(DEV_TYPE_EXTRA)
        request(
            Action.Start(
                first,
                // The intent names the archive, so an application that reads
                // the component it was started with sees the package its
                // PackageManager knows, not the container's.
                Intent().setClassName(prepared.packageName, first)
                    .apply {
                        extras?.let { putExtras(it) }
                        removeExtra(DEV_ACTIVITY_EXTRA)
                        removeExtra(DEV_DATA_EXTRA)
                        removeExtra(DEV_ACTION_EXTRA)
                        removeExtra(DEV_TYPE_EXTRA)
                        when {
                            data != null && type != null -> setDataAndType(data, type)
                            data != null -> setData(data)
                            type != null -> setType(type)
                        }
                        action?.let { setAction(it) }
                    },
                -1,
            ),
        )
    }

    private fun requestFailed(error: Throwable) {
        val thrown = (error as? java.lang.reflect.InvocationTargetException)?.targetException
        if (thrown == null) {
            ArmbatLog.e(TAG, "guest activity failed", error)
            return
        }
        // The archive's own callback threw (a lifecycle step runs through
        // Method.invoke). On a phone that exception ends the process with
        // the platform's crash dialog. It is thrown again from a message of
        // its own, outside every catch in the container (launch() turns a
        // throw into a failed launch), so the default handler logs it as
        // "uncaught in main" and CrashWatchService makes a report of it.
        ArmbatLog.e(TAG, "guest activity threw from its callback; ending the process")
        pending.clear()
        android.os.Handler(Looper.getMainLooper()).postAtFrontOfQueue { throw thrown }
    }

    /** Queues a request, and applies it as soon as the caller has unwound. */
    private fun request(action: Action) {
        pending.add(action)
        if (Looper.myLooper() == Looper.getMainLooper()) {
            pending.drain()
        } else {
            host.window.decorView.post { pending.drain() }
        }
    }

    /** Builds an activity the archive asked for and drives it to the screen. */
    private fun open(session: Session, start: Action.Start) {
        lastSteps.finish()
        val caller = session.stack.lastOrNull()
        if (caller != null) {
            suspendHosted(caller)
            caller.orientation = orientation.leave()
        }
        val created = createHosted(session, start)
        if (pending.waiting()) {
            return
        }
        // A state to restore is wanted now, also when the player has just left.
        if (presence.visible || start.savedState != null) {
            created.start()
        }
        if (start.savedState != null) {
            // A result that waited for the activity arrives before onResume.
            deliverRestoredResults(created)
        }
        if (pending.waiting() || !created.raise(presence, pending)) {
            return
        }
        settle(created)
        if (!presence.visible) {
            created.quiet(stop = true)
        }
        returned()
    }

    /** One line per way back to a live archive: the time from the player's tap to its onResume. */
    private fun returned() {
        if (!presence.front) {
            return
        }
        slowGame?.resumed()
        val ms = presence.returned() ?: return
        ArmbatLog.i(TAG, "launch: resumed ${session?.prepared?.packageName} in $ms ms")
    }

    /**
     * Ends an activity the archive finished and hands its result to the
     * activity that asked for it, which is then resumed.
     */
    private fun close(session: Session, hosted: Hosted) {
        if (hosted.destroyed) {
            return
        }
        if (session.stack.lastOrNull() !== hosted) {
            // It finished while another activity was on top of it: it is
            // already suspended, and nothing is waiting for its result yet.
            session.stack.remove(hosted)
            destroyHosted(hosted)
            // The activity above it may have been created while this finish was
            // still queued (see open): the archive started the next screen and
            // ended itself from the same onCreate, so the open that built the
            // new one stopped before any of its own lifecycle steps. Nothing
            // else would drive it, and the archive would sit on a created but
            // never shown activity.
            val top = session.stack.lastOrNull() ?: return
            if (top.finished || top.destroyed) {
                return
            }
            if (!top.raise(presence, pending)) {
                return
            }
            if (this.hosted !== top) {
                settle(top)
            }
            return
        }
        session.stack.removeLast()
        val caller = session.stack.lastOrNull()
        if (caller == null) {
            retire(hosted)
            val shown = presence.front
            if (shown) {
                closing = ClosingScreen.show(host)
            }
            val steps = lastCalls(hosted) + { lastFinished(session, hosted) }
            lastSteps.begin(if (shown) ClosingScreen.DRAWN_MS else 0, steps)
            return
        }
        destroyHosted(hosted)
        orientation.follow(caller.orientation)
        deliverResult(caller, hosted)
        if (!caller.raise(presence, pending)) {
            return
        }
        settle(caller)
    }

    /**
     * The archive's last activity has ended. An archive may start its next
     * one right after that finish() instead of before it, and from another
     * thread (Pizza Business's splash timer calls finish() and then
     * startActivity()): on a device the process outlives its activities and
     * the new one opens. The session ends only once nothing was started for
     * [LAST_ACTIVITY_GRACE_MS]; before, the finish was applied first and the
     * start that followed found no session. A foreground service of the
     * archive's keeps the session too, for as long as it runs.
     */
    private fun lastFinished(session: Session, last: Hosted) {
        if (pending.any { it is Action.Start }) {
            return
        }
        host.window.decorView.postDelayed({
            if (this.session === session && session.stack.isEmpty() && !pending.any { it is Action.Start }) {
                if (host.callingActivity == null && background.keep { guestFinished(last) }) {
                    onHeld?.invoke()
                } else {
                    guestFinished(last)
                }
            }
        }, LAST_ACTIVITY_GRACE_MS)
    }

    /**
     * The archive finished every activity it had: its session is over, and the
     * host is told so it can show its own screen again.
     *
     * When another application started the container for a result (a guest
     * PendingIntent it sent with startIntentSenderForResult, say), the archive's
     * last activity is the one it was waiting on: that activity's result is
     * handed back and the container's activity ends, which is what that
     * application sees from an installed one.
     */
    private fun guestFinished(last: Hosted) {
        if (presence.libraryInFront && host.callingActivity == null) {
            // Its process is the library's too, which the player is using.
            ArmbatLog.i(TAG, "guest finished behind the library: its process ends when the player leaves")
            over = true
            return
        }
        ArmbatLog.i(TAG, "guest finished: the archive has no activity left")
        if (host.callingActivity != null) {
            val (code, data) = last.finishedResult ?: (resultCode(last.activity) to resultData(last.activity))
            ArmbatLog.i(TAG, "guest result $code goes to ${host.callingActivity}")
            host.setResult(code, data?.let { GuestUriProxy.export(it) })
            host.finish()
        }
        destroy()
        onFinished?.invoke()
    }

    /**
     * The framework's ActivityInfo for an activity of the archive.
     *
     * The archive is not installed, so its manifest entry is read out of the
     * package file: an activity that asked for a theme of its own, or for
     * orientation and configuration changes, has to be given them exactly as a
     * device would.
     */
    private fun archiveActivity(prepared: Prepared, className: String): ActivityInfo? {
        @Suppress("DEPRECATION")
        val archive = host.packageManager.getPackageArchiveInfo(
            prepared.apkPath,
            PackageManager.GET_ACTIVITIES or PackageManager.GET_META_DATA,
        ) ?: return null
        return archive.activities?.firstOrNull { it.name == className }
    }

    /**
     * The theme an activity of the archive runs with.
     *
     * The manifest can declare the theme on <application> instead of on the
     * activity, and the platform then answers ActivityInfo.getThemeResource
     * with the application's. An archive that declares it only there was being
     * started with the platform's default theme instead: a Holo title/action
     * bar the game never accounts for, taking 48dp off a full-screen surface
     * and shifting the picture down.
     */
    private fun archiveTheme(archive: ActivityInfo): Int =
        if (archive.theme != 0) archive.theme else archive.applicationInfo?.theme ?: 0

    /**
     * The ActivityInfo the guest sees. attach() publishes it, and Activity
     * reads the parent activity, theme and orientation from it.
     *
     * The identity fields are the archive's, like getPackageName() and the
     * component: an activity that reports the container's package here while
     * its context answers the archive's name sends every PackageManager round
     * trip -- AppCompat resolves the parent activity that way -- to a package
     * the container's manifest does not declare.
     */
    private fun hostedInfo(archive: ActivityInfo): ActivityInfo {
        val info = ActivityInfo()
        info.packageName = archive.packageName
        info.name = archive.name
        info.applicationInfo = archive.applicationInfo ?: host.applicationInfo
        info.theme = archiveTheme(archive)
        // NativeActivity takes the library it has to start from the activity's
        // own meta-data, so the archive's entry has to survive.
        info.metaData = archive.metaData
        info.screenOrientation = archive.screenOrientation
        info.configChanges = archive.configChanges
        return info
    }

    // A manifest entry naming a class that is not an activity is refused with
    // a readable reason, not a ClassCastException out of the instantiation.
    private fun requireActivity(type: Class<*>, name: String): Class<*> {
        if (!Activity::class.java.isAssignableFrom(type)) {
            throw IllegalStateException(host.getString(R.string.error_not_activity, name))
        }
        return type
    }

    // The guest activity createHosted is theming before it joins the stack.
    private var theming: Activity? = null

    /**
     * What the container's activity answers getTheme() with while the platform
     * applies a guest activity's theme; null for every other caller.
     *
     * A guest activity is the container's child (see setActivityParent), and
     * Activity.onApplyThemeResource builds a child's theme differently from a
     * top-level one: theme.setTo(parent.getTheme()), then the child's style
     * without force. Each setTheme therefore threw away everything the
     * activity's theme held -- the manifest theme included -- and copied in the
     * container's theme, whose style ids mean other styles in the archive's
     * resource table (the container's Theme.Armbat is Skype's
     * LinkingErrorContainer). Skype's SplashActivity calls setTheme with its
     * main theme in onCreate, lost the Splash theme's ?SignInLogoStyle, and
     * failed its first layout ("You must supply a layout_width attribute").
     */
    fun childTheme(): Resources.Theme? {
        val session = session ?: return null
        if (Looper.myLooper() !== Looper.getMainLooper() || !applyingChildTheme()) {
            return null
        }
        // [INFERENCE] The platform does not say which child asks. A guest sets
        // its theme while it is being created (on top of the stack) or on the
        // activity in front; createHosted names the one it themes itself.
        val child = theming ?: session.stack.lastOrNull()?.activity ?: return null
        return childThemeOf(child)
    }

    /**
     * Instantiates one archive activity and gives it everything attach() would
     * normally provide. onCreate is already run; the caller drives the rest.
     */
    private fun createHosted(session: Session, request: Action.Start): Hosted {
        val prepared = session.prepared
        val archive = archiveActivity(prepared, request.className)
            ?: throw IllegalStateException(
                host.getString(R.string.error_activity_not_declared, request.className),
            )
        val type = requireActivity(prepared.loader.loadClass(request.className), request.className)
        orientation.open(archive.screenOrientation)
        val activity = type.getDeclaredConstructor().newInstance() as Activity
        val context = session.context
        val theme = archiveTheme(archive)
        // PhoneWindow takes its theme from the context as well as from the
        // Activity, so the archive's theme has to land here: otherwise the
        // decor grows a title/action bar that the guest does not know about.
        context.themeFor(theme)
        // The guest's window is the archive's whole screen. A title or action
        // bar the platform adds on its own takes that strip off the surface, so
        // the picture starts below it and the archive's layout and hit-testing
        // are off by its height. The platform's own NoTitleBar style is applied
        // last, after the archive's theme, so no theme of an archive can put the
        // bar back.
        context.theme.applyStyle(android.R.style.Theme_NoTitleBar, true)
        attachBaseContext(activity, context)
        attachFragments(activity)
        field(activity, "mResources", prepared.resources)
        field(activity, "mApplication", session.application)
        // Activity.runOnUiThread compares against mUiThread, which attach() sets
        // and the non-SDK policy denies this application's classes (max-target-o).
        // Without it every runOnUiThread only posts: work an archive queues from
        // onCreate is still pending when onResume runs, and Jetpack Joyride's
        // Facebook client dereferences the singleton its posted runnable has not
        // created yet. The field is written from native code instead.
        if (!GuestNatives.setActivityUiThread(activity, Looper.getMainLooper().thread)) {
            ArmbatLog.w(TAG, "guest ui thread not set")
        }
        optional(activity, "mMainThread", activityThread())
        // The guest activity is a child of the container's activity, which is
        // how an embedded activity is declared to the platform: the questions
        // it asks about the task it lives in (isTaskRoot, the task id, the
        // orientation) are answered for the task the container runs in, and
        // finish() comes back to the host instead of ending the container.
        optional(activity, "mToken", hostToken)
        // Written from native: the non-SDK policy denies this application's
        // classes the reflection for it (see GuestNatives.setActivityParent).
        if (!GuestNatives.setActivityParent(activity, host)) {
            ArmbatLog.w(TAG, "guest parent not set")
        }
        optional(activity, "mInstrumentation", instrumentation)

        optional(activity, "mActivityInfo", hostedInfo(archive))
        giveTitle(activity, archive, prepared.resources)
        // attach() publishes the application info too, and Activity.getTheme()
        // reads the archive's target SDK from it to choose the platform default
        // theme. Without it the theme starts empty and the first View the
        // archive inflates fails on an android:* attribute.
        optional(activity, "mApplicationInfo", archive.applicationInfo ?: host.applicationInfo)
        // The activity names the archive's package, not the container's: the
        // guest context answers getPackageName() with the archive's name, and
        // framework code that turns the component back into a PackageManager
        // query -- AppCompat asks NavUtils for the parent activity -- has to
        // land in GuestPackageManager, where only the archive's name is known.
        // With the container's name the query misses the archive's manifest and
        // surfaces as IllegalArgumentException from AppCompatDelegate onCreate.
        optional(
            activity, "mComponent",
            ComponentName(prepared.packageName, request.className),
        )

        // The guest's own window: its decor is what gets transplanted into the
        // host, but the window still behaves normally for the guest's
        // setContentView, findViewById and theme calls. Layout-in-screen keeps
        // the decor from insetting itself for system bars, which would shift
        // the picture away from the coordinates the guest hit-tests.
        //
        // The platform builds the window against the activity, not against the
        // activity's base context: the activity is the ContextThemeWrapper that
        // owns the theme, and the window's inflater and every view it creates
        // read the theme from there.
        val window = newWindow(activity)
        // The platform builds the decor layout from the window style, and the
        // style is read from the theme: asking for the feature as well is what
        // keeps the decor from installing an action bar even when the archive's
        // theme declares one. It has to happen before any content is added.
        window.requestFeature(Window.FEATURE_NO_TITLE)
        // A guest dialog is a window of its own, and the platform inherits the
        // dialog's token from the window manager's parent window. Point the
        // activity at a local manager whose parent is this window and give the
        // window the host's token; without both, Activity.showDialog throws
        // BadTokenException from an archive's background thread. The package
        // stays the container's here: this window is registered with the
        // platform, which knows no package but the installed one.
        window.setWindowManager(
            guestWindowManager(session.screen.display.display),
            hostToken,
            host.packageName,
        )
        field(activity, "mWindowManager", window.windowManager)
        field(activity, "mWindow", window)
        window.callback = activity
        // attach() makes the activity its window inflater's private factory, so
        // every inflated tag passes Activity.onCreateView first. FragmentActivity
        // builds <fragment> and FragmentContainerView there; without it the view
        // constructor alone runs and throws "must be within a FragmentActivity".
        runCatching {
            LayoutInflater::class.java
                .getDeclaredMethod("setPrivateFactory", LayoutInflater.Factory2::class.java)
                .apply { isAccessible = true }
                .invoke(window.layoutInflater, activity)
        }.onFailure { error ->
            ArmbatLog.w("Armbat", "launch: window inflater private factory not set: $error")
        }
        val attributes = window.attributes
        attributes.flags = attributes.flags or
            WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or
            WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS
        window.attributes = attributes

        // The archive's theme is what removes the title bar and the action
        // bar; without it the guest gets the platform default and its content
        // is laid out below a strip that the guest does not account for.
        if (theme != 0) {
            // Not on the stack yet: childTheme has to be told which activity
            // the platform is theming.
            theming = activity
            try {
                activity.setTheme(theme)
            } finally {
                theming = null
            }
        }
        activity.setIntent(request.intent)

        // The activity joins the stack before onCreate runs. An archive may
        // finish an activity from inside its own onCreate -- Marmalade's
        // permission screen starts the loader and then ends itself -- and
        // finish() arrives here as finishFromChild on the host. An activity the
        // session does not know yet is mistaken for a foreign child, and the
        // host ends instead: the window goes away while the guest keeps running
        // behind it. Registered first, the same finish() becomes the ordinary
        // "finish while creating" the queue already supports.
        val frame = GuestFrame(host, session.virtualWidth, session.virtualHeight, activity)
        val hosted = Hosted(hostedInfo(archive), activity, window, frame, request.requestCode, request.savedState)
        session.stack.addLast(hosted)
        try {
            ArmbatLog.i(TAG, "lifecycle: onCreate calling ${activity.javaClass.name}")
            lifecycle(activity, "onCreate", request.savedState)
        } catch (error: Throwable) {
            session.stack.remove(hosted)
            throw error
        }
        ArmbatLog.i(TAG, "lifecycle: onCreate returned")
        followRequestedOrientation(session, hosted)
        // An activity that finished inside onCreate never gets a decor from the
        // platform: it is not resumed, so nothing asks its window for one.
        // Building it anyway inflates the window layout against a theme the
        // trampoline never needed: Chrome's ChromeLauncherActivity hands the
        // intent on, finishes, and its LauncherTheme decor then failed with
        // "Unable to find resource ID #0x7f130105", which ended the launch.
        if (hosted.finished) {
            return hosted
        }
        // A WebView built in onCreate has its first page requested but not yet
        // loaded: what is added to it now is there before that page's scripts.
        GuestWebView.prepare(window.decorView)
        // The window's decor exists only once onCreate has set its content, so
        // it is transplanted into the frame after the callback, not before it.
        frame.addView(
            window.decorView,
            FrameLayout.LayoutParams(session.virtualWidth, session.virtualHeight),
        )
        return hosted
    }

    /** Puts the activity's decor into the host and makes it the visible one. */
    private fun settle(hosted: Hosted) {
        closing?.let { (it.parent as? ViewGroup)?.removeView(it) }
        closing = null
        val frame = hosted.frame
        // The guest decor is not a window of its own, so the host's system bar
        // insets must not reach it: they would shift its content down inside
        // the virtual area while the guest still hit-tests from 0.
        frame.setOnApplyWindowInsetsListener { _, insets ->
            frame.keyboard(insets.getInsets(android.view.WindowInsets.Type.ime()).bottom)
            android.view.WindowInsets.CONSUMED
        }
        stage(LaunchStage.READY)
        if (presence.covered) {
            // Under the library, in the place of the activity before it.
            val content = host.findViewById<ViewGroup>(android.R.id.content)
            for (index in content.childCount - 1 downTo 0) {
                if (content.getChildAt(index) is GuestFrame) {
                    content.removeViewAt(index)
                }
            }
            content.addView(frame, 0)
            frame.cover()
        } else {
            frame.uncover()
            host.setContentView(frame)
        }
        // With the window on screen the activity gets the queue its window
        // reads touches from, which is the moment the platform reports it: the
        // queue belongs to the window and arrives once the window exists, not
        // when the archive happens to create a surface of its own.
        GuestNatives.inputQueue()
        androidx.core.view.WindowCompat.setDecorFitsSystemWindows(host.window, false)
        if (!presence.covered) {
            hideBars(frame)
        }
        this.hosted = hosted
        GuestWindows.picture = { this.hosted?.frame?.picture() }
        ArmbatLog.i(TAG, "guest activity shown: ${hosted.info.name}")
        val windowSurfaces = if (GuestLibraries.archive.isEmpty()) null else java.util.function.IntSupplier(GuestNatives::windowSurfaces)
        GuestSurfaces.watch(hosted.window.decorView, windowSurfaces, GuestFrameRate.chosen)
    }

    private fun hideBars(frame: View) {
        val bars = androidx.core.view.WindowCompat.getInsetsController(host.window, frame)
        bars.hide(androidx.core.view.WindowInsetsCompat.Type.systemBars())
        bars.systemBarsBehavior =
            androidx.core.view.WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
    }

    /**
     * Takes an activity off the screen without ending it.
     *
     * Another activity of the archive is above it now, so it goes through the
     * two steps the platform runs for a covered activity, and keeps everything
     * it built: the frame, the views and its state stay for the moment it is
     * resumed again.
     */
    private fun suspendHosted(hosted: Hosted) {
        hosted.quiet(stop = true)
        if (this.hosted === hosted) {
            this.hosted = null
        }
    }

    /**
     * Ends an activity for good.
     *
     * The archive's finish() arrives here through the host (see createHosted)
     * instead of through the activity service, so the container ends the
     * activity itself, in the order the platform would.
     */
    private fun destroyHosted(hosted: Hosted) {
        if (hosted.destroyed) {
            return
        }
        retire(hosted)
        lastCalls(hosted).forEach { it() }
    }

    private fun retire(hosted: Hosted) {
        hosted.destroyed = true
        // Before onDestroy: the archive may call finish() again from there.
        retired.add(hosted.activity)
        if (this.hosted === hosted) {
            this.hosted = null
        }
    }

    /** onPause, onStop and onDestroy. What the archive asks for in one of them is applied after it. */
    private fun lastCalls(hosted: Hosted): List<() -> Unit> = listOf<() -> Unit>(
        { hosted.quiet(stop = false) },
        { hosted.quiet(stop = true) },
        {
            lifecycle(hosted.activity, "onDestroy")
            ArmbatLog.i(TAG, "destroy: destroyed ${hosted.info.name}")
        },
    ).map { call ->
        {
            pending.hold {
                runCatching(call).onFailure { ArmbatLog.w(TAG, "guest activity ${hosted.info.name}: ${it.cause ?: it}") }
            }
        }
    }

    /**
     * An archive activity called finish().
     *
     * The guest activity is a child of the host activity (see createHosted), so
     * the platform hands that request here instead of ending the container's own
     * activity. It is queued: a finish() from onCreate must not run inside the
     * callback that made it.
     *
     * Returns false when the activity is not one of the archive's, so the host
     * can let the platform handle its own children.
     */
    fun finishGuestActivity(activity: Activity): Boolean {
        val hosted = session?.stack?.firstOrNull { it.activity === activity }
        if (hosted == null) {
            if (activity in retired) {
                ArmbatLog.i(TAG, "finish() after destroy ignored: ${activity.javaClass.name}")
                return true
            }
            return false
        }
        finish(hosted)
        return true
    }

    private fun finish(hosted: Hosted) {
        if (hosted.finished) return
        hosted.finished = true
        // Activity.finish() reads the result under the activity's lock and hands
        // it to the system there and then; take it at the same point.
        hosted.finishedResult = synchronized(hosted.activity) {
            resultCode(hosted.activity) to resultData(hosted.activity)
        }
        // Activity.isFinishing reads this field, and the platform would have set
        // it: an archive that checks it after finish() has to see the truth.
        optional(hosted.activity, "mFinished", true)
        request(Action.Finish(hosted))
    }

    /**
     * Hosts an intent that names one of the archive's own activities.
     *
     * The archive is not installed, so the platform has no record of its
     * activities and an explicit intent naming one comes back as
     * ActivityNotFoundException. The class itself is already loaded from the
     * archive's dex in this process, so the activity is built here instead.
     * An implicit intent is the archive's when [implicitArchiveActivity] says
     * so.
     *
     * Returns false for anything the guest does not own, including a class its
     * class loader did not define: that intent has to leave the container.
     */
    fun startGuestActivity(intent: Intent, requestCode: Int): Boolean {
        val session = session ?: return false
        val named = intent.component?.className ?: implicitArchiveActivity(
            intent,
            session.prepared.packageName,
            host.packageName,
            session.activityFilters,
        ) {
            host.packageManager.queryIntentActivities(intent, PackageManager.MATCH_DEFAULT_ONLY).isNotEmpty()
        } ?: return false
        val className = resolveGuestClass(session, named, Activity::class.java) ?: return false
        ArmbatLog.i(TAG, "guest activity requested: $className")
        // The copy carries the resolved class and the archive's package: the
        // intent is handed to the guest through setIntent, so both halves have
        // to describe the package GuestPackageManager answers for.
        val forwarded = Intent(intent)
        forwarded.component = ComponentName(session.prepared.packageName, className)
        request(Action.Start(className, forwarded, requestCode))
        return true
    }

    /**
     * The class an intent names when that intent belongs to the archive.
     *
     * A guest normally names the archive's own package, but the container's
     * name still reaches an intent built from a path or an identity the
     * platform reported, so a class name in the container's namespace is
     * resolved to the archive's part after it as well.
     */
    private fun resolveGuestClass(session: Session, name: String, base: Class<*>): String? {
        val archive = session.prepared.packageName
        val container = host.packageName
        val candidates = buildList {
            add(name)
            if (name.startsWith("$container.")) {
                add(archive + name.removePrefix(container))
            }
            if (name.startsWith(".")) {
                add(archive + name)
            }
        }
        for (candidate in candidates) {
            val type = runCatching {
                Class.forName(candidate, false, session.prepared.loader)
            }.getOrNull() ?: continue
            if (type.classLoader === session.prepared.loader && base.isAssignableFrom(type)) {
                return candidate
            }
        }
        return null
    }

    /**
     * The archive's services, hosted in this process (see [GuestServices]). An
     * intent belongs to them when it names a Service class of the archive's dex;
     * anything else still goes to the platform.
     */
    private val services = GuestServices(::resolveGuestService, ::createGuestService)

    /** Keeps the session while a foreground service runs without an activity (see [GuestBackground]). */
    private val background by lazy {
        GuestBackground(
            services.foreground,
            screenless = {
                session?.let { current -> current.stack.isEmpty() && !pending.any { it is Action.Start } } == true
            },
        )
    }

    private fun resolveGuestService(intent: Intent): ComponentName? {
        val session = session ?: return null
        val component = intent.component ?: return null
        val className = resolveGuestClass(session, component.className, Service::class.java)
            ?: return null
        return ComponentName(session.prepared.packageName, className)
    }

    /**
     * A service gets what Service.attach would give it, the way createHosted
     * gives an activity what Activity.attach would: the guest context as its
     * base, the guest Application, its class name and token, and the activity
     * manager its stopSelf and startForeground talk to.
     */
    private fun createGuestService(
        component: ComponentName,
        token: IBinder,
        activityManager: Any?,
    ): Service {
        val session = session ?: throw IllegalStateException("no guest session")
        val service = session.prepared.loader.loadClass(component.className)
            .getDeclaredConstructor().newInstance() as Service
        attachBaseContext(service, session.context)
        optional(service, "mThread", activityThread())
        optional(service, "mClassName", component.className)
        optional(service, "mToken", token)
        optional(service, "mApplication", session.application)
        optional(service, "mActivityManager", activityManager)
        return service
    }

    /**
     * Hands the result of a finished activity to the one that asked for it,
     * which is the step ActivityThread takes before it resumes the caller.
     */
    private fun deliverResult(caller: Hosted, finished: Hosted) {
        val requestCode = finished.requestCode
        if (requestCode < 0) {
            return
        }
        val current = resultCode(finished.activity)
        val (code, data) = finished.finishedResult ?: (current to resultData(finished.activity))
        // An archive often ends itself on a result it did not expect (SMU's
        // MainActivity kills its process on anything but RESULT_FIRST_USER from
        // its installer), so the code it was handed is what explains the exit.
        ArmbatLog.i(
            TAG,
            "guest activity result: ${finished.info.name} -> ${caller.info.name} " +
                "request=$requestCode code=$code data=${data != null}" +
                if (current != code) " (set to $current after finish(), which the platform ignores)" else "",
        )
        callOnActivityResult(caller.activity, requestCode, code, data)
    }

    /** Activity.onActivityResult is protected; the platform calls it the same way. */
    private fun callOnActivityResult(activity: Activity, requestCode: Int, code: Int, data: Intent?) {
        runCatching {
            val method = Activity::class.java.getDeclaredMethod(
                "onActivityResult",
                Integer.TYPE,
                Integer.TYPE,
                Intent::class.java,
            )
            method.isAccessible = true
            method.invoke(activity, requestCode, code, data)
        }.onFailure { ArmbatLog.w(TAG, "guest activity result: $it") }
    }

    /** A guest permission request the container's activity is asking for. */
    private class PendingPermissions(
        val activity: Activity,
        val who: String,
        val requestCode: Int,
        val permissions: Array<String>,
    )

    private val pendingPermissions = HashMap<Int, PendingPermissions>()
    private var nextPermissionCode = FIRST_PERMISSION_CODE

    /**
     * Asks the platform for the guest's permissions through the container's
     * activity, which holds every permission the guest can have. The storage
     * ones are answered from all files access without asking, and the ones a
     * phone grants at install are granted (GuestPackageManager.grantedAtInstall),
     * the same answers the guest's checkSelfPermission gives.
     */
    private fun requestGuestPermissions(activity: Activity, who: String, intent: Intent, requestCode: Int) {
        val permissions = intent.getStringArrayExtra(EXTRA_PERMISSION_NAMES) ?: emptyArray()
        host.runOnUiThread {
            val code = nextPermissionCode
            nextPermissionCode = if (code >= LAST_PERMISSION_CODE) FIRST_PERMISSION_CODE else code + 1
            pendingPermissions[code] = PendingPermissions(activity, who, requestCode, permissions)
            val asked = permissions.filterNot { grantedWithoutAsking(activity, it) }.toTypedArray()
            ArmbatLog.i(TAG, "guest permission request $requestCode for ${permissions.joinToString()}")
            if (asked.isEmpty()) {
                // Once the callback that asks has returned, as the platform's answer.
                host.window.decorView.post { answerWithoutAsking(code) }
            } else {
                host.requestPermissions(asked, code)
            }
        }
    }

    /**
     * On a phone the permission screen is an activity of its own even when it
     * has nothing to ask: the one that asked is paused, gets its answer and is
     * resumed. ES File Explorer goes on from its splash in that onResume.
     */
    private fun answerWithoutAsking(code: Int) {
        val asking = pendingPermissions[code]?.activity ?: return
        val screen = hosted?.takeIf { it.activity === asking }
        if (screen == null) {
            deliverGuestPermissions(code, emptyArray(), IntArray(0))
            return
        }
        // Not caught: what the archive throws from its answer ends the process
        // with a crash report, as on a phone.
        screen.answered(presence, pending, { hosted }) {
            deliverGuestPermissions(code, emptyArray(), IntArray(0))
        }
    }

    private fun grantedWithoutAsking(activity: Activity, permission: String): Boolean =
        grantedByAllFiles(permission) ||
            (activity.packageManager as? GuestPackageManager)?.grantedAtInstall(permission) == true

    /**
     * The container's activity got an answer. If it is one the guest asked
     * for, the guest activity receives it the way the platform delivers it,
     * through dispatchActivityResult with the request's who, so a fragment's
     * request reaches that fragment and the activity's own request flag is
     * cleared. Returns false for the container's own requests.
     */
    fun deliverGuestPermissions(code: Int, permissions: Array<String>, results: IntArray): Boolean {
        val pending = pendingPermissions.remove(code) ?: return false
        val answers = permissions.indices.associate { permissions[it] to results.getOrNull(it) }
        // The platform answers "denied" when a request is cancelled (no
        // permissions in the answer); a name it did not answer stays denied.
        val granted = IntArray(pending.permissions.size) { index ->
            val name = pending.permissions[index]
            when {
                grantedWithoutAsking(pending.activity, name) -> PackageManager.PERMISSION_GRANTED
                else -> answers[name] ?: PackageManager.PERMISSION_DENIED
            }
        }
        ArmbatLog.i(
            TAG,
            "guest permission result ${pending.requestCode}: " +
                pending.permissions.indices.joinToString { "${pending.permissions[it]}=${granted[it]}" },
        )
        val data = Intent()
            .putExtra(EXTRA_PERMISSION_NAMES, pending.permissions)
            .putExtra(EXTRA_PERMISSION_RESULTS, granted)
        // The platform hides dispatchActivityResult from reflection
        // (NoSuchMethodException on Android 16), so native code calls it.
        val dispatched = GuestNatives.dispatchActivityResult(
            pending.activity,
            pending.who,
            pending.requestCode,
            Activity.RESULT_OK,
            data,
            "permissions",
        )
        if (!dispatched) {
            ArmbatLog.w(TAG, "guest permission result: dispatchActivityResult not found")
            // The activity's own request can still be answered directly; a
            // fragment's cannot be found without the platform's dispatch.
            if (pending.who == PERMISSIONS_WHO_PREFIX) {
                pending.activity.onRequestPermissionsResult(pending.requestCode, pending.permissions, granted)
            }
        }
        return true
    }

    /**
     * A guest activity's start of another application for a result. The
     * container's activity makes the start under a code of its own (two guest
     * activities may use the same code, and any code of the guest's may clash
     * with the container's), and the answer goes back to [activity] under the
     * guest's [requestCode] and [who]. [activity] is null for a request a
     * recreated process read back from the saved state; [className] then names
     * the activity that comes back for it.
     */
    private class ExternalRequest(
        val activity: Activity?,
        val className: String,
        val who: String?,
        val requestCode: Int,
    )

    /** Requests still waiting for their answer, by container code, oldest first. */
    private val externalRequests = LinkedHashMap<Int, ExternalRequest>()
    private var nextExternalCode = FIRST_EXTERNAL_CODE

    /** Answers that arrived before the recreated activity they belong to existed. */
    private class RestoredResult(val request: ExternalRequest, val resultCode: Int, val data: Intent?)

    private val restoredResults = ArrayList<RestoredResult>()

    /** The activity a recreated process starts with, instead of the launcher one. */
    private class Restore(val apkPath: String, val className: String, val intent: Intent?, val state: Bundle?)

    private var restore: Restore? = null

    /**
     * A guest activity starts something outside the archive: a camera, a
     * document picker, a share target, an account chooser. The intent leaves
     * through the container's activity with the archive's content URIs
     * exported (GuestUriProxy). The guest activity is the container's child,
     * so the platform hands an answer to the container's activity: a start for
     * a result is therefore made by that activity under a code of its own and
     * remembered, and [deliverExternalResult] hands the answer back. Before,
     * the answer reached the container's onActivityResult and was dropped.
     */
    fun startExternal(activity: Activity?, who: String?, intent: Intent, requestCode: Int, options: Bundle?) {
        if (keepsAllFilesAccessInside(intent)) {
            answerAllFilesAccess(activity, who, requestCode)
            return
        }
        val exported = GuestUriProxy.export(intent)
        if (requestCode < 0 || activity == null) {
            ArmbatLog.i(TAG, "guest startActivity leaves the container: $intent")
            host.startActivity(exported, options)
            return
        }
        val code = addExternalRequest(activity, who, requestCode)
        ArmbatLog.i(TAG, "guest startActivityForResult $requestCode leaves the container as $code: $intent")
        try {
            @Suppress("DEPRECATION")
            host.startActivityForResult(exported, code, options)
        } catch (error: RuntimeException) {
            // ActivityNotFoundException and the like reach the guest as they
            // would from its own activity, and nothing will answer the request.
            synchronized(externalRequests) { externalRequests.remove(code) }
            throw error
        }
    }

    /**
     * A start for a result of the "all files access" screen
     * ([keepsAllFilesAccessInside]) gets what a user leaving that screen with
     * Back gives: RESULT_CANCELED with no data, a moment later, and the guest
     * then reads isExternalStorageManager again as it would on a phone.
     */
    private fun answerAllFilesAccess(activity: Activity?, who: String?, requestCode: Int) {
        if (requestCode < 0 || activity == null) {
            return
        }
        val code = addExternalRequest(activity, who, requestCode)
        host.window.decorView.post { deliverExternalResult(code, Activity.RESULT_CANCELED, null) }
    }

    /**
     * The IntentSender form of [startExternal]: Activity.startIntentSenderForResult
     * of a guest activity, which a PendingIntent of another application (a
     * resolution or a sign-in screen) needs. The fill-in intent's URIs are
     * exported the same way.
     */
    fun startExternalSender(
        activity: Activity,
        sender: IntentSender,
        requestCode: Int,
        fillIn: Intent?,
        flagsMask: Int,
        flagsValues: Int,
        extraFlags: Int,
        options: Bundle?,
    ) {
        val exported = fillIn?.let { GuestUriProxy.export(it) }
        if (requestCode < 0) {
            ArmbatLog.i(TAG, "guest startIntentSender leaves the container: $sender")
            host.startIntentSender(sender, exported, flagsMask, flagsValues, extraFlags, options)
            return
        }
        val code = addExternalRequest(activity, null, requestCode)
        ArmbatLog.i(TAG, "guest startIntentSenderForResult $requestCode leaves the container as $code: $sender")
        try {
            @Suppress("DEPRECATION")
            host.startIntentSenderForResult(sender, code, exported, flagsMask, flagsValues, extraFlags, options)
        } catch (error: Exception) {
            synchronized(externalRequests) { externalRequests.remove(code) }
            throw error
        }
    }

    private fun addExternalRequest(activity: Activity, who: String?, requestCode: Int): Int =
        synchronized(externalRequests) {
            // A request nobody answered (the other application kept its task)
            // must not hold its code for ever: the oldest one gives way.
            if (externalRequests.size > LAST_EXTERNAL_CODE - FIRST_EXTERNAL_CODE) {
                externalRequests.remove(externalRequests.keys.first())
            }
            var code = nextExternalCode
            while (code in externalRequests) {
                code = if (code >= LAST_EXTERNAL_CODE) FIRST_EXTERNAL_CODE else code + 1
            }
            nextExternalCode = if (code >= LAST_EXTERNAL_CODE) FIRST_EXTERNAL_CODE else code + 1
            externalRequests[code] = ExternalRequest(activity, activity.javaClass.name, who, requestCode)
            code
        }

    /**
     * The container's activity got an answer. One for a guest request goes to
     * the guest activity that asked, the way the platform delivers it: through
     * dispatchActivityResult with the request's who and code, so the activity's
     * onActivityResult (and AndroidX's ActivityResultRegistry behind it) or the
     * fragment that asked receives it, before the activity resumes. An answer
     * for an activity a recreated process has not brought back yet waits for
     * it. Returns false for the container's own requests.
     */
    fun deliverExternalResult(code: Int, resultCode: Int, data: Intent?): Boolean {
        if (code !in FIRST_EXTERNAL_CODE..LAST_EXTERNAL_CODE) {
            return false
        }
        val request = synchronized(externalRequests) { externalRequests.remove(code) }
        if (request == null) {
            ArmbatLog.w(TAG, "guest activity result $code: no request waits for it")
            return true
        }
        val stack = session?.stack
        val activity = if (request.activity != null) {
            request.activity.takeIf { asked -> stack?.any { it.activity === asked && !it.destroyed } == true }
        } else {
            stack?.lastOrNull { it.activity.javaClass.name == request.className && !it.destroyed }?.activity
        }
        when {
            activity != null -> dispatchExternal(activity, request, resultCode, data)
            request.activity == null && restore != null -> {
                ArmbatLog.i(TAG, "guest activity result ${request.requestCode} waits for ${request.className}")
                restoredResults.add(RestoredResult(request, resultCode, data))
            }
            else -> ArmbatLog.w(TAG, "guest activity result ${request.requestCode}: ${request.className} is gone")
        }
        return true
    }

    private fun dispatchExternal(activity: Activity, request: ExternalRequest, resultCode: Int, data: Intent?) {
        ArmbatLog.i(
            TAG,
            "guest activity result from outside: ${request.className} request=${request.requestCode} " +
                "code=$resultCode data=${data != null}",
        )
        // ActivityThread gives the answer the receiving activity's class
        // loader, so extras of the guest's own classes can be read.
        data?.setExtrasClassLoader(activity.classLoader)
        if (!GuestNatives.dispatchActivityResult(activity, request.who, request.requestCode, resultCode, data, "external")) {
            ArmbatLog.w(TAG, "guest activity result: dispatchActivityResult not found")
            if (request.who == null) {
                callOnActivityResult(activity, request.requestCode, resultCode, data)
            }
        }
    }

    /** A recreated activity has started: the answers that waited for it arrive. */
    private fun deliverRestoredResults(hosted: Hosted) {
        val name = hosted.activity.javaClass.name
        val ready = restoredResults.filter { it.request.className == name }
        restoredResults.removeAll(ready.toSet())
        ready.forEach { dispatchExternal(hosted.activity, it.request, it.resultCode, it.data) }
    }

    /**
     * The container's activity saves its state while a guest request is out:
     * the other application is in front, and the platform may end this
     * process before it answers. Saved with that state, the only state the
     * platform keeps for this process, is what a new one needs to hand the
     * answer over: the archive, the activity that asked last with its intent
     * and its own saved state, and that activity's requests. The platform
     * would bring back the whole task; the container brings back only the
     * activity that waits, so the archive's activities below it are gone
     * after such a restore.
     */
    fun saveExternalRequests(outState: Bundle) {
        val session = session ?: return
        val requests = synchronized(externalRequests) { externalRequests.entries.map { it.key to it.value } }
        val latest = requests.lastOrNull()?.second ?: return
        val activity = latest.activity ?: return
        if (session.stack.none { it.activity === activity && !it.destroyed }) {
            return
        }
        val mine = requests.filter { it.second.activity === activity }
        val state = Bundle()
        runCatching { instrumentation.callActivityOnSaveInstanceState(activity, state) }
            .onFailure { ArmbatLog.w(TAG, "guest restore: onSaveInstanceState failed", it) }
        outState.putBundle(
            EXTERNAL_STATE_KEY,
            Bundle().apply {
                putString("apk", session.prepared.apkPath)
                putString("class", latest.className)
                putParcelable("intent", activity.intent)
                putBundle("state", state)
                putIntArray("codes", mine.map { it.first }.toIntArray())
                putStringArray("who", mine.map { it.second.who }.toTypedArray())
                putIntArray("requests", mine.map { it.second.requestCode }.toIntArray())
            },
        )
        ArmbatLog.i(TAG, "guest restore: ${latest.className} saved with ${mine.size} request(s) out")
    }

    /**
     * Reads back what [saveExternalRequests] saved, in a recreated process.
     * Returns the archive to start again, which then begins with the activity
     * that waits (see start); null when nothing waits.
     */
    fun restoreExternalRequests(saved: Bundle?): String? {
        val bundle = saved?.getBundle(EXTERNAL_STATE_KEY) ?: return null
        val apk = bundle.getString("apk") ?: return null
        val className = bundle.getString("class") ?: return null
        val codes = bundle.getIntArray("codes") ?: IntArray(0)
        val whos = bundle.getStringArray("who")
        val requestCodes = bundle.getIntArray("requests") ?: IntArray(0)
        synchronized(externalRequests) {
            codes.forEachIndexed { index, code ->
                val requestCode = requestCodes.getOrNull(index) ?: return@forEachIndexed
                externalRequests[code] = ExternalRequest(null, className, whos?.getOrNull(index), requestCode)
            }
        }
        val intent = androidx.core.os.BundleCompat.getParcelable(bundle, "intent", Intent::class.java)
        restore = Restore(apk, className, intent, bundle.getBundle("state"))
        ArmbatLog.i(TAG, "guest restore: $className of $apk waits for ${codes.size} answer(s)")
        return apk
    }

    /** The archive to restore is gone from the library: its answers are dropped. */
    fun dropRestore() {
        restore = null
        restoredResults.clear()
        synchronized(externalRequests) { externalRequests.values.removeAll { it.activity == null } }
    }

    /** The result an archive set before finishing, as the platform reads it. */
    private fun resultCode(activity: Activity): Int = runCatching {
        Activity::class.java.getDeclaredField("mResultCode").let {
            it.isAccessible = true
            it.getInt(activity)
        }
    }.getOrDefault(Activity.RESULT_CANCELED)

    private fun resultData(activity: Activity): Intent? = runCatching {
        Activity::class.java.getDeclaredField("mResultData").let {
            it.isAccessible = true
            it.get(activity) as Intent?
        }
    }.getOrNull()

    /**
     * The token of the platform activity the guest is drawn in.
     *
     * The guest activity is a child of that activity, so this is the token the
     * platform knows: it is what makes isTaskRoot() answer about the task the
     * container lives in instead of about a record that does not exist.
     */
    private val hostToken: IBinder? by lazy {
        runCatching {
            val method = Activity::class.java.getDeclaredMethod("getActivityToken")
            method.isAccessible = true
            method.invoke(host) as IBinder?
        }.getOrNull()
    }

    /**
     * Starts an archive. The native world is built on a worker thread and the
     * guest's window and lifecycle are then created on the main thread; the
     * callback reports null on success. [extras] go into the intent the
     * archive's activity sees as getIntent(), the way `am start --ez/--es`
     * reaches an installed application.
     */
    fun launch(apkPath: String, extras: Bundle? = null, onResult: (String?) -> Unit) {
        if (!claim.take(this)) {
            // Another copy of the container's activity holds the process.
            onResult(host.getString(R.string.game_close_first))
            return
        }
        stage(LaunchStage.PREPARE)
        // From here on the process carries an application: it has to keep the
        // importance a running one has, or being covered by another window is
        // enough for the platform to end it. The service is asked for now, on
        // the main thread and before the world is built, so the platform has
        // created and started it long before any guest code can hold that
        // thread (whenForeground below).
        GuestService.start(host)
        ownTask = host.taskId.takeIf(::taskIsThere)
        swipedGame.watch()
        Thread({
            var prepared: Prepared? = null
            var failure: String? = null
            try {
                prepared = prepare(apkPath)
            } catch (error: Throwable) {
                ArmbatLog.e(TAG, "guest launch failed", error)
                failure = "${error.javaClass.simpleName}: ${error.message ?: host.getString(R.string.error_no_message)}"
            }
            val ready = prepared
            host.runOnUiThread {
                if (ready == null) {
                    claim.release(this)
                }
                claim.loaded()
                // The activity may have gone away while the guest booted; putting
                // its view back at that point would resurrect a destroyed window.
                if (host.isDestroyed || host.isFinishing) {
                    ArmbatLog.w(TAG, "launch: container activity gone before start, guest dropped")
                    GuestService.stop(host)
                    return@runOnUiThread
                }
                if (ready == null) {
                    GuestService.stop(host)
                    onResult(failure)
                    return@runOnUiThread
                }
                // A guest that holds the main thread in its Application or first
                // activity (Skype waits there for its audio thread) would keep
                // the service from ever reaching startForeground, and the
                // platform ends the process for that.
                GuestService.whenForeground {
                    if (host.isDestroyed || host.isFinishing) {
                        ArmbatLog.w(TAG, "launch: container activity gone before start, guest dropped")
                        GuestService.stop(host)
                        return@whenForeground
                    }
                    onResult(try {
                        start(ready, extras)
                        null
                    } catch (error: Throwable) {
                        ArmbatLog.e(TAG, "guest launch failed", error)
                        "${error.javaClass.simpleName}: ${error.message ?: host.getString(R.string.error_no_message)}"
                    })
                }
            }
        }, "armbat-launch").start()
    }

    /** Any thread: asked of the platform, which needs nothing from the main thread for it. */
    private fun taskIsThere(id: Int): Boolean = runCatching {
        host.getSystemService(android.app.ActivityManager::class.java).appTasks.any { it.taskInfo.taskId == id }
    }.getOrDefault(true)

    /** From the thread of [swipedGame]; the main thread never gets to [destroy]. */
    private fun endSwiped() {
        ArmbatLog.w(TAG, "main thread: the player swiped the game away and it does not answer, the process ends")
        Looper.getMainLooper().thread.stackTrace.forEach { ArmbatLog.w(TAG, "main thread:   at $it") }
        kill()
    }

    private fun stage(value: LaunchStage) {
        ArmbatLog.i(TAG, "launch stage: $value")
        CopyBreak.stage(value)
        host.runOnUiThread {
            if (!host.isDestroyed && !host.isFinishing) {
                onStage?.invoke(value)
            }
        }
    }

    /** The game's own switches for this run, and an eye on a heavy one that [TestedGames] turned on. */
    private fun followTested(prepared: Prepared) {
        val name = prepared.packageName
        val offline = GuestOffline.start(host, name, prepared.versionCode)
        val sixtyFps = GuestFpsLimit.start(host, name, prepared.versionCode)
        TestedSettings.log(
            name,
            TestedSetting.SIXTY_FPS to sixtyFps,
            TestedSetting.SHARP to prepared.sharp,
            TestedSetting.OFFLINE to offline,
        )
        val heavy = when {
            sixtyFps.tested -> TestedSetting.SIXTY_FPS
            prepared.sharp.tested -> TestedSetting.SHARP
            else -> return
        }
        val context = host.applicationContext
        slowGame = SlowGame(context, GuestNatives::framesShown) {
            if (heavy != TestedSetting.SIXTY_FPS || GuestFpsLimit.inUse(name)) {
                TestedSettings.tooSlow(context, heavy, name)
            }
        }
    }

    /** The container is on its way to the screen; [resume] follows and brings the archive along. */
    fun hostStarted() {
        threadWindows?.started(host)
        presence.hostStarted(alive = session != null)
    }

    fun pause() {
        presence.hostPaused()
        slowGame?.paused()
        if (session != null) {
            windowKeys.leaving()
        }
        hosted?.let {
            // First: a game may never come back from its onPause.
            mainCheck.left()
            settleDown(it, stop = false)
        }
    }

    /**
     * The container left the screen. An archive that ended behind the library
     * takes the process with it now, unless the library is still at work
     * ([busy]).
     */
    fun stop(busy: Boolean) {
        threadWindows?.stopped(host)
        presence.hostStopped()
        hosted?.let { settleDown(it, stop = true) }
        if (over && !busy) {
            destroy()
            onFinished?.invoke()
        }
    }

    // Outside the queue there is nobody to take what an archive's callback
    // throws; it is logged, and the archive stays where it was put.
    private fun settleDown(hosted: Hosted, stop: Boolean) {
        pending.hold {
            runCatching { hosted.quiet(stop) }
                .onFailure { ArmbatLog.w(TAG, "guest ${hosted.info.name} on its way out: ${it.cause ?: it}") }
        }
    }

    /** Whether an archive is loaded in this process, on screen or behind the library. */
    fun isRunning(): Boolean = session != null

    /** Whether an archive holds the window. */
    fun isShown(): Boolean = session != null && !presence.covered

    /** The player is in the library, and an archive is alive behind it. */
    fun isBehindLibrary(): Boolean = session != null && presence.libraryInFront

    private val alive: Prepared? get() = claim.holder?.session?.prepared

    /** The archive that is alive in this process, also behind another copy of the container's activity, or null. */
    val alivePath: String? get() = alive?.apkPath
    val alivePackage: String? get() = alive?.packageName

    /** What a tap on [apkPath] does (see [GuestPresence.choose]). */
    internal fun choose(apkPath: String): GuestPresence.Choice = GuestPresence.choose(alivePath, claim.taken, apkPath)

    /**
     * Whether the library may come over the archive. Not while a window of the
     * archive holds on to the keys ([WindowKeys]): Back would freeze the
     * library, and Android would end the process.
     *
     * With the archive still on the screen (a notification was tapped, or the
     * library's icon beside it in split screen) its windows are hidden here
     * too: once [cover] has taken its surface, their thread may answer nobody,
     * and one left in sight would take the library's touches.
     */
    fun libraryFits(): Boolean {
        if (presence.covered) {
            return true
        }
        val left = windowKeys.settled
        val fits = windowKeys.settle() && (left || hiddenWindows.hideNow(WindowKeys.PATIENCE_MS, ::notOurs))
        if (!fits) {
            hiddenWindows.show()
            ArmbatLog.w(TAG, "windows: one on the game's own thread does not answer; the game stays, not the library")
        }
        return fits
    }

    private fun notOurs(root: View): Boolean = root !== host.window.decorView

    /**
     * The library goes over the archive, which is paused and stopped as if
     * another application had come to the front, and stays in memory.
     */
    fun cover() {
        if (session == null || !presence.cover()) {
            return
        }
        slowGame?.paused()
        windowKeys.settle()
        pending.hold {
            hosted?.let {
                settleDown(it, stop = false)
                it.frame.cover()
                settleDown(it, stop = true)
            }
            hiddenWindows.hide(::notOurs)
            val orientation = host.requestedOrientation
            host.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
            presence.holdOrientation(orientation)
            frameRate.clear()
        }
        hideLateWindows()
        ArmbatLog.i(TAG, "guest behind the library: $alivePackage")
    }

    /**
     * A window the archive opens behind the library lies above it: it waits
     * for the archive's return like the ones that were there before. A dialog
     * takes the focus, and the container's activity calls this then; a popup
     * without focus tells nobody, so the list is also read again while the
     * library is in front. With the archive in front, a dialog that a platform
     * class showed is placed over the archive's screen here ([GuestWindows]).
     */
    fun hideLateWindows() {
        val decor = host.window.decorView
        decor.removeCallbacks(watchWindows)
        if (session == null) {
            return
        }
        if (!presence.covered) {
            GuestWindows.followAll(::ofGuest)
            return
        }
        hiddenWindows.hide { ofGuest(it.context) }
        if (presence.libraryInFront) {
            decor.postDelayed(watchWindows, LATE_WINDOW_MS)
        }
    }

    private fun ofGuest(context: Context?): Boolean =
        generateSequence(context) { (it as? android.content.ContextWrapper)?.baseContext }.any { it is GuestContext }

    /** The archive's request for an orientation, kept while the library is in front; false when the window may follow. */
    fun askOrientation(wanted: Int): Boolean = presence.askOrientation(wanted)

    /** The orientation the archive asked for while the library is in front, or null. */
    val heldOrientation: Int? get() = presence.orientation

    /**
     * The player wants the archive that is alive: the copy of the activity that
     * holds it brings it back and comes to the front with its own task. This
     * one goes, when it is another.
     */
    fun wanted() = claim.bringBack(this) { holder, elsewhere ->
        if (elsewhere) {
            ArmbatLog.i(TAG, "launch: $alivePackage is alive in task ${holder.host.taskId}, which comes forward")
            host.getSystemService(android.app.ActivityManager::class.java).moveTaskToFront(holder.host.taskId, 0)
            host.finish()
        }
        holder.onWanted?.invoke()
    }

    /** The player asked for the archive again; the time to its onResume counts from here. */
    fun ask() = presence.ask()

    /**
     * Back to the archive that is alive. One without an activity gets its
     * launcher activity, as a tap on its icon does on a phone. The host has
     * taken the library away.
     */
    fun bringBack() {
        val prepared = session?.prepared ?: return
        over = false
        background.forget()
        val uncovered = presence.uncover()
        val orientation = presence.takeOrientation()
        if (uncovered) {
            orientation?.let { host.requestedOrientation = it }
            hiddenWindows.show()
            // Else [resume] does it, once the platform's list is whole again.
            if (presence.front) {
                windowKeys.back()
            }
        }
        val hosted = hosted
        if (hosted == null) {
            if (session?.stack?.isEmpty() != true || pending.any { it is Action.Start }) {
                return
            }
            ArmbatLog.i(TAG, "guest background: opens ${prepared.name} again")
            request(
                Action.Start(
                    prepared.name,
                    Intent(Intent.ACTION_MAIN).setClassName(prepared.packageName, prepared.name),
                    -1,
                ),
            )
            return
        }
        if (uncovered) {
            hideBars(hosted.frame)
            // Turned while the library was there; an archive that asked for a
            // shape has it already.
            if (orientation == null || GuestOrientation.landscape(orientation) == null) {
                onConfigurationChanged(host.resources.configuration)
            }
        }
        // As on a phone: onResume first, the window and its surfaces after it.
        pending.hold {
            lift(hosted)
            hosted.frame.uncover()
        }
        returned()
    }

    private fun lift(hosted: Hosted) {
        if (!presence.front) {
            return
        }
        frameRate.ask("resume")
        pending.hold {
            runCatching { hosted.raise(presence, pending) }
                .onFailure { ArmbatLog.w(TAG, "guest ${hosted.info.name} on its way back: ${it.cause ?: it}") }
        }
    }

    /**
     * The platform's back action, delivered where the archive actually reads it.
     *
     * A native activity never sees a key in Java: the platform's NativeActivity
     * takes its window's input queue, and every key reaches the archive's own
     * loop as an AINPUT_EVENT_TYPE_KEY event. That is where Minecraft answers
     * back -- its Java dispatchKeyEvent deliberately lets the key up go
     * unanswered and its onBackPressed is empty, so the pause screen is opened
     * natively from AKEYCODE_BACK. The queue is the same one touches go
     * through, so back is queued there first.
     *
     * An archive that never took the queue is an ordinary Java window, and the
     * key goes through its own key handling instead, and so does a queued key
     * the archive's loop finishes as not handled: a game answering in
     * dispatchKeyEvent or onKeyDown gets it, and the default chain ends the
     * archive's activity -- the archive leaving the screen, not the container
     * closing under it.
     *
     * Both halves of the press go to the same side: a game that acts on the key
     * up never sees it otherwise.
     *
     * Returns false when no archive is on screen, so the container keeps its
     * own back behaviour.
     */
    fun pressBack(): Boolean {
        val hosted = hosted?.takeUnless { presence.covered } ?: return false
        val time = android.os.SystemClock.uptimeMillis()
        val down = backKey(time, KeyEvent.ACTION_DOWN)
        val up = backKey(time, KeyEvent.ACTION_UP)
        if (queueKey(hosted, down)) {
            GuestNatives.key(up)
            ArmbatLog.i(TAG, "back: ${hosted.info.name} queued")
            return true
        }
        val handled = runCatching {
            val downHandled = hosted.activity.dispatchKeyEvent(down)
            val upHandled = hosted.activity.dispatchKeyEvent(up)
            downHandled || upHandled
        }.onFailure { ArmbatLog.w(TAG, "back: ${hosted.info.name}: $it") }.getOrDefault(false)
        ArmbatLog.i(TAG, "back: ${hosted.info.name} handled=$handled")
        return true
    }

    /** Any other key the container's window got. False when it is not the archive's (see [GuestFrame.key]). */
    fun key(event: KeyEvent): Boolean {
        val hosted = hosted?.takeUnless { presence.covered } ?: return false
        return hosted.frame.key(event) { queueKey(hosted, it) }
    }

    /** A gamepad's stick, hat or trigger. Null when no archive is on screen (see [GuestFrame.stick]). */
    fun stick(event: MotionEvent): Boolean? =
        hosted?.takeUnless { presence.covered }?.frame?.stick(event, GuestNatives::touch)

    private fun queueKey(hosted: Hosted, event: KeyEvent): Boolean {
        GuestNatives.onKeyRefused = { left -> host.runOnUiThread { keyRefused(hosted, left) } }
        return GuestNatives.key(event)
    }

    /** A queued key the archive left alone, as the platform's window hands it on. */
    private fun keyRefused(pressed: Hosted, event: KeyEvent) {
        if (hosted !== pressed || presence.covered) {
            return
        }
        val handled = runCatching { pressed.activity.dispatchKeyEvent(event) }
            .onFailure { ArmbatLog.w(TAG, "key: ${pressed.info.name}: $it") }.getOrDefault(false)
        if (event.keyCode == KeyEvent.KEYCODE_BACK) {
            ArmbatLog.i(TAG, "back: ${pressed.info.name} left it alone, activity handled=$handled")
        }
    }

    /**
     * One half of a back press, shaped the way a device reports its own back
     * key: a keyboard source and the virtual device, no characters, no repeat.
     * An archive that inspects the event sees what it would see on a phone.
     */
    private fun backKey(time: Long, action: Int): KeyEvent = KeyEvent(
        time,
        time,
        action,
        KeyEvent.KEYCODE_BACK,
        0,
        0,
        KeyCharacterMap.VIRTUAL_KEYBOARD,
        0,
        0,
        InputDevice.SOURCE_KEYBOARD,
    )

    fun resume() {
        threadWindows?.restored(host)
        presence.hostResumed()
        if (!presence.covered) {
            windowKeys.back()
        }
        hideLateWindows()
        hosted?.let(::lift)
        returned()
    }

    /**
     * The window the guest draws into changed its shape.
     *
     * An archive that does not pin an orientation follows the phone -- osu!droid
     * asks for landscape from the onCreate of its menu activity -- and the
     * platform turns this activity with it. The guest's canvas was built for the
     * old shape, so the picture would be a small rectangle in the middle of the
     * window: the canvas is swapped for the new one and the archive is told
     * about the change, as it is told on the device.
     */
    fun onConfigurationChanged(config: Configuration) {
        val session = session ?: return
        if (presence.covered) {
            // The library turned, not the archive.
            return
        }
        frameRate.ask("configuration")
        val landscape = config.orientation == Configuration.ORIENTATION_LANDSCAPE
        if (landscape == session.virtualWidth > session.virtualHeight) {
            return
        }
        // Queued: the platform is still walking its own configuration change,
        // and the activities below are torn down and built again.
        val copy = Configuration(config)
        host.window.decorView.post { rotate(copy) }
    }

    /**
     * An activity that asks for its orientation from code before its window is
     * shown -- PPSSPP calls setRequestedOrientation from onCreate and onResume
     * -- is shown by the platform already turned: the request is applied before
     * the window's first layout. Here the request reaches the platform through
     * the shared token and the phone turns a moment later, after the guest has
     * measured its views and sized its surface for the old shape. An engine that
     * measures its view once per surface change keeps the stale size: PPSSPP
     * then laid its menus out for a portrait screen on a landscape surface,
     * stretched past the right edge, and mapped touches to the wrong places. So
     * the canvas takes the requested shape at once; the platform's own
     * configuration change follows and finds the canvas already turned. Only an
     * explicit landscape or portrait request counts: one that follows the
     * sensor keeps the shape the phone is held in.
     */
    private fun followRequestedOrientation(session: Session, fresh: Hosted) {
        val requested = runCatching { host.requestedOrientation }.getOrNull() ?: return
        val landscape = GuestOrientation.landscape(requested) ?: return
        if (landscape == session.virtualWidth > session.virtualHeight) {
            return
        }
        ArmbatLog.i(TAG, "guest ${fresh.info.name} requested orientation $requested before its window was shown")
        shape(landscape, fresh)
    }

    /** [rotate] ahead of the platform's own configuration change. */
    private fun shape(landscape: Boolean, fresh: Hosted? = null) {
        val config = Configuration(host.resources.configuration)
        config.orientation =
            if (landscape) Configuration.ORIENTATION_LANDSCAPE else Configuration.ORIENTATION_PORTRAIT
        rotate(config, fresh)
    }

    private val orientation = GuestOrientation(
        asked = { host.requestedOrientation },
        ask = {
            ArmbatLog.i(TAG, "guest window follows orientation $it")
            host.requestedOrientation = it
        },
        windowSideways = { host.resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE },
        shape = { shape(it) },
    )

    /**
     * Gives the guest the canvas of the window's new shape (see above). `fresh`
     * is an activity still starting: its canvas changes, but it is not told of a
     * change, as the platform shows it in the new shape from the start.
     */
    private fun rotate(config: Configuration, fresh: Hosted? = null) {
        val session = session ?: return
        val landscape = config.orientation == Configuration.ORIENTATION_LANDSCAPE
        if (landscape == session.virtualWidth > session.virtualHeight) {
            return
        }
        val (width, height) =
            GuestScreen.size(host, session.prepared.targetSdk, session.prepared.sharp.on, landscape)
        ArmbatLog.i(TAG, "guest screen rotated: ${width}x$height")
        val densityDpi = session.prepared.densityDpi
        val metrics = android.util.DisplayMetrics()
        metrics.setTo(session.prepared.resources.displayMetrics)
        metrics.widthPixels = width
        metrics.heightPixels = height
        // The configuration the archive resolves its resources against has to
        // describe the canvas, not the panel: an archive with a landscape
        // layout folder has to see the folder its screen now matches.
        val updated = Configuration(config)
        updated.densityDpi = densityDpi
        updated.screenWidthDp = width * 160 / densityDpi
        updated.screenHeightDp = height * 160 / densityDpi
        updated.smallestScreenWidthDp = min(updated.screenWidthDp, updated.screenHeightDp)
        runCatching { session.prepared.resources.updateConfiguration(updated, metrics) }
            .onFailure { ArmbatLog.w(TAG, "guest configuration: $it") }
        session.prepared.resources.displayMetrics.widthPixels = width
        session.prepared.resources.displayMetrics.heightPixels = height
        session.virtualWidth = width
        session.virtualHeight = height
        runCatching {
            session.screen.display.resize(width, height, densityDpi)
            session.screen.texture.setDefaultBufferSize(width, height)
        }
        // A renderer usually reads the surface once and follows it afterwards,
        // and an activity is told about the new configuration the way the
        // platform tells one that declares it handles the change: the window
        // hands it to the decor, and the view tree lays itself out again on the
        // canvas it now has. Tearing the activities down instead would rebuild
        // an engine in the middle of a session, which is the platform's answer
        // only for an activity that never asked to be kept.
        for (entry in session.stack) {
            entry.frame.resize(width, height)
            if (entry === fresh) {
                continue
            }
            runCatching { entry.activity.onConfigurationChanged(updated) }
                .onFailure { ArmbatLog.w(TAG, "guest configuration ${entry.info.name}: $it") }
        }
    }

    /** Ends the game of this process, whichever copy of the container's activity holds it, and the process. */
    fun endProcess() {
        (claim.holder ?: this).destroy()
        kill()
    }

    fun destroy() {
        if (!claim.mayEnd(this)) {
            // A second copy of the container's activity goes; the game, its
            // service and the process belong to the first.
            return
        }
        // No guest, no requests: an activity an archive asks for while its
        // session is being torn down would otherwise be built on a released
        // display.
        background.forget()
        slowGame?.paused()
        slowGame = null
        over = false
        val ending = session
        pending.hold {
            lastSteps.finish()
            pending.clear()
            ending?.stack?.let { stack ->
                while (stack.isNotEmpty()) {
                    destroyHosted(stack.removeLast())
                }
            }
            hosted = null
            GuestWindows.picture = { null }
            session = null
            // What its last callbacks asked for.
            pending.clear()
        }
        runCatching { ending?.screen?.display?.release() }
        runCatching { ending?.screen?.surface?.release() }
        runCatching { ending?.screen?.texture?.release() }
        presence.uncover()
        presence.takeOrientation()
        hiddenWindows.forget()
        windowKeys.forget()
        // The library is a list, and a list belongs to whatever way the user
        // holds the phone; the archive's orientation only applies while it runs.
        runCatching { host.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED }
        runCatching { frameRate.clear() }
        GuestOffline.end()
        GuestService.stop(host)
        claim.release(this)
        endWorld()
    }

    /**
     * Ends the process together with the guest world it hosted.
     *
     * A guest leaves its JIT, its guest heap and its ARMv7 libraries mapped in
     * this process, ART will not map a library into a second class loader
     * ("already opened by ClassLoader ..., can't open in ClassLoader ..."), and
     * the native container has one world per process by construction. Keeping
     * the process alive would hand the next launch a dead world and a class
     * loader that cannot load a single library, which is exactly what happened
     * after the task was swiped away and the same archive was opened again. The
     * next launch therefore starts from a fresh process.
     */
    private fun endWorld() {
        if (claim.used) {
            kill()
        }
    }

    private fun kill() {
        flushPreferences()
        ArmbatLog.i(TAG, "guest world ends with the process")
        ArmbatLog.flush()
        android.os.Process.killProcess(android.os.Process.myPid())
    }

    /** Pre and Post steps the runtime did not have, each logged once. */
    private val missingCallbackSteps = HashSet<String>()

    /**
     * Activity's lifecycle methods are protected, and performCreate/performStart
     * do bookkeeping that assumes a real attach(). Calling the overrides directly
     * is enough for an old application and keeps the host's own lifecycle intact.
     *
     * The one part of perform* a current application cannot do without is the
     * Pre and Post lifecycle callbacks around each method: AndroidX moves a
     * ComponentActivity's Lifecycle on them alone (API 29 and newer), so
     * without them its ActivityResultRegistry never hands a result to its
     * callback and its lifecycle-bound observers never run. They are called
     * here, around the method, as perform* does. So is the platform fragment
     * manager's part of perform*, and onPostResume ([platformFragments]).
     */
    private fun lifecycle(activity: Activity, name: String, argument: Any? = null) {
        val takesBundle = name == "onCreate"
        val method = if (takesBundle) {
            Activity::class.java.getDeclaredMethod(name, android.os.Bundle::class.java)
        } else {
            Activity::class.java.getDeclaredMethod(name)
        }
        method.isAccessible = true
        val step = CALLBACK_STEPS[name]
        val state = argument as? android.os.Bundle
        step?.let { lifecycleCallbacks(activity, "dispatchActivityPre$it", state) }
        platformFragments(activity, name, before = true)
        if (takesBundle) {
            method.invoke(activity, argument)
        } else {
            method.invoke(activity)
        }
        platformFragments(activity, name, before = false)
        step?.let { lifecycleCallbacks(activity, "dispatchActivityPost$it", state) }
    }

    /** One Pre or Post callback step; a missing one is logged once and skipped. */
    private fun lifecycleCallbacks(activity: Activity, name: String, state: android.os.Bundle?) {
        if (GuestNatives.activityCallbacks(activity, name, state)) {
            return
        }
        if (missingCallbackSteps.add(name)) {
            ArmbatLog.w(TAG, "lifecycle: $name not found, its callbacks are skipped")
        }
    }

    /**
     * The focus of the window, as the platform reports it to the activity.
     *
     * The guest's window is the host's window, and the guest's decor is only a
     * view inside it, so nothing would ever call this on the archive. An archive
     * may depend on it completely: Unity's activity forwards it to its player,
     * which is where the engine is told to resume rendering.
     */
    private fun windowFocus(activity: Activity, hasFocus: Boolean) {
        try {
            val method = Activity::class.java.getDeclaredMethod(
                "onWindowFocusChanged",
                java.lang.Boolean.TYPE,
            )
            method.isAccessible = true
            method.invoke(activity, hasFocus)
            ArmbatLog.i(TAG, "window focus: $hasFocus delivered")
        } catch (error: Throwable) {
            ArmbatLog.i(TAG, "window focus: $hasFocus failed: ${error.cause ?: error}")
        }
    }

    /**
     * The density of a virtual screen.
     *
     * The guest lays its interface out in dp and the picture is scaled to the
     * panel afterwards, so the density belongs to the virtual screen, not to the
     * phone: 720p at xhdpi is the phone this era was written for, and the panel's
     * density on a 720p screen would draw every menu and dialog three times its
     * intended size. The bucket is the one nearest to that reference.
     */
    private fun virtualDensity(shortSide: Int): Int {
        val wanted = shortSide * 320 / 720
        return DENSITY_BUCKETS.minByOrNull { kotlin.math.abs(it - wanted) } ?: 320
    }

    /**
     * Whether the archive asked for a landscape window.
     *
     * The manifest's screenOrientation uses the same numbers as the platform's
     * requestedOrientation, so the container passes the value through unchanged;
     * this only answers the question the virtual screen has to know. An archive
     * that follows the device (unspecified, sensor, full sensor) gets the way
     * the phone is held: the display's rotation, not this activity's
     * configuration, which still describes the window the previous archive left
     * behind while the platform turns it back.
     */
    private fun wantsLandscape(screenOrientation: Int): Boolean =
        GuestOrientation.landscape(screenOrientation) ?: heldLandscape()

    /** Whether the phone itself is held sideways, whatever the window still says. */
    private fun heldLandscape(): Boolean = runCatching {
        when (host.display?.rotation) {
            Surface.ROTATION_90, Surface.ROTATION_270 -> true
            Surface.ROTATION_0, Surface.ROTATION_180 -> false
            else -> null
        }
    }.getOrNull()
        ?: (host.resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE)

    private fun createVirtualDisplay(width: Int, height: Int, densityDpi: Int): VirtualScreen {
        val manager = host.getSystemService(DisplayManager::class.java)
        val texture = SurfaceTexture(0)
        texture.setDefaultBufferSize(width, height)
        val surface = Surface(texture)
        // The one mode this screen reports has the rate asked for here, 60 when
        // none is: the guest's Display then says what its window asked the panel for.
        val rate = GuestFrameRate.chosen
        val display = if (rate != FrameRates.RATE && Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            manager.createVirtualDisplay(
                VirtualDisplayConfig.Builder("armbat-guest", width, height, densityDpi)
                    .setSurface(surface)
                    .setRequestedRefreshRate(rate)
                    .build(),
            )
        } else {
            manager.createVirtualDisplay("armbat-guest", width, height, densityDpi, surface, 0)
        } ?: throw IllegalStateException("the platform gave no virtual screen")
        ArmbatLog.i(TAG, "display: the guest reads ${display.display.refreshRate} Hz")
        return VirtualScreen(display, surface, texture)
    }

    /**
     * The permissions a guest may need before it starts.
     *
     * The archive's manifest is the declaration, and the container's own is
     * added to it: the guest asks the platform about its own package by the
     * container's name (the archive is not installed), so a permission only the
     * container declares would look like one of the guest's that it does not
     * hold.
     */
    fun declaredPermissions(apkPath: String): Set<String> {
        @Suppress("DEPRECATION")
        val archive = runCatching {
            host.packageManager.getPackageArchiveInfo(apkPath, PackageManager.GET_PERMISSIONS)
                ?.requestedPermissions
        }.getOrNull()
        @Suppress("DEPRECATION")
        val own = runCatching {
            host.packageManager.getPackageInfo(host.packageName, PackageManager.GET_PERMISSIONS)
                ?.requestedPermissions
        }.getOrNull()
        return buildSet {
            archive?.let { addAll(it) }
            own?.let { addAll(it) }
        }
    }

    /**
     * The archive's permissions that this package can actually be granted.
     *
     * The platform only grants a permission a package declares, and the archive
     * is not installed: the container's own manifest is what carries its
     * permissions. A request that mixes names the container declares with names
     * it does not comes back all-denied in one shot, because the framework
     * refuses the unknown ones before the dialog is drawn -- so an archive that
     * declares, say, camera access the container never asked for would have its
     * phone-state request silently refused as well, and the user would see a
     * dialog that closes by itself. Only the intersection is requested; the rest
     * stays denied, exactly as it would for a package that never declared it,
     * and the guest's own checks then see the platform's real answer.
     */
    fun requestablePermissions(apkPath: String): Set<String> {
        val archive = archivePermissions(host, apkPath)
        @Suppress("DEPRECATION")
        val carried = runCatching {
            host.packageManager.getPackageInfo(host.packageName, PackageManager.GET_PERMISSIONS)
                ?.requestedPermissions?.toSet().orEmpty()
        }.getOrDefault(emptySet())
        val requestable = (archive intersect carried) - satisfiedWithoutAsking()
        val notCarried = archive - carried
        if (notCarried.isNotEmpty()) {
            // The archive may rely on a permission the container does not
            // declare. The refusal is otherwise silent, so say it once.
            ArmbatLog.i(TAG, "permissions not declared by the container: $notCarried")
        }
        return requestable
    }

    /**
     * The permissions that cannot be granted any more but that the guest already
     * sees as held.
     *
     * A current platform refuses READ and WRITE_EXTERNAL_STORAGE by target SDK,
     * so asking for them opens a dialog that closes itself with "denied" and the
     * launch then shows an error for a permission the guest never lacked. The
     * guest is answered from all files access instead (see GuestContext), so the
     * request is only noise and is skipped while that access is held.
     */
    private fun satisfiedWithoutAsking(): Set<String> =
        if (GuestStorage.isAvailable()) STORAGE_FROM_ALL_FILES else emptySet()

    private fun launchableActivity(
        archive: android.content.pm.PackageInfo,
        apkPath: String,
    ): android.content.pm.ActivityInfo? {
        val activities = archive.activities ?: return null
        for (activity in activities) {
            ArmbatLog.i(TAG, "activity in manifest: ${activity.name}")
        }
        // The entry point an icon starts, not the first component the manifest
        // lists: an archive may declare a helper before it (a store sign-in
        // wrapper, a licence check), and that helper then asks the platform for
        // a service the guest does not have -- a dialog where the application
        // should be. PackageManager drops intent filters, so the manifest is
        // read from the archive itself.
        val entry = runCatching {
            ZipFile(apkPath).use { zip ->
                val manifest = zip.getEntry(ApkManifest.FILE)
                if (manifest == null) {
                    null
                } else {
                    zip.getInputStream(manifest).use { ApkManifest.launcherActivity(it.readBytes()) }
                }
            }
        }.getOrNull()
        return activities.firstOrNull { it.name == entry } ?: activities.firstOrNull()
    }

    /**
     * Activity.onCreate dispatches to the fragment manager, and the fragment
     * manager refuses to run until attachHost has been called: that happens in
     * Activity.attach, which is not used here.
     */
    private fun attachFragments(activity: Activity) {
        @Suppress("DEPRECATION")
        fragmentController(activity)?.attachHost(null)
    }

    private fun newWindow(context: Context): Window {
        runCatching {
            val type = Class.forName("com.android.internal.policy.PhoneWindow")
            val constructor = type.getDeclaredConstructor(Context::class.java)
            constructor.isAccessible = true
            return constructor.newInstance(context) as Window
        }
        val policy = Class.forName("com.android.internal.policy.PolicyManager")
        val method = policy.getDeclaredMethod("makeNewWindow", Context::class.java)
        method.isAccessible = true
        return method.invoke(null, context) as Window
    }

    internal companion object {
        const val TAG = "Armbat"

        // QueuedWork's one message, and how long its writes may take.
        private const val QUEUED_WORK_RUN = 1
        private const val PREFERENCES_WAIT_MS = 2_000L

        /** MotionEvent's own limit, MAX_POINTERS. */
        private const val MAX_FINGERS = 16

        /** How long a popup the archive opens behind the library may be seen. */
        private const val LATE_WINDOW_MS = 250L

        // ApplicationInfo.PRIVATE_FLAG_EXT_ENABLE_ON_BACK_INVOKED_CALLBACK
        private const val BACK_IS_A_CALLBACK = 1 shl 3

        /** The process builds one guest world, however many copies of the container's activity it has. */
        private val claim = GuestClaim<GuestLauncher>()

        /** One for the process, like the game. */
        private val swipedGame = SwipedGame(
            inRecents = { claim.holder?.let { it.ownTask?.let(it::taskIsThere) } ?: true },
            end = { claim.holder?.endSwiped() },
        )

        internal fun finishAffinity(activity: Activity) {
            val launcher = claim.holder ?: return
            launcher.host.runOnUiThread {
                val stack = launcher.session?.stack ?: return@runOnUiThread
                // A finish can drain the queue immediately and remove the entry under our feet.
                launcher.pending.hold {
                    GuestAffinity.finishThrough(stack, { it.activity === activity }, launcher::finish)
                }
            }
        }

        /** A game starts, runs or waits in this process, or left it used up. Any thread. */
        val gameOpen: Boolean get() = claim.taken

        /**
         * Writes what SharedPreferences.apply() still has in memory. The
         * platform holds an apply() back for 100 ms and writes it when an
         * activity stops; a process that is ended right after the archive's
         * onPause would lose what the archive saved there.
         */
        internal fun flushPreferences() {
            runCatching {
                val handler = Class.forName("android.app.QueuedWork").getDeclaredMethod("getHandler")
                    .apply { isAccessible = true }
                    .invoke(null) as android.os.Handler
                val written = java.util.concurrent.CountDownLatch(1)
                handler.sendEmptyMessage(QUEUED_WORK_RUN)
                handler.post { written.countDown() }
                if (!written.await(PREFERENCES_WAIT_MS, java.util.concurrent.TimeUnit.MILLISECONDS)) {
                    ArmbatLog.w(TAG, "preferences: not all written after $PREFERENCES_WAIT_MS ms")
                }
            }.onFailure { ArmbatLog.w(TAG, "preferences: not flushed: $it") }
        }

        /**
         * The archive's activity (class name) that an implicit activity
         * intent starts, or null when the intent is not the archive's.
         *
         * The platform has no record of the archive's intent filters, so an
         * archive that starts its own activity by action alone gets
         * ActivityNotFoundException: Viber starts its splash with
         * com.viber.voip.action.SPLASH and stops there. The intent is the
         * archive's when it names the archive's package (or the container's,
         * which a guest may read back as its own), or when it names no package,
         * its action is the app's own (not one of the platform's android.*
         * actions, which a share or a link sends to the phone's apps), and no
         * installed app answers it ([platformAnswers]). An activity start
         * matches only filters with CATEGORY_DEFAULT, as the platform's does.
         */
        internal fun implicitArchiveActivity(
            intent: Intent,
            archivePackage: String,
            containerPackage: String,
            filters: Map<String, List<android.content.IntentFilter>>,
            platformAnswers: () -> Boolean,
        ): String? {
            val target = intent.`package`
            if (target != null && target != archivePackage && target != containerPackage) {
                return null
            }
            val categories = (intent.categories ?: emptySet()) + Intent.CATEGORY_DEFAULT
            val match = filters.entries.firstOrNull { (_, list) ->
                list.any { it.match(intent.action, intent.type, intent.scheme, intent.data, categories, TAG) >= 0 }
            }?.key ?: return null
            if (target == null && (intent.action.orEmpty().startsWith("android.") || platformAnswers())) {
                return null
            }
            return match
        }

        const val NATIVE_ACTIVITY = "android.app.NativeActivity"
        const val DEV_ACTIVITY_EXTRA = "dev.armbat.activity"
        const val DEV_DATA_EXTRA = "dev.armbat.data"
        const val DEV_ACTION_EXTRA = "dev.armbat.action"
        const val DEV_TYPE_EXTRA = "dev.armbat.type"
        const val TELEPHONY_MANAGER = "android.telephony.TelephonyManager"

        // The prefix of the container's own classes, the only ones a guest
        // loader serves from the container (ContainerClasses).
        private val CONTAINER_PACKAGE = GuestLauncher::class.java.packageName + "."

        // The loader below the container's: the boot class path on a device.
        private fun platformOf(container: ClassLoader): ClassLoader =
            container.parent ?: ClassLoader.getSystemClassLoader().parent

        const val STUB_LIBRARY = "libguestsdk.so"
        const val GUEST_ABI = "armeabi-v7a"
        const val GUEST_ABI2 = "armeabi"

        // Frames between childTheme and Activity.onApplyThemeResource: the
        // container activity's getTheme, and room for a guest override that
        // calls super.
        private const val CHILD_THEME_DEPTH = 8

        /** Whether the platform's Activity.onApplyThemeResource is asking. */
        internal fun applyingChildTheme(): Boolean =
            Throwable().stackTrace.take(CHILD_THEME_DEPTH).any {
                it.className == "android.app.Activity" && it.methodName == "onApplyThemeResource"
            }

        // Set while childThemeOf reads an activity's own theme, which may
        // itself be initialised through the same path. Main thread only.
        private var answeringChild = false

        /**
         * The parent theme that turns the platform's child theming of [child]
         * into a top-level activity's: [child]'s own theme with the style
         * setTheme just recorded applied with force. The platform copies it
         * over the child's theme and then applies the same style without
         * force, which changes nothing. Null when it cannot be built.
         *
         * The platform's NoTitleBar is not applied again: it is a whole theme
         * (its parent is Theme), and on top it would put the oldest platform
         * look back over every android:* attribute the archive's style set.
         * The window's FEATURE_NO_TITLE keeps the bar off (see createHosted).
         */
        internal fun childThemeOf(child: Activity): Resources.Theme? {
            if (answeringChild) {
                return null
            }
            answeringChild = true
            try {
                val own = child.theme
                val answer = own.resources.newTheme()
                answer.setTo(own)
                val style = themeResource(child)
                if (style != 0) {
                    answer.applyStyle(style, true)
                }
                return answer
            } catch (error: RuntimeException) {
                ArmbatLog.w(TAG, "guest theme: ${child.javaClass.name} keeps the platform's child theme", error)
                return null
            } finally {
                answeringChild = false
            }
        }

        // The style setTheme just recorded (ContextThemeWrapper.mThemeResource):
        // onApplyThemeResource is handed it, the parent is not.
        private fun themeResource(activity: Activity): Int = runCatching {
            themeResourceField?.getInt(activity) ?: 0
        }.getOrDefault(0)

        private val themeResourceField: java.lang.reflect.Field? by lazy {
            runCatching {
                GuestReflection.getDeclaredField(android.view.ContextThemeWrapper::class.java, "mThemeResource")
                    .apply { isAccessible = true }
            }.onFailure { ArmbatLog.w(TAG, "guest theme: mThemeResource not readable", it) }.getOrNull()
        }

        /**
         * The platform's default theme for an application's target SDK, the
         * one Resources.selectDefaultTheme gives a context with no theme of
         * its own.
         */
        internal fun defaultTheme(targetSdk: Int): Int = when {
            targetSdk < android.os.Build.VERSION_CODES.HONEYCOMB -> android.R.style.Theme
            targetSdk < android.os.Build.VERSION_CODES.ICE_CREAM_SANDWICH -> android.R.style.Theme_Holo
            targetSdk < android.os.Build.VERSION_CODES.N -> android.R.style.Theme_DeviceDefault
            else -> android.R.style.Theme_DeviceDefault_Light_DarkActionBar
        }

        /**
         * The guest's ApplicationInfo.nativeLibraryDir: the host directory the
         * container extracts the archive's libraries to and the guest's linker
         * loads them from (the native side's app_lib_dir, `<codeCacheDir>/armbat/app-libs`).
         *
         * An application that dlopens from it has to land on the copies the
         * container already loaded, not on the 64-bit stand-ins the host class
         * loader needs. Both halves reach the same files through this path: the
         * guest's path mapper leaves the container's own data directory alone,
         * and Java code finds real files there. SoLoader (Facebook, Instagram)
         * stats `nativeLibraryDir/libfoo.so` from Java before it loads it. The
         * guest-only spelling `/armbat/app-libs` did not exist for Java, so
         * SoLoader extracted its own copies, resolved their dependencies
         * against /system/lib (absent on a 64-bit-only phone) and reported
         * "couldn't find DSO to load: libm.so" or a library of the archive.
         */
        fun guestLibraryDir(context: Context): String =
            File(context.codeCacheDir, "armbat/app-libs").absolutePath
        // The storage permissions of the Android 4 era, plus the media location
        // one that arrived with scoped storage, which all files access strictly
        // subsumes: the container itself runs from all files access and the
        // platform no longer grants any of these to any application, whatever
        // the user answers. The READ_MEDIA ones are what the platform's parser
        // splits READ_EXTERNAL_STORAGE into for an archive that targets below 33
        // (they reach the guest's requestedPermissions); a device grants them
        // with their parent. Left to the container's own runtime grants they
        // were denied, and Unity 5.3 (ketchapp Stack) then held its player until
        // a permission answer came; for an archive that targets 33 or more, all
        // files access reads its media anyway.
        val STORAGE_FROM_ALL_FILES = setOf(
            "android.permission.READ_EXTERNAL_STORAGE",
            "android.permission.WRITE_EXTERNAL_STORAGE",
            "android.permission.ACCESS_MEDIA_LOCATION",
            "android.permission.READ_MEDIA_AUDIO",
            "android.permission.READ_MEDIA_VIDEO",
            "android.permission.READ_MEDIA_IMAGES",
            "android.permission.READ_MEDIA_VISUAL_USER_SELECTED",
        )
        // The Settings screens that grant all files access, per app and the
        // list of all apps ([keepsAllFilesAccessInside]).
        val ALL_FILES_ACCESS_SCREENS = setOf(
            android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
            android.provider.Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION,
        )

        /**
         * Whether [intent] is a guest's start of the Settings screen that grants
         * "all files access", which the container answers itself; logged when
         * it is. Out of the container that screen opens for the container, not
         * for the guest (VLC 3.7.2 did on its first start): the user would be
         * asked to give the container a grant on the guest's behalf, and on a
         * debug build the yes moves the whole library from the private tree to
         * the shared one. The guest's storage view is the container's tree, and
         * its Environment.isExternalStorageManager already says whether it has
         * all of it (GuestEnvironment), so there is nothing for the user to
         * decide. Other Settings screens still leave.
         */
        internal fun keepsAllFilesAccessInside(intent: Intent): Boolean {
            if (intent.action !in ALL_FILES_ACCESS_SCREENS) {
                return false
            }
            ArmbatLog.i(
                TAG,
                "guest asks for all files access (${intent.action}): answered inside the container, " +
                    "isExternalStorageManager=${GuestEnvironment.isExternalStorageManager()}",
            )
            return true
        }
        // The densities the platform recognises. A virtual screen takes the one
        // nearest its reference, so a guest sees a real device's configuration.
        val DENSITY_BUCKETS = intArrayOf(120, 160, 240, 320, 480, 640)
        // How Activity and Fragment requestPermissions name their request, and
        // the platform's extras for its names and answers
        // (PackageManager.EXTRA_REQUEST_PERMISSIONS_*, hidden constants).
        const val PERMISSIONS_WHO_PREFIX = "@android:requestPermissions:"
        const val EXTRA_PERMISSION_NAMES = "android.content.pm.extra.REQUEST_PERMISSIONS_NAMES"
        const val EXTRA_PERMISSION_RESULTS = "android.content.pm.extra.REQUEST_PERMISSIONS_RESULTS"
        // The container activity's request codes for guest permission requests,
        // apart from any code of its own and inside the 16 bits AndroidX allows.
        const val FIRST_PERMISSION_CODE = 0x7a00
        const val LAST_PERMISSION_CODE = 0x7aff
        // The container activity's request codes for a guest activity's start
        // of another application for a result, in a range of their own.
        const val FIRST_EXTERNAL_CODE = 0x7b00
        const val LAST_EXTERNAL_CODE = 0x7eff
        // Where MainActivity's saved state keeps what a recreated process needs
        // to bring the requesting guest activity back (see saveExternalRequests).
        const val EXTERNAL_STATE_KEY = "dev.armbat.guest.external"

        // The lifecycle methods perform* surrounds with Pre and Post callback
        // steps, and the name part of those steps (dispatchActivityPreStarted).
        val CALLBACK_STEPS = mapOf(
            "onCreate" to "Created",
            "onStart" to "Started",
            "onResume" to "Resumed",
            "onPause" to "Paused",
            "onStop" to "Stopped",
            "onDestroy" to "Destroyed",
        )

        /**
         * Activity.mFragments: the platform fragment manager's controller, a
         * private field of the same name on every release with
         * android.app.FragmentController (API 23 and newer).
         */
        private val FRAGMENTS_FIELD: java.lang.reflect.Field? by lazy {
            runCatching {
                Activity::class.java.getDeclaredField("mFragments").apply { isAccessible = true }
            }.onFailure { ArmbatLog.w(TAG, "lifecycle: Activity.mFragments not found, platform fragments stay put: $it") }
                .getOrNull()
        }

        @Suppress("DEPRECATION")
        internal fun fragmentController(activity: Activity): android.app.FragmentController? =
            FRAGMENTS_FIELD?.get(activity) as? android.app.FragmentController

        /**
         * The platform fragment manager's part of Activity.perform*, around the
         * lifecycle method [name] the container calls directly ([before] the
         * call or after it). The overrides alone only create the manager
         * (Activity.onCreate dispatches CREATED); the rest of each move is in
         * perform*, so an android.app.Fragment of a guest stayed at CREATED and
         * an android.app.DialogFragment never made or showed its dialog. Clash
         * of Clans asks for its "Update is available!" box that way, and the
         * game sat on its splash with nothing on screen. The calls and their
         * order are perform*'s: activity-created after onCreate; pending
         * transactions and start around onStart; pending transactions and
         * resume around onResume; pause, stop and destroy before their method.
         *
         * AndroidX fragments have their own manager, and only onPostResume,
         * the last call of performResume, moves it to resumed. Without it no
         * such fragment ever had its onResume: Facebook's login splash keeps
         * its next step for that moment and stayed on its logo.
         */
        internal fun platformFragments(activity: Activity, name: String, before: Boolean) {
            fragmentController(activity)?.let { moveFragments(it, name, before) }
            if (name == "onResume" && !before) {
                ON_POST_RESUME.invoke(activity)
            }
        }

        private val ON_POST_RESUME: java.lang.reflect.Method by lazy {
            Activity::class.java.getDeclaredMethod("onPostResume").apply { isAccessible = true }
        }

        /**
         * What follows an activity's first onStart, in the order of the
         * platform's handleStartActivity: the saved state, when there is one,
         * goes back into the views, then onPostCreate. AppCompat finishes its
         * layout there, and a side menu sets up its button.
         */
        internal fun firstStart(activity: Activity, state: Bundle?) {
            fun call(name: String) {
                Activity::class.java.getDeclaredMethod(name, Bundle::class.java)
                    .apply { isAccessible = true }
                    .invoke(activity, state)
            }
            if (state != null) {
                runCatching { call("onRestoreInstanceState") }
                    .onFailure { ArmbatLog.w(TAG, "guest restore: onRestoreInstanceState failed", it) }
            }
            call("onPostCreate")
        }

        @Suppress("DEPRECATION")
        private fun moveFragments(fragments: android.app.FragmentController, name: String, before: Boolean) {
            when (name) {
                "onCreate" -> if (!before) fragments.dispatchActivityCreated()
                "onStart" -> if (before) {
                    fragments.noteStateNotSaved()
                    fragments.execPendingActions()
                } else {
                    fragments.dispatchStart()
                    fragments.reportLoaderStart()
                }
                "onResume" -> if (before) {
                    fragments.execPendingActions()
                } else {
                    fragments.dispatchResume()
                    fragments.execPendingActions()
                }
                "onPause" -> if (before) fragments.dispatchPause()
                "onStop" -> if (before) fragments.dispatchStop()
                "onDestroy" -> if (before) fragments.dispatchDestroy()
            }
        }

        /**
         * The storage permissions the platform stopped granting.
         *
         * An archive built for the Android 4 era checks READ and
         * WRITE_EXTERNAL_STORAGE before it starts its engine. Both are capped by
         * target SDK on a current release: the platform answers "denied" to
         * every application, whatever the user chose, and the archive stops at
         * its own permission screen. The container cannot run at all without
         * all files access, which is strictly more than those permissions ever
         * gave, so the guest is answered from that grant.
         *
         * The answer has to be the same in every form the archive can ask it
         * in, a permission request's answer included. The context returns
         * "denied" from the container's own uid for a
         * permission the container does not declare, so an archive that asks
         * `checkCallingOrSelfPermission` (Unity's player does, before it starts
         * its engine) is told "denied" for storage while `checkPermission`
         * says "granted", and it then walks a runtime-permission path that a
         * current platform no longer supports.
         */
        private fun grantedByAllFiles(permission: String): Boolean =
            GuestStorage.isAvailable() && permission in STORAGE_FROM_ALL_FILES

        // The guest runs on the 32-bit ARM CPU the JIT emulates, so the ABI
        // fields of Build name that CPU, as a 32-bit device's do, and not the
        // phone's arm64. Code picks per-ABI files by them: GeckoView reads its
        // preferences from "<Build.CPU_ABI>/greprefs.js" in its omni.ja and
        // finds no "arm64-v8a" one, so Gecko starts without preferences and
        // crashes. The process holds only this guest. SUPPORTED_64_BIT_ABIS is
        // left as it is: the host's own WebView loading goes by it. The guest's
        // Process.is64Bit and LD_LIBRARY_PATH say the same (GuestProcess): the
        // runtime builds the guest's /system/lib in `<codeCacheDir>/sysroot`.
        @Suppress("DEPRECATION")
        internal fun presentGuestAbi(context: Context) {
            GuestProcess.systemLibraries = File(context.codeCacheDir, "sysroot").absolutePath
            val abis = arrayOf(GUEST_ABI, GUEST_ABI2)
            for ((name, value) in listOf<Pair<String, Any>>(
                "CPU_ABI" to GUEST_ABI,
                "CPU_ABI2" to GUEST_ABI2,
                "SUPPORTED_ABIS" to abis,
                "SUPPORTED_32_BIT_ABIS" to abis.clone(),
            )) {
                try {
                    val field = Build::class.java.getField(name)
                    field.isAccessible = true
                    field.set(null, value)
                } catch (e: ReflectiveOperationException) {
                    ArmbatLog.w(TAG, "guest abi: Build.$name not set: $e")
                }
            }
            ArmbatLog.i(
                TAG,
                "guest abi: Build.CPU_ABI=${Build.CPU_ABI} SUPPORTED_ABIS=" +
                    Build.SUPPORTED_ABIS.joinToString(","),
            )
        }

        /**
         * Points the process's Application assets at the guest (see
         * [ApkResources.processAssets]), with the WebView package's APKs under
         * it so a WebView the guest creates still finds its own files.
         */
        internal fun installProcessAssets(apkPath: String) {
            val webView = runCatching { android.webkit.WebView.getCurrentWebViewPackage() }.getOrNull()
            val webViewPaths = ApkResources.webViewPaths()
            val assets = ApkResources.processAssets(apkPath, webViewPaths)
            ArmbatApp.guestAssets = assets
            ArmbatLog.i(
                TAG,
                if (assets != null) {
                    "process assets: guest archive + ${webViewPaths.size} WebView paths " +
                        "(${webView?.packageName ?: "no WebView"})"
                } else {
                    "process assets: guest archive could not be added; container assets stay"
                },
            )
        }

        /**
         * The jar of the platform's org.apache.http.legacy library for an
         * archive that targets below API 28, or null. A device adds that
         * library to such an application's class loader, ahead of its own dex,
         * whether or not its manifest asks for it; one that targets 28 or
         * later has to ask, and the container's own copy, after the archive's
         * dex, serves it. The container declares the library itself, so the
         * platform has listed its jar among [sharedLibraryFiles]. An unknown
         * target (0) changes nothing.
         */
        internal fun apacheHttpLegacy(sharedLibraryFiles: Array<String>?, targetSdk: Int): String? {
            if (targetSdk <= 0 || targetSdk >= Build.VERSION_CODES.P) {
                return null
            }
            return sharedLibraryFiles?.firstOrNull { File(it).name == HTTP_LEGACY_JAR }
                ?: "/system/framework/$HTTP_LEGACY_JAR".takeIf { File(it).isFile }
        }

        private const val HTTP_LEGACY_JAR = "org.apache.http.legacy.jar"

        /**
         * Whether a device refuses a writable dex file the archive loads at run
         * time: from API 34 on, by the application's target SDK. An unknown
         * target (0) keeps the rule, as for this application itself.
         */
        internal fun enforcesReadOnlyDex(targetSdk: Int): Boolean =
            targetSdk <= 0 || targetSdk >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE

        /**
         * Gives this process the archive's read-only dex rule
         * ([GuestNatives.setReadOnlyDexEnforced]). Facebook (target 29) merges
         * the writable dex zips it unpacks into its class loader.
         */
        internal fun applyReadOnlyDexRule(targetSdk: Int) {
            val enforced = enforcesReadOnlyDex(targetSdk)
            val applied = GuestNatives.setReadOnlyDexEnforced(enforced)
            ArmbatLog.i(TAG, "launch: read-only rule for loaded dex files ${if (enforced) "on" else "off"} (target $targetSdk)${if (applied) "" else ", not applied"}")
        }

        // How long a session with no activity left waits for the archive to
        // start another one ([lastFinished]).
        private const val LAST_ACTIVITY_GRACE_MS = 500L

        /**
         * The directory the guest's class loader resolves native library names
         * in.
         *
         * An archive that only ships armeabi-v7a has no arm64 file for
         * System.loadLibrary to find, and the runtime refuses to continue when
         * the name is missing. The container puts its empty stand-in there
         * under every name the archive uses; the code that name refers to runs
         * in the guest world instead.
         *
         * The directory lives in the container's own cache, never in the data
         * tree the guest reads: an archive that keeps its own copies of the
         * libraries under files/ would otherwise find 64-bit stand-ins in place
         * of the armv7 files it wrote, and the guest's loader cannot map those.
         *
         * A slot process of the same archive asks for the same directory while
         * the main process has its files loaded, so the directory is only
         * changed where it differs: a stand-in already in place stays, and only
         * names the archive does not use are removed.
         */
        internal fun nativeLibraries(context: Context, apkPath: String): String? {
            // Android picks one ABI directory per application: armeabi-v7a when
            // the archive has one, armeabi otherwise. An archive built before
            // the v7a ABI existed still runs here, and System.loadLibrary has to
            // find a stand-in for it like any other. A split install keeps its
            // libraries in the ABI config split, so every APK of the install is
            // read.
            val byAbi = LinkedHashMap<String, MutableList<String>>()
            val empty = HashSet<String>()
            for (path in ApkSplits.all(apkPath)) {
                ZipFile(path).use { zip ->
                    val entries = zip.entries()
                    while (entries.hasMoreElements()) {
                        val zipEntry = entries.nextElement()
                        val entry = zipEntry.name
                        val abi = when {
                            entry.startsWith("lib/armeabi-v7a/") -> "lib/armeabi-v7a/"
                            entry.startsWith("lib/armeabi/") -> "lib/armeabi/"
                            else -> continue
                        }
                        if (entry.endsWith(".so")) {
                            byAbi.getOrPut(abi) { mutableListOf() } += entry.substringAfterLast('/')
                            if (zipEntry.size == 0L) {
                                empty += abi + entry.substringAfterLast('/')
                            }
                        }
                    }
                }
            }
            val abi = if ("lib/armeabi-v7a/" in byAbi) "lib/armeabi-v7a/" else "lib/armeabi/"
            val names = byAbi[abi] ?: return null
            if (names.isEmpty()) {
                return null
            }
            // The same names tell a guest's System.load of the archive's own
            // library from a file the platform has to load. A 0-byte entry is a
            // placeholder, not a library: ScummVM ships an empty
            // lib/armeabi/libscummvm.so, copies the real one out of
            // mylib/armeabi/ and System.loads that copy, which must load.
            GuestLibraries.archive = names.filterTo(HashSet()) { abi + it !in empty }

            // The container's own APK stores native libraries uncompressed and
            // does not extract them to nativeLibraryDir, so the stand-in is read
            // out of the archive itself.
            val stub = ZipFile(context.applicationInfo.sourceDir).use { zip ->
                val entry = zip.getEntry("lib/arm64-v8a/${STUB_LIBRARY}") ?: return null
                zip.getInputStream(entry).use { it.readBytes() }
            }

            val directory = File(
                context.codeCacheDir,
                "native-stubs/${File(apkPath).nameWithoutExtension}",
            )
            directory.mkdirs()
            val wanted = names.toSet()
            directory.listFiles()?.filter { it.name !in wanted }?.forEach { it.deleteRecursively() }
            for (name in wanted) {
                val file = File(directory, name)
                if (file.isFile && file.length() == stub.size.toLong() && file.readBytes().contentEquals(stub)) {
                    continue
                }
                val temporary = File(directory, "$name.tmp-${android.os.Process.myPid()}")
                temporary.writeBytes(stub)
                if (!temporary.renameTo(file)) {
                    temporary.delete()
                    throw java.io.IOException("cannot replace ${file.absolutePath}")
                }
            }
            // Earlier builds wrote the same stand-ins under files/, where an
            // archive that keeps its own copy of the libraries finds them first.
            // Remove that directory only while it still holds nothing but the
            // stand-ins.
            val legacy = File(context.filesDir, "native/${File(apkPath).nameWithoutExtension}")
            val leftovers = legacy.listFiles()
            if (leftovers != null && leftovers.isNotEmpty() &&
                leftovers.all { it.isFile && it.length().toInt() == stub.size &&
                    it.readBytes().contentEquals(stub) }
            ) {
                legacy.deleteRecursively()
            }
            return directory.absolutePath
        }

        internal fun attachBaseContext(target: ContextWrapper, context: Context) {
            val method = ContextWrapper::class.java.getDeclaredMethod("attachBaseContext", Context::class.java)
            method.isAccessible = true
            method.invoke(target, context)
        }

        /**
         * The Application a guest process starts with, made from the manifest's
         * <application android:name> exactly as the platform makes it: in the
         * main process and in every slot process the archive's services use.
         * The archive's providers of [process] are installed between its
         * attachBaseContext and its onCreate, where the platform installs them.
         *
         * An archive that names none still gets one: that is what a device
         * installs, and it is the framework's own class attached to the
         * archive's base context. Falling back to the container's Application
         * instead handed the guest a context whose services are the
         * container's -- HockeyApp asks getApplication() for the phone service,
         * receives the platform's TelephonyManager, and the archive's cast to
         * the guest class of that name fails before its activity has started.
         */
        internal fun guestApplication(
            className: String?,
            loader: ClassLoader,
            context: Context,
            slot: ApplicationSlot,
            process: String,
        ): Application {
            // Before any of the archive's code runs: its Application's
            // attachBaseContext may already read its managed configuration.
            GuestRestrictions.context = context
            val application = if (className.isNullOrEmpty()) {
                Application()
            } else {
                runCatching {
                    val type = Class.forName(className, true, loader)
                    check(Application::class.java.isAssignableFrom(type)) {
                        "$className is not an Application"
                    }
                    val created = type.getDeclaredConstructor().newInstance() as Application
                    ArmbatLog.i(TAG, "application: $className")
                    created
                }.getOrElse {
                    ArmbatLog.w(TAG, "application $className: $it")
                    Application()
                }
            }
            // The platform's Application.attach sets the application context
            // before attachBaseContext, so code in attachBaseContext and onCreate
            // that asks its context for the application gets this instance.
            slot.application = application
            // What Application.attach does before onCreate: the base context is
            // where getPackageName, getResources and getContentResolver answer
            // from.
            attachBaseContext(application, context)
            allowFileUris(context.applicationInfo.targetSdkVersion)
            GuestProviders.install(application, loader, process)
            GuestReceivers.install(application, loader, process, context)
            GuestJobScheduler.attach(application, process)
            application.onCreate()
            return application
        }

        /**
         * Before Android 7 an app could hand another app a file:// URI; the
         * platform ends an app targeting 24 or newer that does, at
         * bind-application time, and leaves older ones alone. The container
         * targets the current SDK, so an archive built for 23 or lower would
         * die sharing a photo or opening a downloaded file the way it was
         * written to. The receiving app still needs to be able to read the
         * path, which the container's private storage does not allow; the
         * difference is a failed share instead of an ended app.
         */
        private fun allowFileUris(targetSdk: Int) {
            if (targetSdk >= android.os.Build.VERSION_CODES.N) {
                return
            }
            runCatching { android.os.StrictMode::class.java.getMethod("disableDeathOnFileUriExposure").invoke(null) }
                .onSuccess { ArmbatLog.i(TAG, "strictmode: file:// URIs allowed, the archive targets $targetSdk") }
                .onFailure { ArmbatLog.w(TAG, "strictmode: file:// URIs still end the app", it) }
        }

        internal fun activityThread(): Any? = runCatching {
            val type = Class.forName("android.app.ActivityThread")
            val method = type.getDeclaredMethod("currentActivityThread")
            method.isAccessible = true
            method.invoke(null)
        }.getOrNull()

        internal fun field(target: Any, name: String, value: Any?) {
            var type: Class<*>? = target.javaClass
            while (type != null) {
                try {
                    val field = type.getDeclaredField(name)
                    field.isAccessible = true
                    field.set(target, value)
                    return
                } catch (missing: NoSuchFieldException) {
                    type = type.superclass
                }
            }
            throw NoSuchFieldException("${target.javaClass.simpleName}.$name")
        }

        internal fun optional(target: Any, name: String, value: Any?) {
            runCatching { field(target, name, value) }
        }

        /**
         * The title attach() is given: the activity's label from the manifest.
         * On a phone it is never null, so a game may read it with no check.
         * Apportable's window is a View whose constructor calls
         * getTitle().toString(): with no title every such window failed, and
         * The Blockheads handed Play games a null view and got no touches.
         * The field is written, not setTitle(): that one calls the game's own
         * onTitleChanged, which a phone does only after onCreate.
         */
        internal fun giveTitle(activity: Activity, archive: ActivityInfo, resources: Resources) {
            runCatching { field(activity, "mTitle", activityLabel(archive, resources)) }
                .onFailure { ArmbatLog.w(TAG, "launch: activity title not set: $it") }
        }

        /** ActivityInfo.loadLabel for an archive: its strings come from [resources]. */
        internal fun activityLabel(archive: ActivityInfo, resources: Resources): CharSequence {
            val own = archive.nonLocalizedLabel ?: labelText(archive.labelRes, resources)
            val app = archive.applicationInfo
            return own
                ?: app?.nonLocalizedLabel
                ?: app?.let { labelText(it.labelRes, resources) }
                ?: archive.name
        }

        private fun labelText(id: Int, resources: Resources): CharSequence? =
            if (id == 0) null else runCatching { resources.getText(id) }.getOrNull()

        /** The permissions the archive's manifest asks for, split ones included. */
        internal fun archivePermissions(context: Context, apkPath: String): Set<String> = runCatching {
            @Suppress("DEPRECATION")
            context.packageManager.getPackageArchiveInfo(apkPath, PackageManager.GET_PERMISSIONS)
                ?.requestedPermissions?.toSet().orEmpty()
        }.getOrDefault(emptySet())
    }
}
