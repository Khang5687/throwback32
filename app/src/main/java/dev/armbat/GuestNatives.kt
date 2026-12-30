// Modified for Throwback32: windowSurfaces() counts the EGL window surfaces the guest made; loadArchive takes the split APKs of a split install; dispatchActivityResult() hands a guest activity a result through the platform's hidden dispatch, with a null who for the activity itself; setWindowFlags() and setWindowFormat() serve ANativeActivity_setWindowFlags and ANativeActivity_setWindowFormat; activityCallbacks() runs the platform's Pre/Post lifecycle-callback dispatch; loadGuestFile() loads an ARMv7 library file by path; trustedDeclaredField() looks up a platform field the non-SDK policy hides from this application (GuestReflection); setReadOnlyDexEnforced() applies the platform's read-only rule for dynamically loaded dex files by the archive's target SDK.
// Also: create() takes the native activity's saved state and saveState() answers the next one; keyRefused() brings back a key the archive's native loop left alone.
// Also: prepareLibrary() unpacks a library before the first start.
// Also: threadWindows() finds the platform's list of windows.
// Also: windowFocus(), windowResized() and contentRect() tell a native game of its window's focus, size and free part.
// Also: libraryLoaded() and loadGuestFile() take the class loader the library is loaded for; libraryLoaded() takes a path too.
// Also: framesShown() counts the frames the guest showed.
package dev.armbat

import android.app.Activity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface

/**
 * The container's native world: the JIT, the guest heap and the archive's ARMv7
 * libraries.
 *
 * The Java part of a guest keeps running on the framework, but everything the
 * archive compiled for armeabi-v7a runs here. Both sides meet at the JNI bridge,
 * which is why the entry points live in one object.
 */
internal object GuestNatives {
    init {
        System.loadLibrary("armbat_jni")
    }

    /**
     * Unpacks the ARMv7 libraries of the archive and returns the loader's report.
     * Called before the guest's classes are instantiated: their static
     * initializers load the libraries ([libraryLoaded]). The target SDK the archive
     * was built for goes with it: bionic's linker keeps its legacy behaviour
     * (text relocations, DT_NEEDED repair) for applications targeting API 22 or
     * older, and nothing else tells it which application it is loading for.
     *
     * dataRoot and obbRoot are the guest's folders on the shared storage, the
     * stand-ins for /data/data/<package> and /sdcard/Android/obb/<package>;
     * packageName is the name the archive was built with, and sharedRoot is the
     * folder the guest's own /sdcard names.
     * splitPaths are the other APKs of a split install (see ApkSplits).
     */
    external fun loadArchive(
        apkPath: String,
        splitPaths: Array<String>,
        cacheDir: String,
        targetSdk: Int,
        dataRoot: String,
        obbRoot: String,
        packageName: String,
        sharedRoot: String,
    ): String

    /**
     * Unpacks ARMv7 library [index] of the archive into [folder] unless it is
     * there, for the [loadArchive] to come, which takes from
     * `armbat/app-libs-ahead/<package>` in its cache folder. 1 when it is there
     * now, 0 when the archive has no more than [index], -1 when it failed. Needs
     * no guest world and makes none.
     */
    external fun prepareLibrary(apkPath: String, splitPaths: Array<String>, folder: String, index: Int): Int

    /**
     * Binds the archive's Java_* entry points in its ARMv7 libraries to the
     * classes of its Java part. The class loader that defines those classes is
     * the only one that can resolve their names, so it is passed along.
     */
    external fun registerNatives(loader: ClassLoader): String

    /**
     * Opens the archive's library its Java side is loading through
     * System.loadLibrary and runs its JNI_OnLoad, the point where the platform
     * does: the entry reads Java state the caller has set up by then (Unity's proxy asks
     * UnityPlayer.currentActivity for the archive's path).
     *
     * Answers the version the archive returned, or -1 when no entry
     * ran. Throws [UnsatisfiedLinkError] when the entry refuses, the
     * way a failed load fails on the platform.
     *
     * [name] is as for System.loadLibrary, or the path System.load was given.
     * A path to an ARMv7 file with other content than the archive's copy is
     * the one opened.
     *
     * [loader] is the class loader the library is loaded for
     * ([GuestLibraries.requester]): the entry finds its classes there first.
     */
    external fun libraryLoaded(name: String, loader: ClassLoader?): Int

