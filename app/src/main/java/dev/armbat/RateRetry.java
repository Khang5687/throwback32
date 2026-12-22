// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.app.Activity;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.View;
import android.view.WindowManager;
import java.util.function.Consumer;

/**
 * Asks again when the panel does not run at the rate a game's window asked for.
 * A OnePlus 13 ignores the request a window makes while the game starts and
 * stays at 90 Hz, and takes the very same one once the game was away and is
 * shown again. Asking for the same thing twice does nothing: the window manager
 * passes a request on only when it changed (WindowState.
 * updateFrameRateSelectionPriorityIfNeeded). So the window withdraws its request
 * and makes it anew, and if that fails too it asks for a multiple of the rate:
 * each of the game's frames then stays for the same number of refreshes, where
 * 60 on 90 Hz alternates between one and two.
 *
 * The speed of the game does not depend on any of this: the runtime holds it to
 * its rate on every panel (runtime/include/armbat/frame_pacing.h).
 *
 * In Java and without the container's classes, because the root module runs it for
 * a game's own window as well (ModuleFixes).
 */
final class RateRetry {
    /** What to do about a panel that settled on some rate. */
    enum Step { NOTHING, ASK_AGAIN, ASK_MULTIPLE, BACK_TO_RATE }

    // The panel takes a moment to switch: only what it settles on counts.
    private static final long SETTLE_MS = 2_000;
    // Long enough for the window manager to see the window without a request.
    private static final long WITHDRAWN_MS = 100;

    private final Activity activity;
    private final Consumer<String> log;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable check = this::check;
    private float rate;
    private int tries;
    private Runnable restore;

    RateRetry(Activity activity, Consumer<String> log) {
        this.activity = activity;
        this.log = log;
    }

    /** The window just asked for {@code rate}: a new request, with its own tries. */
    void asked(float rate) {
        this.rate = rate;
        tries = 0;
        settle();
    }

    /** The panel changed, or was asked to: look at it when it has settled. */
    void settle() {
        main.removeCallbacks(check);
        main.postDelayed(check, SETTLE_MS);
    }

    void stop() {
        main.removeCallbacks(check);
        if (restore != null) {
            main.removeCallbacks(restore);
            restore = null;
        }
    }

    /**
     * After {@code tries} steps with the panel at {@code panel} Hz for a window
     * that wants {@code rate}. {@code multiple}: the panel has a mode at a
     * multiple of the rate.
     */
    static Step next(int tries, float panel, float rate, boolean multiple) {
        if (Math.abs(panel - rate) <= FrameRates.TOLERANCE || tries > 2) {
            return Step.NOTHING;
        }
        if (tries == 0) {
            return Step.ASK_AGAIN;
        }
        if (isMultiple(panel, rate)) {
            return Step.NOTHING;
        }
        if (tries == 1 && multiple) {
            return Step.ASK_MULTIPLE;
        }
        // The multiple is refused too, so it is not left standing.
        return tries == 2 ? Step.BACK_TO_RATE : Step.NOTHING;
    }

    static boolean isMultiple(float panel, float rate) {
        int times = Math.round(panel / rate);
        return times >= 2 && Math.abs(panel - times * rate) <= FrameRates.TOLERANCE * times;
    }

    private void check() {
        Display display = activity.getDisplay();
        // Out of sight another app sets the panel's rate.
        if (display == null || activity.getWindow().getDecorView().getWindowVisibility() != View.VISIBLE) {
            return;
        }
        float panel = display.getRefreshRate();
        if (Math.abs(panel - rate) > FrameRates.TOLERANCE) {
            log.accept("the game's rate is " + rate + " Hz, the panel runs at " + panel + " Hz");
        }
        Display.Mode multiple = multipleOf(display);
        Step step = next(tries, panel, rate, multiple != null);
        if (step == Step.NOTHING) {
            return;
        }
        tries++;
        switch (step) {
            case ASK_AGAIN:
                WindowManager.LayoutParams now = activity.getWindow().getAttributes();
                float askedRate = now.preferredRefreshRate;
                int askedMode = now.preferredDisplayModeId;
                log.accept("the request is made anew (mode " + askedMode + ")");
                ask(0, 0);
                restore = () -> ask(askedRate, askedMode);
                main.postDelayed(restore, WITHDRAWN_MS);
                break;
            case ASK_MULTIPLE:
                log.accept("asks for mode " + multiple.getModeId() + " instead (" + multiple.getRefreshRate() + " Hz)");
                ask(multiple.getRefreshRate(), multiple.getModeId());
                break;
            case BACK_TO_RATE:
                log.accept("the panel keeps its own rate, the game is held to " + rate + " Hz on it");
                ask(rate, 0);
                break;
            default:
                break;
        }
        settle();
    }

    private void ask(float refreshRate, int mode) {
        WindowManager.LayoutParams attributes = activity.getWindow().getAttributes();
        attributes.preferredRefreshRate = refreshRate;
        attributes.preferredDisplayModeId = mode;
        activity.getWindow().setAttributes(attributes);
    }

    /** The slowest mode of the current size at a multiple of the rate, null for none. */
    private Display.Mode multipleOf(Display display) {
        Display.Mode current = display.getMode();
        Display.Mode found = null;
        for (Display.Mode mode : display.getSupportedModes()) {
            if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                    && mode.getPhysicalHeight() == current.getPhysicalHeight()
                    && isMultiple(mode.getRefreshRate(), rate)
                    && (found == null || mode.getRefreshRate() < found.getRefreshRate())) {
                found = mode;
            }
        }
        return found;
    }
}
