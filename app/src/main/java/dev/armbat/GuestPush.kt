// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.IOException
import java.lang.reflect.InvocationTargetException

/**
 * Where a guest's GoogleCloudMessaging.register lands ([GuestDex]).
 *
 * Google's push library comes inside the archive. Its register says it throws
 * IOException("SERVICE_NOT_AVAILABLE") when the push service cannot be
 * reached, and that is what a game catches. The 2015 to 2016 versions look up
 * the name of the installed Google services first and read it without a check,
 * so where none are installed they throw a NullPointerException instead, on a
 * thread of the game's that ends the process (Kendall & Kylie). A guest never
 * has Google services, so it gets the answer the library promises.
 */
object GuestPush {
    private const val TAG = "Armbat"

    @JvmStatic
    @Throws(IOException::class)
    fun register(messaging: Any, senders: Array<String>): String? = try {
        messaging.javaClass.getMethod("register", Array<String>::class.java).invoke(messaging, senders) as String?
    } catch (failed: InvocationTargetException) {
        val cause = failed.targetException
        if (cause !is NullPointerException) throw cause
        ArmbatLog.i(TAG, "push: no Google services here, register answers SERVICE_NOT_AVAILABLE")
        throw IOException("SERVICE_NOT_AVAILABLE", cause)
    }
}
