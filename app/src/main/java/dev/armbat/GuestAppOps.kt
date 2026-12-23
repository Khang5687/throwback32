// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.AppOpsManager
import java.lang.reflect.Field
import java.lang.reflect.InvocationHandler
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
import java.lang.reflect.Proxy

/**
 * The app-op service, as the archive sees it.
 *
 * An archive asks about itself by its own package name and the process's uid.
 * The platform looks that pair up in its package list, where the archive is
 * not: checkOp and noteOp throw or log a SecurityException ("Specified package
 * com.google.android.youtube under uid 10411 but it is not"), and
 * noteProxyOpNoThrow, which the support library's PermissionChecker calls for
 * every permission check, answers MODE_ERRORED. PermissionChecker then says
 * "denied by app op" for a permission checkPermission has just granted: ES
 * File Explorer asks for storage on every start and never gets past it.
 *
 * So the archive's name is given to the service as the container's, which is
 * the package this uid has. One answer still differs: the container holds
 * storage through all files access, not through READ and
 * WRITE_EXTERNAL_STORAGE, so their ops are not allowed for it. For those two
 * the answer follows the archive's own checkPermission ([granted]). Every
 * other op is the platform's answer for the container.
 */
internal class GuestAppOps private constructor(
    private val guestPackage: String,
    private val platform: Any,
    private val granted: (String) -> Boolean,
) : InvocationHandler {
    override fun invoke(proxy: Any, method: Method, args: Array<Any?>?): Any? {
        when (method.name) {
            "equals" -> return proxy === args?.getOrNull(0)
            "hashCode" -> return System.identityHashCode(proxy)
            "toString" -> return "GuestAppOps($guestPackage)"
        }
        var own = false
        // The array is this call's own: the proxy makes one per call.
        args?.forEachIndexed { index, value ->
            if (value == guestPackage) {
                args[index] = BuildConfig.APPLICATION_ID
                own = true
            } else if (value != null && rename(value)) {
                own = true
            }
        }
        val answer = try {
            method.invoke(platform, *(args ?: emptyArray()))
        } catch (failed: InvocationTargetException) {
            throw failed.targetException
        }
        return if (own && args != null) agreed(method.name, args, answer) else answer
    }

    /** Puts the container's name into an attribution chain that names the archive. */
    private fun rename(value: Any): Boolean {
        val state = when (value.javaClass.name) {
            SOURCE -> field(value.javaClass, "mAttributionSourceState")?.get(value) ?: return false
            SOURCE_STATE -> value
            else -> return false
        }
        val name = field(state.javaClass, "packageName") ?: return false
        var renamed = false
        if (name.get(state) == guestPackage) {
            name.set(state, BuildConfig.APPLICATION_ID)
            renamed = true
        }
        (field(state.javaClass, "next")?.get(state) as? Array<*>)?.forEach {
            if (it != null && rename(it)) {
                renamed = true
            }
        }
        return renamed
    }

    /** [answer], or "allowed" for a storage op whose permission the archive holds. */
    private fun agreed(name: String, args: Array<Any?>, answer: Any?): Any? {
        if (!name.contains("Operation")) {
            return answer
        }
        // check, note and start forms alike: the op is the first int.
        val permission = STORAGE_OPS[args.firstOrNull { it is Int }] ?: return answer
        if (answer is Int) {
            return if (answer != AppOpsManager.MODE_ALLOWED && granted(permission)) AppOpsManager.MODE_ALLOWED else answer
        }
        if (answer != null && answer.javaClass.name == NOTED) {
            val mode = field(answer.javaClass, "mOpMode") ?: return answer
            if (mode.getInt(answer) != AppOpsManager.MODE_ALLOWED && granted(permission)) {
                mode.setInt(answer, AppOpsManager.MODE_ALLOWED)
            }
        }
        return answer
    }

    companion object {
        private const val TAG = "Armbat"
        private const val SOURCE = "android.content.AttributionSource"
        private const val SOURCE_STATE = "android.content.AttributionSourceState"
        private const val NOTED = "android.app.SyncNotedAppOp"

        // The AppOpsManager.OP_ numbers of GuestLauncher.STORAGE_FROM_ALL_FILES
        // (hidden constants, the same on every release that has them).
        private val STORAGE_OPS = mapOf<Any?, String>(
            59 to android.Manifest.permission.READ_EXTERNAL_STORAGE,
            60 to android.Manifest.permission.WRITE_EXTERNAL_STORAGE,
            81 to android.Manifest.permission.READ_MEDIA_AUDIO,
            83 to android.Manifest.permission.READ_MEDIA_VIDEO,
            85 to android.Manifest.permission.READ_MEDIA_IMAGES,
            90 to android.Manifest.permission.ACCESS_MEDIA_LOCATION,
            123 to android.Manifest.permission.READ_MEDIA_VISUAL_USER_SELECTED,
        )

        private val fields = java.util.concurrent.ConcurrentHashMap<String, Field>()

        private fun field(type: Class<*>, name: String): Field? {
            val key = "${type.name}.$name"
            fields[key]?.let { return it }
            return runCatching { GuestReflection.getDeclaredField(type, name).apply { isAccessible = true } }
                .onSuccess { fields[key] = it }
                .onFailure { ArmbatLog.w(TAG, "app ops: no $key on this platform: $it") }
                .getOrNull()
        }

        /**
         * [manager] with its service answering [guestPackage] as above. The
         * manager is the one the platform caches for the container's context,
         * so its service is wrapped in place, once; so is the class's own
         * handle, which the cached form of checkOp goes through. The
         * container asks by its own name, so its calls are unchanged.
         */
        fun install(
            manager: AppOpsManager,
            guestPackage: String,
            granted: (String) -> Boolean,
        ): AppOpsManager {
            val own = field(AppOpsManager::class.java, "mService") ?: return manager
            val service = own.get(manager) ?: return manager
            if (answers(service, guestPackage)) {
                return manager
            }
            runCatching {
                val wrapped = wrap(own.type, service, guestPackage, granted)
                own.set(manager, wrapped)
                field(AppOpsManager::class.java, "sService")?.set(null, wrapped)
            }.onFailure {
                ArmbatLog.w(TAG, "app ops: the archive's name reaches the platform's service: $it")
            }
            return manager
        }

        /** A [type] proxy over [service] that answers for [guestPackage]. */
        internal fun wrap(
            type: Class<*>,
            service: Any,
            guestPackage: String,
            granted: (String) -> Boolean,
        ): Any = Proxy.newProxyInstance(type.classLoader, arrayOf(type), GuestAppOps(guestPackage, service, granted))

        private fun answers(service: Any, guestPackage: String): Boolean =
            Proxy.isProxyClass(service.javaClass) &&
                (Proxy.getInvocationHandler(service) as? GuestAppOps)?.guestPackage == guestPackage
    }
}
