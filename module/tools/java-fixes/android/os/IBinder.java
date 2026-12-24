// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.os;

/** Android's interface, as far as the connectivity service needs it on a PC. */
public interface IBinder {
    boolean pingBinder();

    IInterface queryLocalInterface(String descriptor);
}
