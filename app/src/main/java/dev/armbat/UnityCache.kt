// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS

/**
 * Keeps the data of a game whose servers are gone: Unity deletes a downloaded
 * folder that nobody used for 150 days, and in a copy of such data the last use
 * is years ago. For a game of [TestedGames] that needs it, this writes today as
 * the last use before the game starts, as Unity does itself whenever it loads
 * from the folder.
 *
 * Unity's player builds the path itself, `Android/data/<package>/files` in both
 * layouts of [GuestStorage]. Each folder of `UnityCache/Shared` there has a file
 * `__info`: a negative number, the last use in seconds since 1970, how many
 * files follow, their names. Only the second line decides (libunity.so 3.4.2),
 * so only that one changes, and only in a file of exactly this shape.
 */
internal object UnityCache {
    private const val TAG = "Armbat"
    private const val INFO = "__info"
    private const val DAY = 24 * 60 * 60L

    /** Well inside Unity's 150 days, so that no folder gets too old between here and Unity's look. */
    private const val OLD = 100 * DAY
    private const val MOST = 1L shl 20

    private val HEAD = Regex("""-\d{1,9}\n(\d{1,10})\n(\d{1,6})\n""")

    /** Before any code of [packageName] runs. */
    fun start(packageName: String, versionCode: Long, now: Long = System.currentTimeMillis() / 1000) {
        if (TestedGames.find(packageName, versionCode)?.oldUnityCache != true) {
            return
        }
        for (line in refresh(GuestStorage.sharedDir(packageName), now)) {
            ArmbatLog.i(TAG, "unity cache: $packageName: $line")
        }
    }

    /** What happened to each folder of the cache below [game], for the log. No link is followed, so nothing outside changes. */
    private fun refresh(game: File, now: Long): List<String> {
        val files = File(game, "files")
        val cache = File(files, "UnityCache")
        val shared = File(cache, "Shared")
        val names = if (listOf(game, files, cache, shared).all(::isFolder)) shared.list() else null
        // The file of this name right here is about all folders together.
        return names?.filter { it != INFO }?.sorted()?.map { "$it: ${refreshFolder(File(shared, it), now)}" }
            ?: listOf("no UnityCache/Shared in its files")
    }

    private fun refreshFolder(folder: File, now: Long): String {
        val info = File(folder, INFO)
        if (!isFolder(folder) || !Files.isRegularFile(info.toPath(), NOFOLLOW_LINKS)) {
            return "left as it is: no $INFO of its own"
        }
        return try {
            if (info.length() > MOST) {
                return "left as it is: $INFO is too large"
            }
            val text = String(Files.readAllBytes(info.toPath()), Charsets.ISO_8859_1)
            val head = HEAD.matchAt(text, 0)
            if (head == null || !lists(text.substring(head.value.length), head.groupValues[2].toInt())) {
                return "left as it is: $INFO has another shape"
            }
            val date = head.groups[1]!!
            val used = date.value.toLong()
            if (used > now) {
                return "left as it is: used in the future, $used"
            }
            if (now - used <= OLD) {
                return "used ${(now - used) / DAY} days ago"
            }
            FpsLimit.replace(info, text.replaceRange(date.range, now.toString()).toByteArray(Charsets.ISO_8859_1))
            "last use $used -> $now"
        } catch (error: IOException) {
            "left as it is: $error"
        }
    }

    /** Whether [names] is [count] names, each with its line end. */
    private fun lists(names: String, count: Int): Boolean {
        val lines = names.split('\n')
        return lines.size == count + 1 && lines.last().isEmpty() && lines.dropLast(1).none { it.isEmpty() }
    }

    private fun isFolder(file: File) = Files.isDirectory(file.toPath(), NOFOLLOW_LINKS)
}
