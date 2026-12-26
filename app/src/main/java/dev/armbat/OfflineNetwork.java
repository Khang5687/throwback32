// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.net.Network;
import android.net.NetworkInfo;
import android.os.Handler;
import android.os.Looper;
import android.os.Messenger;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.function.BooleanSupplier;

/**
 * What a game that plays offline hears from Android about the network: the
 * answers of a phone in flight mode. Plain Java: the app (GuestOffline) and the
 * root module (module/src/fixes) build this one file.
 *
 * <p>In the module Android's firewall takes the network from the game, and
 * Android's own answers then contradict each other: getActiveNetworkInfo still
 * names the Wi-Fi, as "blocked", while getActiveNetwork is null. Code that
 * asks the first and trusts the second crashes, which flight mode never makes
 * it do: the InMobi ads in Hill Climb Racing 1.41.0.
 */
final class OfflineNetwork implements InvocationHandler {
    // A callback the platform's service calls into nowhere: a phone without a
    // network has nothing to report, while the request itself stays a real one
    // that the game can take back.
    private static final class Nowhere {
        static final Messenger IT = new Messenger(new Handler(Looper.getMainLooper(), message -> true));
    }

    private final Object service;
    private final BooleanSupplier on;

    private OfflineNetwork(Object service, BooleanSupplier on) {
        this.service = service;
        this.on = on;
    }

    /** {@code service} (IConnectivityManager, {@code type}) with these answers while {@code on}. */
    static Object wrap(Class<?> type, Object service, BooleanSupplier on) {
        return Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {type}, new OfflineNetwork(service, on));
    }

    /**
     * {@code service} for a game that is online, with a flight mode answer
     * while Android keeps the network from an app that is off the screen. The
     * same half and half as above: getActiveNetworkInfo names the network, as
     * "blocked", and getActiveNetwork is null. Now neither names one. A request
     * the game makes meanwhile stays as it is, and hears when the network is
     * back.
     */
    static Object unblocked(Class<?> type, Object service) {
        return Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {type}, (proxy, method, args) -> {
            Object answer = call(service, method, args);
            return method.getName().equals("getActiveNetworkInfo") && blocked((NetworkInfo) answer) ? null : answer;
        });
    }

    private static boolean blocked(NetworkInfo info) {
        return info != null && info.getDetailedState() == NetworkInfo.DetailedState.BLOCKED;
    }

    @Override
    public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        if (on.getAsBoolean()) {
            switch (method.getName()) {
                case "getActiveNetwork":
                case "getActiveNetworkForUid":
                case "getActiveNetworkInfo":
                case "getActiveNetworkInfoForUid":
                case "getNetworkInfoForUid":
                case "getNetworkForType":
                case "getNetworkCapabilities":
                case "getActiveLinkProperties":
                case "getLinkProperties":
                case "getLinkPropertiesForType":
                // The caller drops the answer; the PendingIntent is never sent.
                case "pendingRequestForNetwork":
                case "pendingListenForNetwork":
                    return null;
                case "getAllNetworks":
                    return new Network[0];
                case "isDefaultNetworkActive":
                    return false;
                case "getNetworkInfo":
                    return disconnected((NetworkInfo) call(method, args));
                case "getAllNetworkInfo":
                    NetworkInfo[] all = (NetworkInfo[]) call(method, args);
                    if (all == null) {
                        return null;
                    }
                    NetworkInfo[] none = new NetworkInfo[all.length];
                    for (int i = 0; i < all.length; i++) {
                        none[i] = disconnected(all[i]);
                    }
                    return none;
                case "requestNetwork":
                case "listenForNetwork":
                    for (int i = 0; args != null && i < args.length; i++) {
                        if (args[i] instanceof Messenger) {
                            args[i] = Nowhere.IT;
                        }
                    }
                    break;
                default:
                    break;
            }
        }
        return call(method, args);
    }

    private Object call(Method method, Object[] args) throws Throwable {
        return call(service, method, args);
    }

    private static Object call(Object service, Method method, Object[] args) throws Throwable {
        try {
            return method.invoke(service, args);
        } catch (InvocationTargetException error) {
            throw error.getTargetException();
        }
    }

    @SuppressWarnings("deprecation")
    private static NetworkInfo disconnected(NetworkInfo info) {
        if (info == null) {
            return null;
        }
        NetworkInfo off =
                new NetworkInfo(info.getType(), info.getSubtype(), info.getTypeName(), info.getSubtypeName());
        off.setDetailedState(NetworkInfo.DetailedState.DISCONNECTED, null, null);
        return off;
    }
}
