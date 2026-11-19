// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.util.Log

/**
 * A guest's `Log.isLoggable`, for debugging a guest SDK's own quiet lines.
 *
 * SDKs such as Play Core write their useful lines at debug level behind
 * `Log.isLoggable(tag, DEBUG)`, which on the platform reads the system property
 * `log.tag.<tag>`. A guest cannot set that property, and setting it on the
 * device changes every app. The switch file `debug.armbat.javalog` in the log
 * directory instead names the tags, comma separated (`PlayCore,Unity`); a
 * call for one of them answers true at every level.
 *
 * [GuestDex] redirects the calls here only while the switch exists when the
 * dex is prepared, and the switch is part of the dex cache key, so without it
 * no class is rewritten.
 */
object GuestLog {

    const val SWITCH = "debug.armbat.javalog"

    /** The tags the switch names; empty when it is off. */
    val tags: Set<String> by lazy {
        ArmbatLog.switch(SWITCH)?.split(',')?.map { it.trim() }?.filter { it.isNotEmpty() }?.toSet()
            ?: emptySet()
    }

    @JvmStatic
    fun isLoggable(tag: String?, level: Int): Boolean =
        tag in tags || Log.isLoggable(tag, level)
}
