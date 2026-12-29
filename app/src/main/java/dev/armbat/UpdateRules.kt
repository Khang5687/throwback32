// Modified for Throwback32: the once-a-day rule of the launch checks (due), shared by the app's updater and the root module's update notice; when a release may install without a tap (holds, refuses, overdue).
package dev.armbat

/**
 * The decisions the updater makes, kept apart from the I/O that feeds them.
 *
 * A release is identified by the version code in the asset name the workflow
 * writes (`armbat-0.1.2-3.apk`), so two builds of the same version are ordered
 * without trusting the tag text. A nightly carries no version of its own: its
 * asset name never changes and its version name is the one of the last release,
 * so the only thing that tells one nightly from another is the commit recorded
 * in the release notes.
 */
internal object UpdateRules {

    private val assetPattern = Regex("""armbat-(.+)-(\d+)(?:-unsigned)?\.apk""")
    private val buildLine = Regex("""(?m)^[\s\-*]*build:\s*([0-9a-fA-F]{7,40})\s*$""")

    /** `0.1.2` and `3` out of `armbat-0.1.2-3.apk`, or null for any other name. */
    fun versionOf(assetName: String): Pair<String, Int>? {
        val match = assetPattern.matchEntire(assetName) ?: return null
        val code = match.groupValues[2].toIntOrNull() ?: return null
        return match.groupValues[1] to code
    }

    /** The version code an asset name carries, or null when it carries none. */
    fun versionCode(assetName: String): Int? = versionOf(assetName)?.second

    /** Positive when [a] is newer than [b], zero when they are the same version. */
    fun compareVersions(a: String, b: String): Int {
        val left = parts(a)
        val right = parts(b)
        for (index in 0 until maxOf(left.size, right.size)) {
            val x = left.getOrNull(index) ?: 0
            val y = right.getOrNull(index) ?: 0
            if (x != y) return x.compareTo(y)
        }
        return 0
    }

    /** The commit a nightly was built from, as the workflow writes it in the notes. */
    fun buildId(notes: String): String? =
        buildLine.find(notes)?.groupValues?.get(1)?.lowercase()

    /**
     * Whether two ids name the same commit. CI passes the full hash, while the
     * notes and a hand-cut build may carry an abbreviation of it.
     */
    fun sameBuild(local: String, remote: String): Boolean {
        if (local.isEmpty() || remote.isEmpty()) return false
        return local.startsWith(remote, ignoreCase = true) ||
            remote.startsWith(local, ignoreCase = true)
    }

    /**
     * Whether a check last made at [last] (0: never) may ask again at [now].
     * A clock set back since then asks too, so a wrong date never mutes the
     * check for good.
     */
    fun due(last: Long, now: Long, period: Long): Boolean = last <= 0L || now - last >= period || now < last

    const val DAY_MS = 24 * 60 * 60 * 1000L

    /** How often one version is tried without a tap before only a tap is left. */
    private const val TRIES = 3

    /** From this age on home offers a version that should have installed itself. */
    private const val OVERDUE_MS = 3 * DAY_MS

    /** The last version whose file was tried without a tap: its version code, when, and how many times so far. */
    data class Try(val code: Int, val at: Long, val count: Int) {
        fun write(): String = "$code $at $count"

        companion object {
            fun read(text: String): Try? {
                val numbers = text.trim().split(' ').mapNotNull { it.toLongOrNull() }
                return if (numbers.size == 3) Try(numbers[0].toInt(), numbers[1], numbers[2].toInt()) else null
            }
        }
    }

    /**
     * Why [update] is not installed without a tap over [installed], or null.
     * [now] is GitHub's own time, so a phone with a wrong date neither skips
     * the day a bad release can be pulled in nor waits for ever.
     */
    fun holds(update: Updates.Update, installed: Long, last: Try?, now: Long): String? = when {
        update.code == null -> "${update.assetName} names no version code"
        update.code <= installed -> "${update.code} is not newer than $installed"
        update.digest == null -> "GitHub gives no sha256"
        !Updates.ours(update.url) -> "not from our page: ${update.url}"
        update.published <= 0L || now <= 0L -> "its age is not known"
        now - update.published < DAY_MS -> "out for less than a day"
        last?.code == update.code && last.count >= TRIES -> "tried $TRIES times"
        last?.code == update.code && !due(last.at, now, DAY_MS) -> "tried less than a day ago"
        else -> null
    }

    /** Who an APK is: only the same package and key may replace this app. */
    data class Apk(val name: String?, val code: Long, val signers: Set<String>)

    /** Why [file], published as version [code], may not replace [own], or null. */
    fun refuses(file: Apk, own: Apk, code: Int?): String? = when {
        file.name != own.name -> "it is ${file.name}"
        file.code != code?.toLong() -> "it is version ${file.code}, not $code"
        file.code <= own.code -> "it is not newer"
        file.signers.isEmpty() || file.signers != own.signers -> "it is signed with another key"
        else -> null
    }

    /**
     * Whether a version that installs itself is offered by a tap all the same:
     * a try did not bring it, or it is out for [OVERDUE_MS] (a phone that is
     * never idle on Wi-Fi). [now] is the phone's time; one before the release
     * is wrong, and hides nothing.
     */
    fun overdue(update: Updates.Update, last: Try?, now: Long): Boolean =
        last?.code == update.code || now - update.published !in 0L until OVERDUE_MS

    private fun parts(version: String): List<Long> =
        version.trim()
            .removePrefix("v")
            .split('.', '-', '+')
            .map { it.takeWhile(Char::isDigit).toLongOrNull() ?: 0 }
}