    /**
     * Loads an ARMv7 library file the archive's Java side System.loads by
     * path, outside the archive's lib/ folder (Facebook's SoLoader unpacks a
     * superpack to its own folder): the guest's linker opens it, its Java_*
     * entry points are bound to the archive's classes and its JNI_OnLoad runs
     * on this thread. A file loaded before is not loaded again.
     *
     * Answers null when the file is loaded, else the reason it is not.
     * [loader] is as for [libraryLoaded].
     */
    external fun loadGuestFile(path: String, loader: ClassLoader?): String?

    /**
     * Starts the archive's native activity. Mirrors what android.app.NativeActivity
     * does once it has loaded the library: the archive's ANativeActivity_onCreate
     * runs with the container's activity as its Java side. [savedState] is what
     * [saveState] answered for the activity Android made before this one.
     */
    external fun create(savedState: ByteArray?)

    /** The archive's onSaveInstanceState; null when it saves nothing. */
    external fun saveState(): ByteArray?

    /** The surface exists: the archive's ANativeActivity gets its window. */
    external fun windowCreated(surface: Surface?)

    /** The surface has a new size; the archive gets onNativeWindowResized. */
    external fun windowResized()

    /** The part of the archive's window that the soft keyboard leaves free; the archive gets onContentRectChanged. */
    external fun contentRect(left: Int, top: Int, right: Int, bottom: Int)

    /** The archive's window has the focus, or a dialog or popup over it took it. */
    external fun windowFocus(focused: Boolean)

    /** The surface is gone; the archive gets onNativeWindowDestroyed. */
    external fun windowDestroyed()

    /**
     * The window is active: the archive gets onInputQueueCreated, the way the
     * platform hands a native activity the queue it reads its touches from.
     * Delivered once, whatever view the archive installs.
     */
    external fun inputQueue()

    /**
     * How many EGL window surfaces the guest has created so far. [GuestSurfaces]
     * reads it to tell whether an engine took the window it was handed.
     */
    external fun windowSurfaces(): Int

    /** How many frames the guest has shown so far, however it draws them ([SlowGame]); it wraps. */
    external fun framesShown(): Int

    /**
     * The frames a second the guest is to see and show, on any panel
     * (runtime/include/armbat/frame_pacing.h). 60 until this is called.
     */
    external fun setFrameRate(rate: Float)

    /**
     * One touch in the archive's own window pixels. A native activity reads
     * input through AInputQueue, not through the view it drew on, so the event
     * is queued there for the archive's own loop to pick up.
     *
     * Answers true when the archive is reading that queue: from then on the
     * touch belongs to it, exactly as on a device, and the Java view tree must
     * not also receive it.
     *
     * A gamepad's stick, hat or trigger goes the same way. The answer is false
     * too when the archive's loop finished the last one as not handled.
     */
    external fun touch(event: MotionEvent): Boolean

    /**
     * One key in the archive's own window. A native activity reads its keys
     * through AInputQueue, never through the Java activity: the platform's
     * NativeActivity takes its window's input queue, so the view tree and the
     * activity's own dispatchKeyEvent never see a key that the archive's
     * native loop is waiting for.
     *
     * Answers true when the archive is reading that queue, exactly as [touch]
     * does. An archive without a native input loop is an ordinary Java window,
     * and the caller dispatches the key to the activity itself. A queued key
     * the archive then leaves alone comes back through [onKeyRefused].
     */
    external fun key(event: KeyEvent): Boolean

    /**
     * Gets a key given to [key] that the archive's loop finished as not
     * handled. On a device such a key goes on to the activity, which is how
     * Back closes a game that has no use for it. Called on the guest's thread.
     */
    @Volatile
    var onKeyRefused: ((KeyEvent) -> Unit)? = null

    /** AInputQueue_finishEvent with handled = 0, called from native code. */
    @JvmStatic
    fun keyRefused(event: KeyEvent) {
        onKeyRefused?.invoke(event)
    }

    /**
     * The archive's own activity object, handed over before onCreate so the
     * native side reaches it through ANativeActivity.clazz, the way the
     * platform does it.
     */
    external fun activity(activity: Any)

