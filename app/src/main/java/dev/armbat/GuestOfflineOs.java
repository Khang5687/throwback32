// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.system.ErrnoException;
import android.system.OsConstants;

import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.net.InetAddress;
import java.net.InetSocketAddress;

/**
 * libcore's Os while a game plays offline ({@link GuestOffline}): every Java
 * socket and name lookup of the process goes through libcore.io.Libcore.os. The
 * platform puts its own layer there the same way (ActivityThread.AndroidOs).
 *
 * <p>Android's switch for an app without a network (NetworkUtilsInternal's
 * setAllowNetworkingForProcess) is not used: a lookup then throws
 * SecurityException, which games of this era do not catch, and loopback stops.
 * Here they get what flight mode gives: UnknownHostException and ENETUNREACH.
 *
 * <p>Java, so that a call hands its arguments on without a copy of the array.
 */
final class GuestOfflineOs implements InvocationHandler {
    private final Object os;

    // The platform's Os while ours is in its place.
    private static Object replaced;

    // StructAddrinfo.ai_flags: the hints of a lookup.
    private static Field flags;

    private GuestOfflineOs(Object os) {
        this.os = os;
    }

    /** Puts the layer in ({@code true}) or takes it out again. */
    static synchronized void install(boolean on) throws ReflectiveOperationException {
        if (on == (replaced != null)) {
            return;
        }
        Field field = field("libcore.io.Libcore", "os");
        if (on) {
            Object platform = field.get(null);
            field.set(null, wrap(field.getType(), platform));
            replaced = platform;
        } else {
            field.set(null, replaced);
            replaced = null;
        }
    }

    /** A {@code type} (libcore.io.Os) proxy over {@code os}. */
    static Object wrap(Class<?> type, Object os) throws ReflectiveOperationException {
        flags = field("android.system.StructAddrinfo", "ai_flags");
        return Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {type}, new GuestOfflineOs(os));
    }

    private static Field field(String type, String name) throws ReflectiveOperationException {
        Field field = GuestReflection.getDeclaredField(Class.forName(type), name);
        field.setAccessible(true);
        return field;
    }

    @Override
    public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        switch (method.getName()) {
            case "connect":
            case "sendto":
                if (GuestOffline.refuses()) {
                    for (Object arg : args) {
                        if (outside(arg)) {
                            throw new ErrnoException(method.getName(), OsConstants.ENETUNREACH);
                        }
                    }
                }
                break;
            case "android_getaddrinfo":
                // The hints are made for this one call. With AI_NUMERICHOST a name is
                // "not known" without a question to any server, and libcore makes its
                // usual UnknownHostException of that.
                if (GuestOffline.refuses() && !"localhost".equals(args[0])) {
                    flags.setInt(args[1], flags.getInt(args[1]) | OsConstants.AI_NUMERICHOST);
                }
                break;
            default:
                break;
        }
        try {
            return method.invoke(os, args);
        } catch (InvocationTargetException error) {
            throw error.getTargetException();
        }
    }

    private static boolean outside(Object arg) {
        InetAddress address = arg instanceof InetSocketAddress
                ? ((InetSocketAddress) arg).getAddress()
                : arg instanceof InetAddress ? (InetAddress) arg : null;
        return address != null && !address.isLoopbackAddress() && !address.isAnyLocalAddress();
    }
}
