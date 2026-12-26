// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.net;

/** Android's class of this name: only that there is one matters here. */
public class NetworkInfo {
    public enum DetailedState { CONNECTED, BLOCKED }
    public static DetailedState state = DetailedState.CONNECTED;
    public DetailedState getDetailedState() { return state; }
}
