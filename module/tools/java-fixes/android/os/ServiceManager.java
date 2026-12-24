// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.os;

import java.util.HashMap;
import java.util.Map;

/** Android's class: what a process asked for once, it finds in {@code sCache}. */
public final class ServiceManager {
    private static Map<String, IBinder> sCache = new HashMap<>();

    /** The system's end: a binder of another process has no local interface. */
    private static final IBinder SYSTEM = new IBinder() {
        @Override
        public boolean pingBinder() {
            return true;
        }

        @Override
        public IInterface queryLocalInterface(String descriptor) {
            return null;
        }
    };

    public static IBinder getService(String name) {
        IBinder cached = sCache.get(name);
        return cached != null ? cached : SYSTEM;
    }
}
