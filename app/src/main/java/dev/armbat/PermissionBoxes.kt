// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context

/**
 * How often the player was asked for each permission of a game before its
 * start. Android counts a box that was closed with Back as no answer and shows
 * it again each time, so the container counts for itself: after [TIMES] the
 * game starts without it. What the game asks for while it runs does not pass
 * here.
 */
internal object PermissionBoxes {
    const val TIMES = 2
    private const val PREFS = "armbat.permission_boxes"

    /** Those of [missing] the player may still be asked for. */
    fun left(context: Context, packageName: String, missing: List<String>): List<String> {
        val asked = prefs(context)
        return missing.filter { asked.getInt("$packageName/$it", 0) < TIMES }
    }

    /** A box for [names] is about to open. */
    fun opened(context: Context, packageName: String, names: List<String>) {
        val asked = prefs(context)
        val edit = asked.edit()
        for (name in names) {
            val key = "$packageName/$name"
            edit.putInt(key, asked.getInt(key, 0) + 1)
        }
        edit.apply()
    }

    /** The game is new in the library. */
    fun forget(context: Context, packageName: String) {
        val asked = prefs(context)
        val edit = asked.edit()
        asked.all.keys.filter { it.startsWith("$packageName/") }.forEach(edit::remove)
        edit.apply()
    }

    private fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
}
