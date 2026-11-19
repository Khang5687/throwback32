// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.appwidget.AppWidgetManager
import android.content.ComponentName
import java.lang.reflect.InvocationHandler
import java.lang.reflect.InvocationTargetException
import java.lang.reflect.Method
import java.lang.reflect.Proxy

/**
 * The widget service, as the archive sees it.
 *
 * An archive is not installed, so its widget providers are not the platform's.
 * Every call that names one of them, a ComponentName in the archive's package,
 * reaches a service that checks the name's package against the caller's uid
 * and throws a SecurityException ("Package ... does not belong to"): VLC asks
 * getAppWidgetIds for its own providers in MainActivity.onCreate and never
 * gets a screen. Those calls are answered here as a device answers an app none
 * of whose widgets are placed: no ids, no preview, nothing pinned, updates
 * dropped. Every other call goes to the platform's service unchanged; a query
 * by package name alone (getInstalledProvidersForPackage) is not checked
 * there and already answers an empty list.
 */
internal class GuestAppWidgets private constructor(
    private val guestPackage: String,
    private val platform: Any,
) : InvocationHandler {
    override fun invoke(proxy: Any, method: Method, args: Array<out Any?>?): Any? {
        when (method.name) {
            "equals" -> return proxy === args?.getOrNull(0)
            "hashCode" -> return System.identityHashCode(proxy)
            "toString" -> return "GuestAppWidgets($guestPackage)"
        }
        if (args?.any { it is ComponentName && it.packageName == guestPackage } == true) {
            return none(method.returnType)
        }
        return try {
            method.invoke(platform, *(args ?: emptyArray()))
        } catch (failed: InvocationTargetException) {
            throw failed.targetException
        }
    }

    companion object {
        private const val TAG = "Armbat"

        /**
         * [manager] with its service answering the archive's providers as
         * above, or [manager] unchanged when its service cannot be reached.
         * The manager is the one the platform caches for the container's
         * context, so the service is wrapped in place and only once per
         * package; the container never names the archive's providers, so its
         * own calls are unchanged.
         */
        fun install(manager: AppWidgetManager, guestPackage: String): AppWidgetManager {
            runCatching {
                val field = GuestReflection.getDeclaredField(AppWidgetManager::class.java, "mService")
                field.isAccessible = true
                val service = field.get(manager) ?: return manager
                if (answers(service, guestPackage)) {
                    return manager
                }
                field.set(manager, wrap(field.type, service, guestPackage))
            }.onFailure {
                ArmbatLog.w(TAG, "widgets: the archive's providers reach the platform's service: $it")
            }
            return manager
        }

        /** A [type] proxy over [service] that answers [guestPackage]'s providers. */
        internal fun wrap(type: Class<*>, service: Any, guestPackage: String): Any =
            Proxy.newProxyInstance(type.classLoader, arrayOf(type), GuestAppWidgets(guestPackage, service))

        private fun answers(service: Any, guestPackage: String): Boolean =
            Proxy.isProxyClass(service.javaClass) &&
                (Proxy.getInvocationHandler(service) as? GuestAppWidgets)?.guestPackage == guestPackage

        private fun none(type: Class<*>): Any? = when (type) {
            IntArray::class.java -> IntArray(0)
            java.lang.Boolean.TYPE -> false
            java.lang.Integer.TYPE -> 0
            java.lang.Long.TYPE -> 0L
            else -> null
        }
    }
}
