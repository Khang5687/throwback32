// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.os.Build;
import android.view.Display;
import android.view.Window;
import android.view.WindowManager;
import java.util.ArrayList;
import java.util.List;

/**
 * Which panel rate a game gets, and how its window asks for it. In Java and
 * without the container's classes, because the root module runs this file too
 * (module/src/fixes): GuestFrameRate asks for the container's window,
 * ModuleFixes for the game's own.
 */
final class FrameRates {
    /**
     * The frame rate a 32-bit game's era assumes, and the default. None of them
     * was written for a faster panel: the engine advances its simulation once
     * per presented frame and counts on sixty of them a second.
     */
    static final float RATE = 60f;

    private static final float[] RATES = {RATE, 90f, 120f};

    // Panels report 59.94 or 60.000004 for the same mode.
    static final float TOLERANCE = 0.5f;

    private FrameRates() {
    }

    /** One display mode, as {@link Display.Mode} has it. */
    static final class Mode {
        final int id;
        final int width;
        final int height;
        final float rate;

        Mode(int id, int width, int height, float rate) {
            this.id = id;
            this.width = width;
            this.height = height;
            this.rate = rate;
        }

        @Override
        public String toString() {
            return "mode " + id + " (" + width + "x" + height + " at " + rate + " Hz)";
        }
    }

    /** The rates {@code display} can show a game at now. */
    static List<Float> choices(Display display) {
        return choices(modeOf(display.getMode()), modesOf(display), Build.VERSION.SDK_INT);
    }

    /**
     * {@link #RATE}, and the faster rates the panel has at {@code current}'s
     * size. Before Android 14 the container's virtual screen always answers
     * 60 Hz, so a faster panel would contradict what the guest reads, and only
     * {@link #RATE} is offered.
     */
    static List<Float> choices(Mode current, List<Mode> offered, int sdk) {
        List<Float> choices = new ArrayList<>();
        for (float rate : RATES) {
            if (rate == RATE
                    || sdk >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE && modeAt(rate, current, offered) != null) {
                choices.add(rate);
            }
        }
        return choices;
    }

    /** {@code stored} while the panel still offers it, else {@link #RATE}. */
    static float usable(float stored, List<Float> choices) {
        return choices.contains(stored) ? stored : RATE;
    }

    /** The mode of {@code current}'s size at {@code rate}, {@code current} itself when it is one; else null. */
    static Mode modeAt(float rate, Mode current, List<Mode> offered) {
        if (fits(rate, current, current)) {
            return current;
        }
        for (Mode mode : offered) {
            if (fits(rate, current, mode)) {
                return mode;
            }
        }
        return null;
    }

    private static boolean fits(float rate, Mode current, Mode mode) {
        return mode.width == current.width && mode.height == current.height
                && Math.abs(mode.rate - rate) <= TOLERANCE;
    }

    /**
     * Asks for {@code rate} and for the panel's mode at that rate: the rate
     * alone is only a hint. Null when the window asks for that already, else
     * what it asks for now, for the log. Worth calling again whenever the
     * window is shown: the modes on offer change with the resolution the user
     * picks.
     */
    static String ask(Window window, Display display, float rate) {
        Mode wanted = display == null ? null : modeAt(rate, modeOf(display.getMode()), modesOf(display));
        int id = wanted == null ? 0 : wanted.id;
        WindowManager.LayoutParams attributes = window.getAttributes();
        if (attributes.preferredRefreshRate == rate && attributes.preferredDisplayModeId == id) {
            return null;
        }
        attributes.preferredRefreshRate = rate;
        attributes.preferredDisplayModeId = id;
        window.setAttributes(attributes);
        if (wanted != null) {
            return "asks for " + wanted;
        }
        // Another mode would be a wrong speed, not a second best.
        return "finds no " + rate + " Hz mode of this size, only the rate is asked for; offered "
                + (display == null ? "nothing" : modesOf(display));
    }

    static Mode modeOf(Display.Mode mode) {
        return new Mode(mode.getModeId(), mode.getPhysicalWidth(), mode.getPhysicalHeight(), mode.getRefreshRate());
    }

    private static List<Mode> modesOf(Display display) {
        List<Mode> modes = new ArrayList<>();
        for (Display.Mode mode : display.getSupportedModes()) {
            modes.add(modeOf(mode));
        }
        return modes;
    }
}
