// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

/**
 * The copies behind the library ([GameLinks], [ObbLinks]) stop while a game
 * starts: a start reads its files from the same storage, and the user waits
 * for the start and not for the copy.
 */
internal object CopyBreak {
    /** No stage of a start takes longer; one that failed holds the copies up no longer than this. */
    private const val STAGE_MS = 30_000L

    /** The activity is up: the game now reads its first screen. */
    private const val READY_MS = 10_000L

    private const val LOOK_MS = 50L

    // Swapped by tests.
    internal var now: () -> Long = { System.nanoTime() / 1_000_000 }

    @Volatile
    private var until = Long.MIN_VALUE

    /** A start came to [stage]. */
    fun stage(stage: LaunchStage) {
        until = now() + if (stage == LaunchStage.READY) READY_MS else STAGE_MS
    }

    /** Returns when no game is starting. */
    fun await() {
        while (now() < until) {
            Thread.sleep(LOOK_MS)
        }
    }
}