    /**
     * ANativeActivity_setWindowFlags, called from the guest's thread: what
     * android.app.NativeActivity does with it, Window.setFlags(flags, mask) on
     * the UI thread. A non-activity object is ignored.
     */
    @JvmStatic
    fun setWindowFlags(activity: Any, flags: Int, mask: Int) {
        val target = activity as? Activity ?: return
        target.runOnUiThread { target.window?.setFlags(flags, mask) }
    }

    /**
     * ANativeActivity_setWindowFormat, called from the guest's thread: what
     * android.app.NativeActivity does with it, Window.setFormat(format) on the
     * UI thread. A non-activity object is ignored.
     */
    @JvmStatic
    fun setWindowFormat(activity: Any, format: Int) {
        val target = activity as? Activity ?: return
        target.runOnUiThread { target.window?.setFormat(format) }
    }

    /** Forwards one android.app.Activity lifecycle step to the archive. */
    external fun lifecycle(event: Int)

    /**
     * Sets the guest Activity's mUiThread, which Activity.attach() normally does.
     * The platform denies this application's classes the reflection that field
     * needs, so native code writes it from a thread without Java frames there.
     */
    external fun setActivityUiThread(activity: Activity, thread: Thread): Boolean

    /**
     * Sets the guest Activity's mParent to the container's activity, the same
     * way and for the same reason as [setActivityUiThread]. The platform hands
     * a child's finish() and startActivityForResult() to its parent, which is
     * how the container keeps both inside the guest.
     */
    external fun setActivityParent(activity: Activity, parent: Activity): Boolean

    /**
     * The field [name] of a platform class, looked up from a thread without
     * Java frames, the way [setActivityUiThread] writes its field: the non-SDK
     * policy that hides it from this application's classes trusts that
     * thread. Null when the class has no such field. [GuestReflection] asks.
     */
    external fun trustedDeclaredField(type: Class<*>, name: String): java.lang.reflect.Field?

    /**
     * A [ThreadWindows] ([type]) of this process's windows, which logs to [log].
     * The platform's list of them is looked up the same way. Throws when this
     * Android has no such list.
     */
    external fun threadWindows(type: Class<ThreadWindows>, log: java.util.function.Consumer<String>): ThreadWindows

    /**
     * Whether ART refuses a writable dex file loaded at run time, as it does
     * for an application that targets API 34 or later
     * ([GuestLauncher.enforcesReadOnlyDex]). False when the platform's
     * override could not be set or cleared.
     */
    external fun setReadOnlyDexEnforced(enforced: Boolean): Boolean

    /**
     * Whether the archive's native code has no network: names are not found and
     * addresses outside this phone are unreachable ([GuestOffline]).
     */
    external fun setNetworkOff(off: Boolean)

    /** Saves the translations that are not in their file yet, before a kill. */
    external fun finishTranslations()

    /**
     * The guest calls exit([status]). The process then ends right after the
     * shutdown hooks: translations saved, log written, and no library's exit
     * code run under the guest's threads.
     */
    external fun exiting(status: Int)

    /**
     * Calls the guest Activity's dispatchActivityResult(who, requestCode,
     * resultCode, data, reason): a null [who] is the activity's own
     * onActivityResult (where AndroidX's ActivityResultRegistry listens), a
     * fragment's or a permission request's `who` is that fragment's answer. The
     * platform hides the method from this application's classes, reflection
     * included; native code looks it up the way [setActivityUiThread] writes
     * its field and calls it on this thread. False when the method cannot be
     * found.
     */
    external fun dispatchActivityResult(
        activity: Activity,
        who: String?,
        requestCode: Int,
        resultCode: Int,
        data: android.content.Intent?,
        reason: String,
    ): Boolean

    /**
     * Calls one of Activity's private Pre and Post lifecycle-callback steps,
     * named by [name] (`dispatchActivityPostStarted`, ...), with [state] for
     * the Created and SaveInstanceState ones. The platform runs these around
     * each lifecycle method in its perform steps, which the container does not
     * call (see GuestLauncher.lifecycle), and AndroidX moves an activity's
     * Lifecycle on them alone: without them a ComponentActivity never reaches
     * STARTED, and neither its ActivityResultRegistry callbacks nor its
     * lifecycle-bound observers ever run. Looked up the way
     * [dispatchActivityResult] is. False when the step cannot be found.
     */
    external fun activityCallbacks(activity: Activity, name: String, state: android.os.Bundle?): Boolean
}
