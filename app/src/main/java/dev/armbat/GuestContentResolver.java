// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.content.ContentResolver;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.IContentProvider;
import android.content.pm.ApplicationInfo;
import android.os.Build;
import android.os.IBinder;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Set;

/**
 * The ContentResolver a guest gets: its own authorities answer from the
 * archive's providers, every other one from the platform.
 *
 * The archive is not installed, so the platform resolves none of its
 * authorities. A guest that queries its own provider (a download list, a
 * settings table, WorkManager's and Firebase's startup checks, a FileProvider
 * URI handed back to itself) got null or "Unknown URL" where the device
 * answers. Every operation of ContentResolver -- query, insert, update,
 * delete, call, getType, openFile and the asset forms, bulkInsert,
 * applyBatch, ContentProviderClient -- asks one of its acquire methods for
 * the provider first; those are hidden but overridable, which is what the
 * framework's own MockContentResolver relies on. For an archive authority the
 * answer is the provider's transport: in this process the provider object
 * itself, in another guest process the transport of that process's provider,
 * reached through the slot that hosts it ([GuestProviders]). The calls then
 * run through the platform's own transport code, permission checks
 * included, which pass because both ends are the container's uid.
 *
 * Observers stay with the platform's ContentService, which also serves the
 * archive's authorities: it refuses an authority it cannot find, but only for
 * a caller whose target SDK is 26 or newer, and treats it as a plain change
 * bus below that. The resolver therefore reports a target of at most 25 for
 * its two ContentService calls (registerContentObserver and notifyChange are
 * the only uses of the field). The cost: a guest that observes an authority
 * that exists nowhere is not told so with a SecurityException.
 *
 * An authority of a package the device does not have (Play services'
 * Gservices and Phenotype providers) is unknown here, as on a device without
 * it: query answers null and call throws "Unknown URI". Firebase and ad SDKs
 * read Gservices for their settings and take their defaults on null.
 */
final class GuestContentResolver extends ContentResolver {
    private static final String TAG = "Armbat";

    // Last SDK on which ContentService let an app observe an authority it cannot find.
    private static final int OBSERVE_UNKNOWN_SDK = Build.VERSION_CODES.N_MR1;

    private final ContentResolver base;
    private final android.content.pm.PackageManager hostPackages;
    // Transports handed out for the archive's providers, so that releasing
    // one does not reach the platform, which never handed it out.
    private final Set<IBinder> handedOut = Collections.synchronizedSet(
            Collections.newSetFromMap(new IdentityHashMap<>()));
    // Authority -> whether an absent package provides it; the answer does not
    // change while the process runs.
    private final java.util.concurrent.ConcurrentHashMap<String, Boolean> absentAuthorities =
            new java.util.concurrent.ConcurrentHashMap<>();

    GuestContentResolver(Context application, ContentResolver base) {
        super(new ResolverContext(application));
        this.base = base;
        this.hostPackages = application.getPackageManager();
    }

    /**
     * The container's application context, with the target SDK ContentService
     * judges observers by lowered as described on the class. Package name,
     * attribution and user stay the container's: they are what the platform
     * checks the calling uid against.
     */
    private static final class ResolverContext extends ContextWrapper {
        private final ApplicationInfo info;

        ResolverContext(Context application) {
            super(application);
            info = new ApplicationInfo(application.getApplicationInfo());
            info.targetSdkVersion = Math.min(info.targetSdkVersion, OBSERVE_UNKNOWN_SDK);
        }

        @Override
        public ApplicationInfo getApplicationInfo() {
            return info;
        }
    }

    // The hidden methods below are matched by name and signature; android.jar
    // does not declare them, so they carry no @Override.

    protected IContentProvider acquireProvider(Context context, String name) {
        IContentProvider guest = guest(name);
        if (guest != null) {
            return guest;
        }
        return isAbsentAuthority(name) ? null : (IContentProvider) forward("acquireProvider", context, name);
    }

    protected IContentProvider acquireExistingProvider(Context context, String name) {
        IContentProvider guest = guest(name);
        if (guest != null) {
            return guest;
        }
        return isAbsentAuthority(name) ? null : (IContentProvider) forward("acquireExistingProvider", context, name);
    }

    protected IContentProvider acquireUnstableProvider(Context context, String name) {
        IContentProvider guest = guest(name);
        if (guest != null) {
            return guest;
        }
        return isAbsentAuthority(name) ? null : (IContentProvider) forward("acquireUnstableProvider", context, name);
    }

    private boolean isAbsentAuthority(String name) {
        if (name == null) {
            return false;
        }
        // "userId@authority" names a provider of another user; the package is the same.
        String authority = name.substring(name.lastIndexOf('@') + 1);
        return absentAuthorities.computeIfAbsent(authority, key -> {
            android.content.pm.ProviderInfo info = hostPackages.resolveContentProvider(key, 0);
            return info != null && GuestPackageManager.isAbsentPackage(info.packageName);
        });
    }

    public boolean releaseProvider(IContentProvider provider) {
        if (isGuest(provider)) {
            return true;
        }
        return Boolean.TRUE.equals(forward("releaseProvider", provider));
    }

    public boolean releaseUnstableProvider(IContentProvider provider) {
        if (isGuest(provider)) {
            return true;
        }
        return Boolean.TRUE.equals(forward("releaseUnstableProvider", provider));
    }

    public void unstableProviderDied(IContentProvider provider) {
        if (isGuest(provider)) {
            // The process behind it ended; the next acquire binds again.
            GuestProviders.INSTANCE.forget(provider.asBinder());
            return;
        }
        forward("unstableProviderDied", provider);
    }

    public void appNotRespondingViaProvider(IContentProvider provider) {
        if (isGuest(provider)) {
            ArmbatLog.INSTANCE.w(TAG, "provider: a guest provider did not answer in time");
            return;
        }
        forward("appNotRespondingViaProvider", provider);
    }

    private IContentProvider guest(String name) {
        IContentProvider provider = GuestProviders.INSTANCE.transport(name);
        if (provider != null) {
            handedOut.add(provider.asBinder());
        }
        return provider;
    }

    private boolean isGuest(IContentProvider provider) {
        return provider != null && handedOut.contains(provider.asBinder());
    }

    /** The same hidden method of the container's own resolver. */
    private Object forward(String name, Object... arguments) {
        Class<?>[] types = new Class<?>[arguments.length];
        for (int i = 0; i < arguments.length; i++) {
            types[i] = arguments[i] instanceof Context ? Context.class
                    : arguments[i] instanceof String ? String.class
                    : IContentProvider.class;
        }
        try {
            Method method = ContentResolver.class.getDeclaredMethod(name, types);
            method.setAccessible(true);
            return method.invoke(base, arguments);
        } catch (InvocationTargetException error) {
            Throwable cause = error.getCause();
            if (cause instanceof RuntimeException) {
                throw (RuntimeException) cause;
            }
            throw new IllegalStateException(cause);
        } catch (ReflectiveOperationException error) {
            throw new IllegalStateException("ContentResolver." + name + " is not reachable", error);
        }
    }
}
