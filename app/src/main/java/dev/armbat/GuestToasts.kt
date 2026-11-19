// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.NotificationManager
import android.content.Context
import android.widget.Toast
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Proxy

/**
 * A guest's toast window carries this application's package name.
 *
 * A Toast with a view of its own is drawn in this process: the platform's
 * Toast keeps the package of the context it was made with (the archive's,
 * which GuestContext.getPackageName answers) and puts it on the toast window.
 * The window manager checks that name against the caller's uid, and the
 * archive's package is not ours: TikTok's first toast threw "Package
 * com.zhiliaoapp.musically not in UID 10411" on the main thread and ended
 * the process.
 *
 * Every toast passes Toast's notification service handle first (enqueueToast,
 * with the package name the platform accepted). That handle becomes a proxy
 * which gives the toast's presenter that same name before the platform asks
 * for the window; every call then goes on unchanged.
 */
internal object GuestToasts {
    private const val TAG = "Armbat"
    private const val TOAST_CALLBACK = "android.widget.Toast\$TN"
    // The presenter's package names: mPackageName goes back to the
    // notification service, mContextPackageName (Android 12+) on the window.
    private val PRESENTER_NAMES = listOf("mPackageName", "mContextPackageName")

    private var installed = false

    @Synchronized
    fun install(context: Context) {
        if (installed) {
            return
        }
        runCatching {
            // NotificationManager.getService() fills NotificationManager.sService.
            context.getSystemService(NotificationManager::class.java).areNotificationsEnabled()
            val platform = GuestReflection.getDeclaredField(NotificationManager::class.java, "sService")
                .apply { isAccessible = true }
                .get(null) ?: error("no notification service yet")
            val type = Class.forName("android.app.INotificationManager")
            val proxy = Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, method, args ->
                if (method.name == "enqueueToast" && args != null) {
                    val accepted = args.firstOrNull() as? String
                    args.firstOrNull { it?.javaClass?.name == TOAST_CALLBACK }?.let { own(it, accepted) }
                }
                try {
                    method.invoke(platform, *(args ?: emptyArray()))
                } catch (error: InvocationTargetException) {
                    throw error.targetException
                }
            }
            GuestReflection.getDeclaredField(Toast::class.java, "sService")
                .apply { isAccessible = true }
                .set(null, proxy)
        }.onSuccess {
            installed = true
        }.onFailure {
            ArmbatLog.w(TAG, "toast: a guest toast window keeps the archive's package name: $it")
        }
    }

    private fun own(callback: Any, accepted: String?) {
        if (accepted == null) {
            return
        }
        runCatching {
            rename(callback, "mPackageName", accepted)
            val presenter = GuestReflection.getDeclaredField(callback.javaClass, "mPresenter")
                .apply { isAccessible = true }
                .get(callback) ?: return
            for (name in PRESENTER_NAMES) {
                rename(presenter, name, accepted)
            }
            // Older presenters fill the window's package once, when made.
            val params = runCatching { GuestReflection.getDeclaredField(presenter.javaClass, "mParams") }.getOrNull()
                ?.apply { isAccessible = true }
                ?.get(presenter) as? android.view.WindowManager.LayoutParams
            if (params != null && params.packageName != null && params.packageName != accepted) {
                params.packageName = accepted
            }
        }.onFailure { ArmbatLog.w(TAG, "toast: the presenter keeps the archive's package name: $it") }
    }

    private fun rename(owner: Any, name: String, accepted: String) {
        val field = runCatching { GuestReflection.getDeclaredField(owner.javaClass, name) }.getOrNull() ?: return
        field.isAccessible = true
        val was = field.get(owner) as? String ?: return
        if (was != accepted) {
            field.set(owner, accepted)
            ArmbatLog.i(TAG, "toast: ${owner.javaClass.simpleName}.$name $was -> $accepted")
        }
    }
}
