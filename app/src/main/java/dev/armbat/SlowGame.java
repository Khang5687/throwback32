// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import java.util.function.IntSupplier;

/**
 * Finds out whether a game runs too slowly with a heavy setting that
 * TestedGames turned on for it: once a second, while the game is on the
 * screen, it reads how many frames were shown. In Java and without the
 * container's classes, because the root module runs this file too
 * (module/src/fixes). Main thread only.
 */
final class SlowGame implements Runnable {
    /** In the game's own files: root mode was too slow with 60 fps. ModuleFixes leaves it, RootTested reads it. */
    static final String MARK = "throwback32/too_slow";

    private static final long SECOND = 1000;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final PowerManager power;
    private final IntSupplier frames;
    private final Runnable tooSlow;
    private final Judge judge = new Judge();
    private boolean over;

    /** {@code frames} counts the frames shown so far; {@code tooSlow} runs once, at most. */
    SlowGame(Context context, IntSupplier frames, Runnable tooSlow) {
        power = context.getSystemService(PowerManager.class);
        this.frames = frames;
        this.tooSlow = tooSlow;
    }

    /** The game is in front. */
    void resumed() {
        main.removeCallbacks(this);
        judge.away();
        if (!over) {
            main.post(this);
        }
    }

    /** The game left the screen. */
    void paused() {
        main.removeCallbacks(this);
        judge.away();
    }

    @Override
    public void run() {
        // The battery saver slows every phone down.
        if (power != null && power.isPowerSaveMode()) {
            judge.away();
        } else if (judge.at(frames.getAsInt(), SystemClock.uptimeMillis())) {
            over = true;
            tooSlow.run();
            return;
        }
        main.postDelayed(this, SECOND);
    }

    /**
     * The rule: too slow is a game that was slow for more than half of any two
     * minutes of play. A race on a phone that cannot hold the rate is that; a
     * loading screen or a few hitches on a phone that can are not.
     */
    static final class Judge {
        /** The first minute on the screen is not judged: the game loads, and its code is translated for the first time. */
        static final int WARM_UP_MS = 60_000;
        /** Fewer frames in a second are a loading picture or a still menu, not play. */
        static final int PLAY = 10;
        /** Every game with a heavy setting held 60 in its test; under four fifths of it is slow. */
        static final int SLOW = 48;
        /** The seconds of play looked back on. */
        static final int WINDOW = 120;

        private final boolean[] slow = new boolean[WINDOW];
        private int played;
        private int slowOnes;
        private long onScreen;
        private int lastFrames;
        private long lastTime = -1;

        /** The next reading does not continue the last one. */
        void away() {
            lastTime = -1;
        }

        /** Takes the frames shown so far at {@code now} (ms); true when the game is too slow. */
        boolean at(int frames, long now) {
            long time = now - lastTime;
            int shown = frames - lastFrames;
            boolean counts = lastTime >= 0 && time > 0;
            lastFrames = frames;
            lastTime = now;
            if (!counts) {
                return false;
            }
            onScreen += time;
            long rate = shown * SECOND / time;
            if (onScreen <= WARM_UP_MS || rate < PLAY) {
                return false;
            }
            int at = played++ % WINDOW;
            slowOnes += (rate < SLOW ? 1 : 0) - (slow[at] ? 1 : 0);
            slow[at] = rate < SLOW;
            return played >= WINDOW && slowOnes * 2 > WINDOW;
        }
    }
}
