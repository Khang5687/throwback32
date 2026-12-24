// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.net;

import android.os.IBinder;
import android.os.IInterface;

/** The connectivity service, for a game whose network the firewall took: it still names the Wi-Fi. */
public interface IConnectivityManager extends IInterface {
    NetworkInfo getActiveNetworkInfo(String callingPackageName, String callingAttributionTag);

    boolean isNetworkSupported(int networkType);

    /** Android's own order: the local interface first, else calls through the binder. */
    abstract class Stub {
        public static IConnectivityManager asInterface(IBinder binder) {
            IInterface local = binder.queryLocalInterface("android.net.IConnectivityManager");
            return local instanceof IConnectivityManager ? (IConnectivityManager) local : new Remote(binder);
        }
    }

    /** The system's answers. */
    final class Remote implements IConnectivityManager {
        private final IBinder binder;

        Remote(IBinder binder) {
            this.binder = binder;
        }

        @Override
        public IBinder asBinder() {
            return binder;
        }

        @Override
        public NetworkInfo getActiveNetworkInfo(String callingPackageName, String callingAttributionTag) {
            return new NetworkInfo();
        }

        @Override
        public boolean isNetworkSupported(int networkType) {
            return true;
        }
    }
}
