// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.ActivityManager
import android.content.Context
import android.content.Intent
import android.os.Process
import java.io.File

/**
 * A game's saved translations: the blocks the runtime keeps for the game's
 * next start (SaveTranslations in runtime/src/cpu/a32_machine.cpp). One file
 * per game and Jit settings, `<codeCacheDir>/translations/<package>-f1l1n0c0.tb32code`,
 * each up to 256 MB; the runtime drops the least recently played games' files
 * to keep the folder under 1 GB. Package names cannot hold a '-', so
 * "<package>-" never matches another game's files.
 *
 * These are the container's files; under the root module each game keeps its
 * own in its own code cache, which this app does not touch.
 */
object SavedTranslations {
    private const val SUFFIX = ".tb32code"

    fun directory(context: Context): File = File(context.codeCacheDir, "translations")

    /** [game]'s files in [directory]; none when the folder is missing. */
    fun files(directory: File, game: String): List<File> =
        directory.listFiles { file -> file.isFile && file.name.startsWith("$game-") && file.name.endsWith(SUFFIX) }
            ?.toList()
            .orEmpty()

    /** Bytes [game]'s saved translations take. */
    fun size(directory: File, game: String): Long = files(directory, game).sumOf { it.length() }

    /** Deletes [game]'s files; returns the bytes freed. Other games' files stay. */
    fun clear(directory: File, game: String): Long =
        files(directory, game).sumOf { file ->
            val bytes = file.length()
            if (file.delete()) bytes else 0L
        }

    /**
     * Ends this app's guest slot processes (`:slot0` to `:slot7`, GuestSlotService)
     * before a clear. The game itself runs in the main process, which shows
     * the game page only when no game runs there; a slot it started can
     * outlive it and still hold the file open. And before a game starts: all
     * games share one folder for their libraries, so a slot of an earlier
     * game must not unpack its own there, nor open what is there by then.
     * The stop comes first, or the platform may start a killed service again.
     */
    fun stopGameProcesses(context: Context) {
        for (index in 0 until GuestSlotService.SLOTS) {
            runCatching { context.stopService(Intent().setClassName(context.packageName, GuestSlotService.className(index))) }
        }
        val manager = context.getSystemService(ActivityManager::class.java) ?: return
        val slot = context.packageName + ":slot"
        for (process in manager.runningAppProcesses.orEmpty()) {
            if (process.processName.startsWith(slot) && process.pid != Process.myPid()) {
                Process.killProcess(process.pid)
            }
        }
    }
}
