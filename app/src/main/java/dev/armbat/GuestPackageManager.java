// Modified for Throwback32: the API 33 *Flags overloads route through the int forms instead of throwing UnsupportedOperationException; getPermissionControllerPackageName answers instead of throwing; Vulkan features are hidden from the guest unless the debug.armbat.vulkan switch turns the Vulkan bridge on; the hidden abstract methods are forwarded to the container's manager; getServiceInfo and an explicit queryIntentServices answer the archive's own services; the archive's ApplicationInfo lists the splits of a split install; every other method whose PackageManager body throws UnsupportedOperationException is answered (getInstallSourceInfo, getTargetSdkVersion, hasSigningCertificate from the archive's certificates, ...) or forwarded; getPackageUid answers the archive's own package; the archive's ApplicationInfo carries its own manifest flags (not debuggable) and the guest's component and application enabled states are answered here, not by the platform; queryIntentServices and resolveService leave out the absent Play packages' services; getProviderInfo and resolveContentProvider answer the archive's own providers, which GuestProviders installs from archiveProviders(); archiveReceivers() lists the archive's manifest receivers for GuestReceivers; every query about the absent Play packages answers as for a package that is not installed (NameNotFoundException, IllegalArgumentException, null, denied, or left out of lists); the archive's PackageInfo carries its own signers and long version code, getLaunchIntentForPackage names its launcher activity, and getPackagesForUid/getNameForUid answer the archive's package for the container's uid; the archive's ApplicationInfo.dataDir is the guest's own tree; an implicit queryIntentServices or resolveService for the archive's package (or for no package) finds the archive's services through their manifest intent filters; the archive's ApplicationInfo name and className are its Application class; checkPermission for the archive's package answers from its manifest: a permission it requests has the container's grant, any other is denied, and the all files access answer covers only the storage permissions; an explicit queryIntentActivities answers the archive's own activity; the requested permissions a phone grants at install are granted to the archive: the normal and signature ones it defines itself and the normal ones another installed package defines (grantedAtInstall); a component the archive switched off, or its manifest does, is found only with MATCH_DISABLED_COMPONENTS, and what it set is kept (GuestComponentStates); checkSignatures compares the archive's own certificates.
// Also: the storage permissions are answered from GuestStorage.isAvailable, as Context.checkPermission and the guest's Environment.isExternalStorageManager answer them (a debug build's private tree counts).
// Also: the READ_MEDIA permissions count as storage permissions for that answer, as in GuestLauncher.STORAGE_FROM_ALL_FILES.
package dev.armbat;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;

/**
 * The package manager a guest sees.
 *
 * A guest has no installed package: every query would be answered
 * from the container's own manifest, so an SDK that reads its
 * application's <meta-data> or its version gets nothing and dies on the
 * first lookup. This wrapper answers those few queries from the archive's
 * manifest and delegates everything else to the platform.
 *
 * The public delegating methods are kept in sync with the platform class by
 * hand; the hidden abstract ones, which android.jar does not show, are listed
 * at the end of the class.
 */
final class GuestPackageManager extends PackageManager {
    private final PackageManager base;

    /** The container's own manager, for a call the platform must answer with its own class ([GuestIcons]). */
    PackageManager platform() {
        return base;
    }
    private final ApplicationInfo archive;
    private final String archivePath;
    private final String nativeLibraryDir;
    private final String hostPackage;
    private final String[] requestedPermissions;
    private final java.util.Set<String> installGrants;
    private volatile java.util.Map<String, android.content.pm.ActivityInfo> archiveActivities;
    private volatile java.util.Map<String, android.content.pm.ServiceInfo> archiveServices;
    private volatile java.util.List<android.content.pm.ProviderInfo> archiveProviderList;
    private volatile java.util.List<android.content.pm.ActivityInfo> archiveReceiverList;
    private volatile java.util.Map<String, java.util.List<android.content.IntentFilter>> archiveServiceFilters;
    private volatile java.util.Map<String, java.util.List<android.content.IntentFilter>> archiveReceiverFilters;

    GuestPackageManager(PackageManager base, ApplicationInfo archive, String archivePath,
                        String nativeLibraryDir, String hostPackage, java.io.File componentStates) {
        this.base = base;
        this.componentStates = new GuestComponentStates(componentStates);
        this.archive = archive;
        this.archivePath = archivePath;
        this.nativeLibraryDir = nativeLibraryDir;
        this.hostPackage = hostPackage;
        // The permissions the guest's own manifest asks for. The container
        // carries a pool of them, because an archive cannot be installed and the
        // runtime ones have to be held by this process; a guest that reads its
        // package, however, has to see the manifest it was built with, or an SDK
        // takes a path for a permission the application never asked for.
        String[] permissions = null;
        java.util.Set<String> own = new java.util.HashSet<>();
        try {
            @SuppressWarnings("deprecation")
            PackageInfo archived =
                    base.getPackageArchiveInfo(archivePath, PackageManager.GET_PERMISSIONS);
            if (archived != null) {
                permissions = archived.requestedPermissions;
                if (archived.permissions != null) {
                    for (android.content.pm.PermissionInfo defined : archived.permissions) {
                        // A dangerous one stays a runtime grant, on a phone too.
                        if (defined.getProtection() != android.content.pm.PermissionInfo.PROTECTION_DANGEROUS) {
                            own.add(defined.name);
                        }
                    }
                }
            }
        } catch (RuntimeException ignored) {
            // An archive the platform cannot parse keeps the container's answer.
        }
        this.requestedPermissions = permissions;
        this.installGrants = installGrants(base, archive, permissions, own);
    }

    /**
     * The requested permissions a phone would grant the archive at install
     * that the container's process cannot hold for it.
     *
     * - The normal and signature permissions the archive defines itself (the
     *   signature is its own). FIFA Mobile checks every permission it requests,
     *   its own C2D_MESSAGE among them, and closes itself over any one it lacks.
     * - The normal permissions another installed package defines, by that
     *   package's real definition on this device: the Play Store's
     *   CHECK_LICENSE and BILLING, Play services' c2dm RECEIVE. The container
     *   cannot carry every package's permission in its manifest, and FIFA asks
     *   for those three too. The guest's own calls still go to those packages,
     *   which answer for the container.
     *
     * - The phone state, for an archive from before Android 6: a phone tells
     *   it "granted" even after the player took it away, and Mobclix's ads
     *   (SAS: Zombie Assault 3) end the game over a "denied". No call of the
     *   guest's can fail over it here: it gets our own TelephonyManager, which
     *   answers without the platform.
     *
     * A normal permission the platform itself defines stays the container's
     * answer: the platform enforces it against this process, so a "granted"
     * the container does not hold would turn an app's clean skip into a
     * SecurityException. Dangerous ones stay runtime grants (the platform's
     * box), signature ones of other packages stay denied, as on a phone.
     */
    private static java.util.Set<String> installGrants(
            PackageManager base, ApplicationInfo archive, String[] requested, java.util.Set<String> own) {
        java.util.Set<String> granted = new java.util.HashSet<>();
        if (requested == null) {
            return granted;
        }
        for (String permission : requested) {
            if (own.contains(permission)
                    || archive != null
                            && archive.targetSdkVersion < android.os.Build.VERSION_CODES.M
                            && android.Manifest.permission.READ_PHONE_STATE.equals(permission)) {
                granted.add(permission);
                continue;
            }
            android.content.pm.PermissionInfo info;
            try {
                info = base.getPermissionInfo(permission, 0);
            } catch (NameNotFoundException | RuntimeException undefined) {
                // Nobody on this device defines it: a phone grants nothing.
                continue;
            }
            if (info != null
                    && info.getProtection() == android.content.pm.PermissionInfo.PROTECTION_NORMAL
                    && !"android".equals(info.packageName)) {
                granted.add(permission);
            }
        }
        return granted;
    }

    /** Whether the archive holds {@code permission} as a phone grants it at install (installGrants). */
    boolean grantedAtInstall(String permission) {
        return installGrants.contains(permission);
    }

    /**
     * The archive's application info with the container's identity: the guest
     * keeps its data directory and its package name, but sees the manifest it
     * was built with.
     *
     * The presentation fields (label, icon, theme, description) have to come
     * from the archive as well. They are resource ids, and a guest resolves
     * them against the archive's resource table; the container's ids point
     * into the container's table, where an archive's Context finds nothing.
     * An application that prints its own label during startup -- EA's
     * downloader does -- dies on a Resources$NotFoundException otherwise.
     */
    private ApplicationInfo merged(ApplicationInfo info, int flags) {
        if (info == null) {
            return null;
        }
        ApplicationInfo copy = new ApplicationInfo(info);
        if (archive != null) {
            if ((flags & PackageManager.GET_META_DATA) != 0 && archive.metaData != null) {
                copy.metaData = new Bundle(archive.metaData);
            }
            // The presentation fields and the source path are the archive's
            // resource table and the archive's file. Copying them onto a query
            // about another package makes the platform resolve that package's
            // ids against the archive: a colour of one table then shows up as
            // the application name of another.
            if (!archive.packageName.equals(info.packageName)) {
                return copy;
            }
            // The Application class, which Play services' dialogs print as the
            // application's name (the container's was dev.armbat.ArmbatApp).
            copy.name = archive.name;
            copy.className = archive.className;
            copy.labelRes = archive.labelRes;
            copy.nonLocalizedLabel = archive.nonLocalizedLabel;
            copy.icon = archive.icon;
            copy.logo = archive.logo;
            copy.banner = archive.banner;
            copy.descriptionRes = archive.descriptionRes;
            copy.theme = archive.theme;
            copy.sourceDir = archivePath;
            copy.publicSourceDir = archivePath;
            ApkSplits.INSTANCE.applyTo(copy, archivePath);
            if (nativeLibraryDir != null) {
                copy.nativeLibraryDir = nativeLibraryDir;
            }
        }
        return copy;
    }

    /**
     * Packages a device without Google services does not have. Guests probe for
     * the Play Store and for Play services to decide which store or licence path
     * to take; answering from the container's phone would hand them a billing
     * service they cannot use.
     *
     * The answer has to be the same everywhere the platform is asked about a
     * package: the package manager, the store binding, and the context a guest
     * builds for another package. The Google+ view an old game may bundle asks
     * for the Play services context to read its own icons and, when the context
     * exists but the icon does not, calls Resources.getDrawable(0) and takes the
     * process down with the exception.
     */
    private static final String[] ABSENT_PACKAGES = {
            "com.android.vending",
            "com.google.android.gms",
            "com.google.android.gsf",
            "com.google.android.gsf.login",
    };

    static boolean isAbsentPackage(String packageName) {
        for (String absent : ABSENT_PACKAGES) {
            if (absent.equals(packageName)) {
                return true;
            }
        }
        return false;
    }

    /**
     * The platform's NameNotFoundException for a package it does not have,
     * given for the absent packages wherever the platform would give it.
     */
    private static void requirePresent(String packageName) throws NameNotFoundException {
        if (isAbsentPackage(packageName)) {
            throw new NameNotFoundException(packageName + " is not installed");
        }
    }

    private static void requirePresent(android.content.ComponentName component) throws NameNotFoundException {
        if (component != null) {
            requirePresent(component.getPackageName());
        }
    }

    /** The package an intent names, by component or by package; null for an implicit one. */
    private static String namedPackage(android.content.Intent intent) {
        if (intent == null) {
            return null;
        }
        android.content.ComponentName component = intent.getComponent();
        return component != null ? component.getPackageName() : intent.getPackage();
    }

    private static String packageOf(android.content.pm.ResolveInfo info) {
        if (info.activityInfo != null) {
            return info.activityInfo.packageName;
        }
        if (info.serviceInfo != null) {
            return info.serviceInfo.packageName;
        }
        if (info.providerInfo != null) {
            return info.providerInfo.packageName;
        }
        return info.resolvePackageName;
    }

    /**
     * The platform's matches without the absent packages' components: on a
     * device without them, nothing of theirs matches. The container refuses
     * to bind them, so a guest must not find them first: Unibill binds only
     * when the query finds one billing service, and waits forever for a
     * connection the refused bind never makes. Firebase's instance-id code
     * looks for Play services' token receiver the same way and, finding it,
     * sends its token request there instead of failing with
     * MISSING_INSTANCEID_SERVICE.
     */
    private static java.util.List<android.content.pm.ResolveInfo> withoutAbsent(
            java.util.List<android.content.pm.ResolveInfo> found) {
        return withoutAbsent(found, GuestPackageManager::packageOf);
    }

    private static <T> java.util.List<T> withoutAbsent(
            java.util.List<T> found, java.util.function.Function<T, String> packageOf) {
        if (found == null) {
            return null;
        }
        java.util.List<T> answer = new java.util.ArrayList<>(found.size());
        for (T item : found) {
            if (item == null || !isAbsentPackage(packageOf.apply(item))) {
                answer.add(item);
            }
        }
        return answer;
    }

    /** [found] with the archive in the container's place; a phone's own install of the archive is not a second one. */
    private <T> java.util.List<T> asArchive(java.util.List<T> found,
            java.util.function.Function<T, String> packageOf, java.util.concurrent.Callable<T> own) {
        if (found == null || archive == null) {
            return found;
        }
        found.removeIf(item -> item != null && isArchivePackage(packageOf.apply(item)));
        for (int index = 0; index < found.size(); ++index) {
            if (found.get(index) != null && hostPackage.equals(packageOf.apply(found.get(index)))) {
                try {
                    found.set(index, own.call());
                } catch (Exception ignored) {
                    // The container's own entry stays when the archive's can not be made.
                }
            }
        }
        return found;
    }

    private android.content.pm.ActivityInfo explicitArchiveActivity(android.content.Intent intent,
                                                                int flags) {
        if (intent == null) {
            return null;
        }
        android.content.ComponentName component = intent.getComponent();
        return component != null ? archiveActivity(component, flags) : null;
    }

    /**
     * The package name the guest believes it has: the archive's, not the
     * container's. A game names its own activities with it when it builds a
     * ComponentName, so a query about "my activity" arrives with this package,
     * never with the container's.
     */
    private String guestPackage() {
        return archive != null ? archive.packageName : hostPackage;
    }

    /**
     * An activity the archive's manifest declares.
     *
     * A library asks the platform whether the host application declared the
     * component it needs -- AdMob refuses to show an ad until it finds its own
     * {@code com.google.ads.AdActivity} and checks its configChanges. The
     * archive is not installed, so the platform only knows the container's
     * activities; the answer has to come from the archive's manifest, under the
     * package name the guest believes it has.
     */
    private android.content.pm.ActivityInfo archiveActivity(android.content.ComponentName component,
                                                            int flags) {
        if (archive == null || archivePath == null || component == null
                || !guestPackage().equals(component.getPackageName())) {
            return null;
        }
        java.util.Map<String, android.content.pm.ActivityInfo> activities = archiveActivities;
        if (activities == null) {
            synchronized (this) {
                activities = archiveActivities;
                if (activities == null) {
                    activities = new java.util.HashMap<>();
                    try {
                        @SuppressWarnings("deprecation")
                        PackageInfo archived = base.getPackageArchiveInfo(
                                archivePath,
                                PackageManager.GET_ACTIVITIES | PackageManager.GET_META_DATA
                                        | PackageManager.MATCH_DISABLED_COMPONENTS);
                        if (archived != null && archived.activities != null) {
                            for (android.content.pm.ActivityInfo activity : archived.activities) {
                                activities.put(activity.name, activity);
                            }
                        }
                    } catch (RuntimeException ignored) {
                        // An archive the platform cannot parse declares nothing.
                    }
                    archiveActivities = activities;
                }
            }
        }
        android.content.pm.ActivityInfo found = activities.get(component.getClassName());
        if (found == null || !isSeen(found, flags)) {
            return null;
        }
        android.content.pm.ActivityInfo copy = new android.content.pm.ActivityInfo(found);
        copy.packageName = guestPackage();
        if ((flags & PackageManager.GET_META_DATA) == 0) {
            copy.metaData = null;
        }
        copy.applicationInfo = componentApplication(flags);
        return copy;
    }

    /** The application a component of the archive names: the one {@link #getApplicationInfo} answers. */
    private ApplicationInfo componentApplication(int flags) {
        try {
            return archiveApplicationInfo(flags);
        } catch (NameNotFoundException impossible) {
            return merged(archive, flags);
        }
    }

    /**
     * A service the archive's manifest declares, as the platform would describe
     * it for an installed package. GeckoView refuses to start unless its crash
     * handler is a declared service of the application ("Crash handler must be
     * registered as a service"), and it compares the service's process with its
     * own, so processName is never left empty: a service without
     * android:process runs in the package's process.
     */
    private android.content.pm.ServiceInfo archiveService(android.content.ComponentName component,
                                                         int flags) {
        if (archive == null || archivePath == null || component == null
                || !guestPackage().equals(component.getPackageName())) {
            return null;
        }
        java.util.Map<String, android.content.pm.ServiceInfo> services = archiveServices;
        if (services == null) {
            synchronized (this) {
                services = archiveServices;
                if (services == null) {
                    services = new java.util.HashMap<>();
                    try {
                        @SuppressWarnings("deprecation")
                        PackageInfo archived = base.getPackageArchiveInfo(
                                archivePath,
                                PackageManager.GET_SERVICES | PackageManager.GET_META_DATA
                                        | PackageManager.MATCH_DISABLED_COMPONENTS);
                        if (archived != null && archived.services != null) {
                            for (android.content.pm.ServiceInfo service : archived.services) {
                                services.put(service.name, service);
                            }
                        }
                    } catch (RuntimeException ignored) {
                        // An archive the platform cannot parse declares nothing.
                    }
                    archiveServices = services;
                }
            }
        }
        android.content.pm.ServiceInfo found = services.get(component.getClassName());
        if (found == null || !isSeen(found, flags)) {
            return null;
        }
        android.content.pm.ServiceInfo copy = new android.content.pm.ServiceInfo(found);
        copy.packageName = guestPackage();
        if (copy.processName == null) {
            copy.processName = guestPackage();
        }
        if ((flags & PackageManager.GET_META_DATA) == 0) {
            copy.metaData = null;
        }
        copy.applicationInfo = componentApplication(flags);
        return copy;
    }

    /**
     * The archive's services an implicit intent reaches, as the platform
     * resolves them for an installed package: by the intent filters the
     * manifest gives each service. An intent for another package reaches none
     * of them. GcmNetworkManager (YouTube) asks for its task action in its own
     * package and throws "There is no GcmTaskService component registered"
     * when nothing answers.
     */
    private java.util.List<android.content.pm.ResolveInfo> archiveServicesFor(android.content.Intent intent,
                                                                              int flags) {
        java.util.List<android.content.pm.ResolveInfo> answer = new java.util.ArrayList<>();
        if (intent == null || intent.getComponent() != null || archiveApkPath() == null) {
            return answer;
        }
        String target = intent.getPackage();
        if (target != null && !target.equals(guestPackage())) {
            return answer;
        }
        java.util.Map<String, java.util.List<android.content.IntentFilter>> filters = archiveServiceFilters;
        if (filters == null) {
            synchronized (this) {
                filters = archiveServiceFilters;
                if (filters == null) {
                    try {
                        filters = GuestReceivers.serviceFilters(archivePath, guestPackage());
                    } catch (RuntimeException error) {
                        // An archive the platform cannot parse declares nothing.
                        ArmbatLog.INSTANCE.w("Armbat", "services: manifest filters not read", error);
                        filters = java.util.Collections.emptyMap();
                    }
                    archiveServiceFilters = filters;
                }
            }
        }
        for (java.util.Map.Entry<String, java.util.List<android.content.IntentFilter>> entry : filters.entrySet()) {
            for (android.content.IntentFilter filter : entry.getValue()) {
                if (filter.match(intent.getAction(), intent.getType(), intent.getScheme(), intent.getData(),
                        intent.getCategories(), "Armbat") < 0) {
                    continue;
                }
                android.content.pm.ServiceInfo service = archiveService(
                        new android.content.ComponentName(guestPackage(), entry.getKey()), flags);
                if (service != null) {
                    android.content.pm.ResolveInfo resolved = new android.content.pm.ResolveInfo();
                    resolved.serviceInfo = service;
                    if ((flags & PackageManager.GET_RESOLVED_FILTER) != 0) {
                        resolved.filter = filter;
                    }
                    answer.add(resolved);
                }
                break;
            }
        }
        return answer;
    }

    /**
     * The archive's content providers in manifest order, as the platform
     * describes them for an installed package: packageName is the guest's,
     * processName is never empty (a provider without android:process lives in
     * the package's process), and metaData is kept, because FileProvider and
     * androidx.startup read their configuration from it.
     *
     * The archive is not installed, so the platform knows none of these; the
     * guest's providers are created by GuestProviders from this list, and a
     * provider that checks its own declaration (androidx.startup asks
     * getProviderInfo for its InitializationProvider's meta-data before it
     * starts WorkManager) is answered from it as well.
     */
    java.util.List<android.content.pm.ProviderInfo> archiveProviders() {
        if (archive == null || archivePath == null) {
            return java.util.Collections.emptyList();
        }
        java.util.List<android.content.pm.ProviderInfo> providers = archiveProviderList;
        if (providers == null) {
            synchronized (this) {
                providers = archiveProviderList;
                if (providers == null) {
                    providers = new java.util.ArrayList<>();
                    try {
                        @SuppressWarnings("deprecation")
                        PackageInfo archived = base.getPackageArchiveInfo(
                                archivePath,
                                PackageManager.GET_PROVIDERS | PackageManager.GET_META_DATA
                                        | PackageManager.GET_URI_PERMISSION_PATTERNS
                                        | PackageManager.MATCH_DISABLED_COMPONENTS);
                        if (archived != null && archived.providers != null) {
                            for (android.content.pm.ProviderInfo provider : archived.providers) {
                                android.content.pm.ProviderInfo copy =
                                        new android.content.pm.ProviderInfo(provider);
                                copy.packageName = guestPackage();
                                if (copy.processName == null) {
                                    copy.processName = guestPackage();
                                }
                                copy.applicationInfo = componentApplication(PackageManager.GET_META_DATA);
                                providers.add(copy);
                            }
                        }
                    } catch (RuntimeException ignored) {
                        // An archive the platform cannot parse declares nothing.
                    }
                    providers = java.util.Collections.unmodifiableList(providers);
                    archiveProviderList = providers;
                }
            }
        }
        return providers;
    }

    /**
     * The archive's manifest receivers as the platform parses them: process
     * expanded (never empty), enabled, exported and permission resolved, even
     * where the manifest writes them as resource references (WorkManager's
     * receivers take android:enabled from @bool resources). GuestReceivers
     * reads the intent filters, which PackageInfo drops, from the manifest.
     */
    java.util.List<android.content.pm.ActivityInfo> archiveReceivers() {
        if (archive == null || archivePath == null) {
            return java.util.Collections.emptyList();
        }
        java.util.List<android.content.pm.ActivityInfo> receivers = archiveReceiverList;
        if (receivers == null) {
            synchronized (this) {
                receivers = archiveReceiverList;
                if (receivers == null) {
                    receivers = new java.util.ArrayList<>();
                    try {
                        @SuppressWarnings("deprecation")
                        PackageInfo archived = base.getPackageArchiveInfo(
                                archivePath, PackageManager.GET_RECEIVERS | PackageManager.GET_META_DATA
                                        | PackageManager.MATCH_DISABLED_COMPONENTS);
                        if (archived != null && archived.receivers != null) {
                            for (android.content.pm.ActivityInfo receiver : archived.receivers) {
                                android.content.pm.ActivityInfo copy = new android.content.pm.ActivityInfo(receiver);
                                copy.packageName = guestPackage();
                                if (copy.processName == null) {
                                    copy.processName = guestPackage();
                                }
                                receivers.add(copy);
                            }
                        }
                    } catch (RuntimeException ignored) {
                        // An archive the platform cannot parse declares nothing.
                    }
                    receivers = java.util.Collections.unmodifiableList(receivers);
                    archiveReceiverList = receivers;
                }
            }
        }
        return receivers;
    }

    /** One of {@link #archiveReceivers()} by name, as a query with [flags] sees it. */
    private android.content.pm.ActivityInfo archiveReceiver(android.content.ComponentName component, int flags) {
        if (component == null || !guestPackage().equals(component.getPackageName())) {
            return null;
        }
        for (android.content.pm.ActivityInfo receiver : archiveReceivers()) {
            if (receiver.name.equals(component.getClassName()) && isSeen(receiver, flags)) {
                android.content.pm.ActivityInfo copy = new android.content.pm.ActivityInfo(receiver);
                copy.applicationInfo =
                        merged(receiver.applicationInfo != null ? receiver.applicationInfo : archive, flags);
                if ((flags & PackageManager.GET_META_DATA) == 0) {
                    copy.metaData = null;
                }
                return copy;
            }
        }
        return null;
    }

    /**
     * The archive's receivers an intent without a class reaches, as the
     * platform finds an installed package's: each once, by the first of its
     * intent filters that takes the intent, the highest priority first and
     * then in manifest order. Fiksu (Batman: Arkham Origins) looks for the
     * receiver of INSTALL_REFERRER in its own package and throws unless it
     * finds exactly its own.
     */
    private java.util.List<android.content.pm.ResolveInfo> archiveReceiversFor(android.content.Intent intent,
                                                                               int flags) {
        java.util.List<android.content.pm.ResolveInfo> answer = new java.util.ArrayList<>();
        if (intent == null || intent.getComponent() != null || archiveReceivers().isEmpty()) {
            return answer;
        }
        // Without a package the platform looks receivers up by what the intent
        // says, so one that says nothing finds none; in a package it asks every filter.
        if (intent.getPackage() != null ? !isArchivePackage(intent.getPackage())
                : intent.getAction() == null && intent.getType() == null && intent.getScheme() == null) {
            return answer;
        }
        java.util.Map<String, java.util.List<android.content.IntentFilter>> filters = archiveReceiverFilters;
        if (filters == null) {
            synchronized (this) {
                filters = archiveReceiverFilters;
                if (filters == null) {
                    try {
                        filters = GuestReceivers.receiverFilters(archivePath, guestPackage());
                    } catch (RuntimeException error) {
                        // An archive the platform cannot parse declares nothing.
                        ArmbatLog.INSTANCE.w("Armbat", "receivers: manifest filters not read for a query", error);
                        filters = java.util.Collections.emptyMap();
                    }
                    archiveReceiverFilters = filters;
                }
            }
        }
        for (android.content.pm.ActivityInfo declared : archiveReceivers()) {
            for (android.content.IntentFilter filter
                    : filters.getOrDefault(declared.name, java.util.Collections.emptyList())) {
                int match = filter.match(intent.getAction(), intent.getType(), intent.getScheme(), intent.getData(),
                        intent.getCategories(), "Armbat");
                boolean isDefault = filter.hasCategory(android.content.Intent.CATEGORY_DEFAULT);
                if (match < 0 || (flags & PackageManager.MATCH_DEFAULT_ONLY) != 0 && !isDefault) {
                    continue;
                }
                android.content.pm.ActivityInfo receiver = archiveReceiver(
                        new android.content.ComponentName(guestPackage(), declared.name), flags);
                if (receiver != null) {
                    android.content.pm.ResolveInfo resolved = new android.content.pm.ResolveInfo();
                    resolved.activityInfo = receiver;
                    resolved.priority = filter.getPriority();
                    resolved.match = match;
                    resolved.isDefault = isDefault;
                    if ((flags & PackageManager.GET_RESOLVED_FILTER) != 0) {
                        resolved.filter = filter;
                    }
                    answer.add(resolved);
                }
                break;
            }
        }
        answer.sort(BY_PRIORITY);
        return answer;
    }

    private static final java.util.Comparator<android.content.pm.ResolveInfo> BY_PRIORITY =
            (first, second) -> Integer.compare(second.priority, first.priority);

    /** The archive's base APK, or null when this manager answers for no archive. */
    String archiveApkPath() {
        return archive != null ? archivePath : null;
    }

    /** One of {@link #archiveProviders()} as a query with [flags] sees it. */
    private static android.content.pm.ProviderInfo asQueried(android.content.pm.ProviderInfo provider,
                                                             int flags) {
        android.content.pm.ProviderInfo copy = new android.content.pm.ProviderInfo(provider);
        if ((flags & PackageManager.GET_META_DATA) == 0) {
            copy.metaData = null;
        }
        return copy;
    }

    private android.content.pm.ProviderInfo archiveProvider(android.content.ComponentName component,
                                                            int flags) {
        if (component == null || !guestPackage().equals(component.getPackageName())) {
            return null;
        }
        for (android.content.pm.ProviderInfo provider : archiveProviders()) {
            if (provider.name.equals(component.getClassName()) && isSeen(provider, flags)) {
                return asQueried(provider, flags);
            }
        }
        return null;
    }

    /** The archive's provider that serves [authority]; a declaration may list several, split by ';'. */
    private android.content.pm.ProviderInfo archiveProviderFor(String authority, int flags) {
        if (authority == null) {
            return null;
        }
        for (android.content.pm.ProviderInfo provider : archiveProviders()) {
            if (provider.authority == null || !isSeen(provider, flags)) {
                continue;
            }
            for (String declared : provider.authority.split(";")) {
                if (declared.trim().equals(authority)) {
                    return asQueried(provider, flags);
                }
            }
        }
        return null;
    }

    /**
     * Whether a query names the archive's own package, the name its manifest
     * declares.
     */
    private boolean isArchivePackage(String packageName) {
        return archive != null && packageName != null && packageName.equals(archive.packageName);
    }

    /** What the guest set on its own components: the platform has no record of an archive's and throws for them. */
    private final GuestComponentStates componentStates;

    private void setArchiveComponentState(android.content.ComponentName component, int state) {
        switch (state) {
            case COMPONENT_ENABLED_STATE_DEFAULT:
            case COMPONENT_ENABLED_STATE_ENABLED:
            case COMPONENT_ENABLED_STATE_DISABLED:
                componentStates.set(component.getClassName(), state);
                break;
            case COMPONENT_ENABLED_STATE_DISABLED_USER:
            case COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED:
                // For whole packages only: the platform logs it and changes nothing.
                break;
            default:
                throw new IllegalArgumentException("Invalid new component state: " + state);
        }
    }

    /** Whether a query with [flags] sees a component the archive declares: what the guest set decides, then the manifest. */
    private boolean isSeen(android.content.pm.ComponentInfo component, int flags) {
        if ((flags & PackageManager.MATCH_DISABLED_COMPONENTS) != 0) {
            return true;
        }
        int state = componentStates.get(component.name);
        return state == COMPONENT_ENABLED_STATE_DEFAULT ? component.enabled : state == COMPONENT_ENABLED_STATE_ENABLED;
    }

    private <T extends android.content.pm.ComponentInfo> T[] seen(T[] declared, int flags) {
        if (declared == null) {
            return null;
        }
        return java.util.Arrays.stream(declared).filter(component -> isSeen(component, flags))
                .toArray(length -> java.util.Arrays.copyOf(declared, length));
    }

    private boolean namesArchiveComponent(android.content.Intent intent) {
        return intent != null && intent.getComponent() != null
                && isArchivePackage(intent.getComponent().getPackageName());
    }

    /** The archive alone knows its components; a phone's own install of the same package does not answer for it. */
    private void requireNotArchive(android.content.ComponentName component) throws NameNotFoundException {
        if (component != null && isArchivePackage(component.getPackageName())) {
            throw new NameNotFoundException(component.toString());
        }
    }

    /**
     * The ApplicationInfo flags an application's manifest decides. The guest
     * gets the archive's, the rest (installed, stopped, system, storage) describe
     * the container that is actually installed. The debug container is
     * debuggable and a game is not: AppLovin MAX reads FLAG_DEBUGGABLE and puts
     * its developer-only "Review Integration Errors" prompt over the game.
     */
    private static final int MANIFEST_FLAGS = ApplicationInfo.FLAG_DEBUGGABLE
            | ApplicationInfo.FLAG_TEST_ONLY
            | ApplicationInfo.FLAG_HAS_CODE
            | ApplicationInfo.FLAG_ALLOW_TASK_REPARENTING
            | ApplicationInfo.FLAG_ALLOW_CLEAR_USER_DATA
            | ApplicationInfo.FLAG_ALLOW_BACKUP
            | ApplicationInfo.FLAG_KILL_AFTER_RESTORE
            | ApplicationInfo.FLAG_RESTORE_ANY_VERSION
            | ApplicationInfo.FLAG_FULL_BACKUP_ONLY
            | ApplicationInfo.FLAG_LARGE_HEAP
            | ApplicationInfo.FLAG_VM_SAFE_MODE
            | ApplicationInfo.FLAG_SUPPORTS_RTL
            | ApplicationInfo.FLAG_USES_CLEARTEXT_TRAFFIC
            | ApplicationInfo.FLAG_EXTRACT_NATIVE_LIBS;

    static int guestFlags(int installed, int archive) {
        return (installed & ~MANIFEST_FLAGS) | (archive & MANIFEST_FLAGS);
    }

    /**
     * The archive as the installed package it believes it is: its own manifest
     * entry, its paths, and the identity of the process that runs it.
     */
    private ApplicationInfo archiveApplicationInfo(int flags)
            throws NameNotFoundException {
        ApplicationInfo copy = new ApplicationInfo(archive);
        ApplicationInfo installed = base.getApplicationInfo(hostPackage, flags);
        copy.uid = installed.uid;
        // The guest's private storage is its own tree (GuestPrivateStorage),
        // the folder native code reaches through /data/data/<package> too.
        copy.dataDir = GuestStorage.INSTANCE.dataDir(archive.packageName).getAbsolutePath();
        copy.flags = guestFlags(installed.flags, archive.flags);
        copy.sourceDir = archivePath;
        copy.publicSourceDir = archivePath;
        ApkSplits.INSTANCE.applyTo(copy, archivePath);
        if (nativeLibraryDir != null) {
            copy.nativeLibraryDir = nativeLibraryDir;
        }
        if ((flags & PackageManager.GET_META_DATA) == 0) {
            copy.metaData = null;
        }
        return copy;
    }

    @Override
    public ApplicationInfo getApplicationInfo(String packageName, int flags)
            throws NameNotFoundException {
        if (isAbsentPackage(packageName)) {
            throw new NameNotFoundException(packageName + " is not installed");
        }
        if (isArchivePackage(packageName)) {
            return archiveApplicationInfo(flags);
        }
        return merged(base.getApplicationInfo(packageName, flags), flags);
    }

    @Override
    public PackageInfo getPackageInfo(String packageName, int flags)
            throws NameNotFoundException {
        if (isAbsentPackage(packageName)) {
            throw new NameNotFoundException(packageName + " is not installed");
        }
        if (isArchivePackage(packageName)) {
            PackageInfo info = base.getPackageInfo(hostPackage, flags);
            info.packageName = packageName;
            info.applicationInfo = archiveApplicationInfo(flags);
            // The installed splits are the archive's: Play Core lists the
            // install-time asset packs a split install has from these names.
            info.splitNames = info.applicationInfo.splitNames;
            info.splitRevisionCodes = info.splitNames != null ? new int[info.splitNames.length] : null;
            // The version is the archive's, not the container's: a guest reads
            // it to decide which of its own code paths to take.
            PackageInfo archived = null;
            try {
                // Signers come from one cached parse below: verifying the
                // signature digests a whole archive, a gigabyte for some games.
                archived = base.getPackageArchiveInfo(archivePath,
                        (flags & ~SIGNER_FLAGS) | PackageManager.MATCH_DISABLED_COMPONENTS);
            } catch (RuntimeException ignored) {
                // An archive the platform cannot parse keeps the container's answer.
            }
            if (archived != null) {
                // Both halves: getLongVersionCode adds versionCodeMajor, which
                // would otherwise stay the container's.
                info.setLongVersionCode(archived.getLongVersionCode());
                info.versionName = archived.versionName;
                // The components a caller asked about are the archive's, not the
                // container's. The platform answers with the container's own
                // manifest, which declares a startup provider and the launcher
                // activity; a guest that validates a provider or enumerates its
                // own components would see those instead of its own entries.
                if ((flags & PackageManager.GET_ACTIVITIES) != 0) {
                    info.activities = seen(archived.activities, flags);
                }
                if ((flags & PackageManager.GET_RECEIVERS) != 0) {
                    info.receivers = seen(archived.receivers, flags);
                }
                if ((flags & PackageManager.GET_SERVICES) != 0) {
                    info.services = seen(archived.services, flags);
                }
                if ((flags & PackageManager.GET_PROVIDERS) != 0) {
                    info.providers = seen(archived.providers, flags);
                }
            }
            // The signers are the archive's own certificates, as the platform
            // reads them from an installed APK. The container's would tell a
            // game that checks its own signature (73 of the 97 top-50 sets read
            // Signature.toByteArray) that it was re-signed. An archive the
            // platform cannot verify has no signer to show.
            if ((flags & SIGNER_FLAGS) != 0) {
                PackageInfo signed = archiveSigned();
                if ((flags & PackageManager.GET_SIGNATURES) != 0) {
                    info.signatures = signed.signatures != null ? signed.signatures.clone() : null;
                }
                if ((flags & PackageManager.GET_SIGNING_CERTIFICATES) != 0) {
                    info.signingInfo = signed.signingInfo;
                }
            }
            if (requestedPermissions != null) {
                info.requestedPermissions = requestedPermissions.clone();
                info.requestedPermissionsFlags = grantedFlags(requestedPermissions);
            }
            return info;
        }
        PackageInfo info = base.getPackageInfo(packageName, flags);
        if (info != null && archive != null) {
            info.applicationInfo = merged(info.applicationInfo, flags);
        }
        return info;
    }

    /**
     * The flags of the archive's permissions as this process holds them: a
     * normal permission is granted at install, a runtime one only after the
     * container asked for it before the guest started.
     */
    private int[] grantedFlags(String[] permissions) {
        int[] granted = new int[permissions.length];
        for (int index = 0; index < permissions.length; ++index) {
            if (checkPermission(permissions[index], archive.packageName) == PackageManager.PERMISSION_GRANTED) {
                granted[index] = PackageInfo.REQUESTED_PERMISSION_GRANTED;
            }
        }
        return granted;
    }

    @Override
    public void addPackageToPreferred(java.lang.String arg0) {
        base.addPackageToPreferred(arg0);
    }

    @Override
    public boolean addPermission(android.content.pm.PermissionInfo arg0) {
        return base.addPermission(arg0);
    }

    @Override
    public boolean addPermissionAsync(android.content.pm.PermissionInfo arg0) {
        return base.addPermissionAsync(arg0);
    }

    @Override
    public void addPreferredActivity(android.content.IntentFilter arg0, int arg1, android.content.ComponentName[] arg2, android.content.ComponentName arg3) {
        base.addPreferredActivity(arg0, arg1, arg2, arg3);
    }

    @Override
    public boolean canRequestPackageInstalls() {
        return base.canRequestPackageInstalls();
    }

    @Override
    public java.lang.String[] canonicalToCurrentPackageNames(java.lang.String[] arg0) {
        return base.canonicalToCurrentPackageNames(arg0);
    }

    @Override
    public int checkPermission(java.lang.String arg0, java.lang.String arg1) {
        if (holdsLegacyStorage(arg0, arg1)) {
            return PackageManager.PERMISSION_GRANTED;
        }
        // Firebase asks whether Play services holds the C2DM send permission
        // before it sends a token request there; a package that is not
        // installed holds nothing.
        if (isAbsentPackage(arg1)) {
            return PackageManager.PERMISSION_DENIED;
        }
        // The archive is not installed, so the platform denies everything for
        // its name (or answers for an installed copy of it). Ad SDKs ask this
        // way before they use the network: Google Mobile Ads in Hill Climb
        // Racing showed "Missing internet permission". This process holds what
        // the archive asks for, so the archive's own manifest decides.
        if (isArchivePackage(arg1) && requestedPermissions != null) {
            if (!requests(arg0)) {
                return PackageManager.PERMISSION_DENIED;
            }
            return grantedAtInstall(arg0)
                    ? PackageManager.PERMISSION_GRANTED
                    : base.checkPermission(arg0, hostPackage);
        }
        return base.checkPermission(arg0, arg1);
    }

    /** Whether the archive's manifest asks for {@code permission}; true while the manifest is not known. */
    boolean mayHold(String permission) {
        return archive == null || requestedPermissions == null || requests(permission);
    }

    private boolean requests(String permission) {
        for (String requested : requestedPermissions) {
            if (requested.equals(permission)) {
                return true;
            }
        }
        return false;
    }

    /**
     * Whether a permission that the platform no longer grants is nevertheless
     * satisfied here.
     *
     * READ/WRITE_EXTERNAL_STORAGE cannot be held by an application on a current
     * platform: the permission is capped by target SDK and the platform answers
     * "denied" no matter what the user chose. An archive of the Android 4 era
     * asks for it before it starts its engine and stops at its own "grant the
     * permission" screen otherwise, so the guest has to see the access it
     * actually has. The guest's external storage is the container's tree
     * (GuestEnvironment), and it can read and write all of it whenever the tree
     * is usable: with "all files access" or on a debug build's private tree
     * (GuestStorage.isAvailable, the same answer as
     * GuestLauncher.grantedByAllFiles and the guest's
     * Environment.isExternalStorageManager).
     */
    private boolean holdsLegacyStorage(String permission, String packageName) {
        // Only the storage permissions all files access covers, the same set
        // as GuestLauncher.STORAGE_FROM_ALL_FILES for Context.checkPermission:
        // any other one keeps its own answer (this used to answer every
        // permission "granted" under all files access, so an archive saw a
        // camera or location grant it never had).
        if (!android.Manifest.permission.READ_EXTERNAL_STORAGE.equals(permission)
                && !android.Manifest.permission.WRITE_EXTERNAL_STORAGE.equals(permission)
                && !android.Manifest.permission.ACCESS_MEDIA_LOCATION.equals(permission)
                && !android.Manifest.permission.READ_MEDIA_AUDIO.equals(permission)
                && !android.Manifest.permission.READ_MEDIA_VIDEO.equals(permission)
                && !android.Manifest.permission.READ_MEDIA_IMAGES.equals(permission)
                && !android.Manifest.permission.READ_MEDIA_VISUAL_USER_SELECTED.equals(permission)) {
            return false;
        }
        // The guest asks for its own package, which is the archive's name; the
        // container's name is accepted as well because some libraries query the
        // process they run in.
        if (!isArchivePackage(packageName) && !hostPackage.equals(packageName)) {
            return false;
        }
        return GuestStorage.INSTANCE.isAvailable();
    }

    /**
     * The rationale query is abstract on the platform's PackageManager but
     * hidden from the public SDK, so this wrapper compiled against the SDK has
     * no slot for it: every Activity.shouldShowRequestPermissionRationale call
     * from a guest dies with AbstractMethodError. Ask the platform through
     * reflection when the hidden API is reachable, and answer "nothing to
     * explain" otherwise -- the guest goes on to request the permission, which
     * is the branch its own code takes for a first request anyway.
     */
    public boolean shouldShowRequestPermissionRationale(String permission) {
        try {
            java.lang.reflect.Method method = PackageManager.class.getMethod(
                    "shouldShowRequestPermissionRationale", String.class);
            Object answer = method.invoke(base, permission);
            return answer instanceof Boolean && (Boolean) answer;
        } catch (ReflectiveOperationException | RuntimeException unreachable) {
            return false;
        }
    }

    /**
     * The permission controller's package is a system API whose default body
     * throws "Not implemented. Must override in a subclass". Every runtime
     * permission request goes through it (Activity and Fragment
     * requestPermissions build their intent with it), so a guest that asks
     * for a permission -- Unity's permission fragment does at startup -- died
     * there. Ask the platform through reflection when the hidden API is
     * reachable; otherwise name the package that answers the request intent,
     * or none, which leaves the intent implicit.
     */
    public String getPermissionControllerPackageName() {
        try {
            java.lang.reflect.Method method =
                    PackageManager.class.getMethod("getPermissionControllerPackageName");
            Object answer = method.invoke(base);
            if (answer instanceof String) {
                return (String) answer;
            }
        } catch (ReflectiveOperationException | RuntimeException unreachable) {
            // Hidden API blocked: resolve the request intent instead.
        }
        try {
            android.content.pm.ResolveInfo info = base.resolveActivity(
                    new android.content.Intent("android.content.pm.action.REQUEST_PERMISSIONS"),
                    PackageManager.MATCH_SYSTEM_ONLY);
            if (info != null && info.activityInfo != null) {
                return info.activityInfo.packageName;
            }
        } catch (RuntimeException ignored) {
            // No answer: the intent stays implicit.
        }
        return null;
    }

    @Override
    public int checkSignatures(int arg0, int arg1) {
        int own = android.os.Process.myUid();
        if (archive != null && (arg0 == own || arg1 == own)) {
            return checkSignatures(packageOfUid(arg0), packageOfUid(arg1));
        }
        return base.checkSignatures(arg0, arg1);
    }

    @Override
    public int checkSignatures(java.lang.String arg0, java.lang.String arg1) {
        if (isAbsentPackage(arg0) || isAbsentPackage(arg1)) {
            return SIGNATURE_UNKNOWN_PACKAGE;
        }
        if (isArchivePackage(arg0) || isArchivePackage(arg1)) {
            if (arg0.equals(arg1)) {
                return SIGNATURE_MATCH;
            }
            try {
                return compareSigners(signingInfo(arg0), signingInfo(arg1));
            } catch (NameNotFoundException missing) {
                return SIGNATURE_UNKNOWN_PACKAGE;
            }
        }
        return base.checkSignatures(arg0, arg1);
    }

    /** A package that has the uid; packages that share one are signed alike. */
    private String packageOfUid(int uid) {
        String[] packages = getPackagesForUid(uid);
        if (packages == null || packages.length == 0) {
            return "";
        }
        return uid == android.os.Process.myUid() ? archive.packageName : packages[0];
    }

    private android.content.pm.SigningInfo signingInfo(String packageName) throws NameNotFoundException {
        return isArchivePackage(packageName) ? archiveSigned().signingInfo
                : base.getPackageInfo(packageName, PackageManager.GET_SIGNING_CERTIFICATES).signingInfo;
    }

    /** The platform's rule: the current signers match, or else the oldest ones of a package that changed its key. */
    private static int compareSigners(android.content.pm.SigningInfo first, android.content.pm.SigningInfo second) {
        if (first == null) {
            return second == null ? SIGNATURE_NEITHER_SIGNED : SIGNATURE_FIRST_NOT_SIGNED;
        }
        if (second == null) {
            return SIGNATURE_SECOND_NOT_SIGNED;
        }
        return signers(first, false).equals(signers(second, false))
                || signers(first, true).equals(signers(second, true)) ? SIGNATURE_MATCH : SIGNATURE_NO_MATCH;
    }

    private static java.util.Set<android.content.pm.Signature> signers(android.content.pm.SigningInfo info, boolean oldest) {
        return oldest && info.hasPastSigningCertificates()
                ? java.util.Collections.singleton(info.getSigningCertificateHistory()[0])
                : new java.util.HashSet<>(java.util.Arrays.asList(info.getApkContentsSigners()));
    }

    @Override
    public void clearInstantAppCookie() {
        base.clearInstantAppCookie();
    }

    @Override
    public void clearPackagePreferredActivities(java.lang.String arg0) {
        base.clearPackagePreferredActivities(arg0);
    }

    @Override
    public java.lang.String[] currentToCanonicalPackageNames(java.lang.String[] arg0) {
        return base.currentToCanonicalPackageNames(arg0);
    }

    @Override
    public void extendVerificationTimeout(int arg0, int arg1, long arg2) {
        base.extendVerificationTimeout(arg0, arg1, arg2);
    }

    @Override
    public android.graphics.drawable.Drawable getActivityBanner(android.content.ComponentName arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        return base.getActivityBanner(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getActivityBanner(android.content.Intent arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(namedPackage(arg0));
        return base.getActivityBanner(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getActivityIcon(android.content.ComponentName arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        return base.getActivityIcon(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getActivityIcon(android.content.Intent arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(namedPackage(arg0));
        return base.getActivityIcon(arg0);
    }

    @Override
    public android.content.pm.ActivityInfo getActivityInfo(android.content.ComponentName arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        android.content.pm.ActivityInfo declared = archiveActivity(arg0, arg1);
        if (declared != null) {
            return declared;
        }
        requirePresent(arg0);
        requireNotArchive(arg0);
        return base.getActivityInfo(arg0, arg1);
    }

    @Override
    public android.graphics.drawable.Drawable getActivityLogo(android.content.ComponentName arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        return base.getActivityLogo(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getActivityLogo(android.content.Intent arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(namedPackage(arg0));
        return base.getActivityLogo(arg0);
    }

    @Override
    public java.util.List<android.content.pm.PermissionGroupInfo> getAllPermissionGroups(int arg0) {
        return base.getAllPermissionGroups(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getApplicationBanner(android.content.pm.ApplicationInfo arg0) {
        return base.getApplicationBanner(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getApplicationBanner(java.lang.String arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        if (isArchivePackage(arg0)) {
            return getApplicationBanner(getApplicationInfo(arg0, 0));
        }
        return base.getApplicationBanner(arg0);
    }

    @Override
    public int getApplicationEnabledSetting(java.lang.String arg0) {
        // The archive is not installed; its enabled state is the default one.
        if (isArchivePackage(arg0)) {
            return COMPONENT_ENABLED_STATE_DEFAULT;
        }
        if (isAbsentPackage(arg0)) {
            throw new IllegalArgumentException("Unknown package: " + arg0);
        }
        return base.getApplicationEnabledSetting(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getApplicationIcon(android.content.pm.ApplicationInfo arg0) {
        return base.getApplicationIcon(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getApplicationIcon(java.lang.String arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        if (isArchivePackage(arg0)) {
            return getApplicationIcon(getApplicationInfo(arg0, 0));
        }
        return base.getApplicationIcon(arg0);
    }

    @Override
    public java.lang.CharSequence getApplicationLabel(android.content.pm.ApplicationInfo arg0) {
        return base.getApplicationLabel(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getApplicationLogo(android.content.pm.ApplicationInfo arg0) {
        return base.getApplicationLogo(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getApplicationLogo(java.lang.String arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        if (isArchivePackage(arg0)) {
            return getApplicationLogo(getApplicationInfo(arg0, 0));
        }
        return base.getApplicationLogo(arg0);
    }

    @Override
    public android.content.pm.ChangedPackages getChangedPackages(int arg0) {
        return base.getChangedPackages(arg0);
    }

    @Override
    public int getComponentEnabledSetting(android.content.ComponentName arg0) {
        if (arg0 != null && isArchivePackage(arg0.getPackageName())) {
            return componentStates.get(arg0.getClassName());
        }
        if (arg0 != null && isAbsentPackage(arg0.getPackageName())) {
            throw new IllegalArgumentException("Unknown component: " + arg0);
        }
        return base.getComponentEnabledSetting(arg0);
    }

    @Override
    public android.graphics.drawable.Drawable getDefaultActivityIcon() {
        return base.getDefaultActivityIcon();
    }

    @Override
    public android.graphics.drawable.Drawable getDrawable(java.lang.String arg0, int arg1, android.content.pm.ApplicationInfo arg2) {
        return isAbsentPackage(arg0) ? null : base.getDrawable(arg0, arg1, arg2);
    }

    @Override
    public java.util.List<android.content.pm.ApplicationInfo> getInstalledApplications(int arg0) {
        return asArchive(withoutAbsent(base.getInstalledApplications(arg0), info -> info.packageName),
                info -> info.packageName, () -> getApplicationInfo(archive.packageName, arg0));
    }

    @Override
    public java.util.List<android.content.pm.PackageInfo> getInstalledPackages(int arg0) {
        return asArchive(withoutAbsent(base.getInstalledPackages(arg0), info -> info.packageName),
                info -> info.packageName, () -> getPackageInfo(archive.packageName, arg0));
    }

    @Override
    public java.lang.String getInstallerPackageName(java.lang.String arg0) {
        // An archive is not installed, so the platform has never heard of the
        // guest's package and answers with an IllegalArgumentException. The
        // callers are the analytics and ad SDKs a game starts with, and they do
        // not catch it: Gameloft's GoogleAnalyticsTracker takes the activity
        // down from onStart. A package installed from outside a store has no
        // installer, which is the answer the platform itself gives, and the one
        // every caller already handles.
        if (isArchivePackage(arg0)) {
            return null;
        }
        if (isAbsentPackage(arg0)) {
            throw new IllegalArgumentException("Unknown package: " + arg0);
        }
        return base.getInstallerPackageName(arg0);
    }

    @Override
    public byte[] getInstantAppCookie() {
        return base.getInstantAppCookie();
    }

    @Override
    public int getInstantAppCookieMaxBytes() {
        return base.getInstantAppCookieMaxBytes();
    }

    @Override
    public android.content.pm.InstrumentationInfo getInstrumentationInfo(android.content.ComponentName arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        return base.getInstrumentationInfo(arg0, arg1);
    }

    @Override
    public android.content.Intent getLaunchIntentForPackage(java.lang.String arg0) {
        if (isArchivePackage(arg0)) {
            return archiveLaunchIntent();
        }
        return isAbsentPackage(arg0) ? null : base.getLaunchIntentForPackage(arg0);
    }

    private volatile String archiveLauncher;

    /**
     * What the platform answers for an installed package: MAIN/LAUNCHER, the
     * package set, a new task, and the launcher activity named. Games restart
     * themselves with it after a download or a language change; the platform
     * has no launcher for an archive it never installed and answers null.
     */
    private android.content.Intent archiveLaunchIntent() {
        String launcher = archiveLauncher;
        if (launcher == null) {
            try (java.util.zip.ZipFile zip = new java.util.zip.ZipFile(archivePath)) {
                java.util.zip.ZipEntry entry = zip.getEntry(ApkManifest.FILE);
                if (entry != null) {
                    try (java.io.InputStream in = zip.getInputStream(entry)) {
                        launcher = ApkManifest.INSTANCE.launcherActivity(in.readAllBytes());
                    }
                }
            } catch (java.io.IOException ignored) {
                // An archive that cannot be read has no launcher to name.
            }
            launcher = launcher != null ? launcher : "";
            archiveLauncher = launcher;
        }
        if (launcher.isEmpty()) {
            return null;
        }
        String packageName = archive.packageName;
        return new android.content.Intent(android.content.Intent.ACTION_MAIN)
                .addCategory(android.content.Intent.CATEGORY_LAUNCHER)
                .setPackage(packageName)
                .setFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)
                .setClassName(packageName, launcher);
    }

    @Override
    public android.content.Intent getLeanbackLaunchIntentForPackage(java.lang.String arg0) {
        return isAbsentPackage(arg0) ? null : base.getLeanbackLaunchIntentForPackage(arg0);
    }

    @Override
    public java.lang.String getNameForUid(int arg0) {
        // A uid with nothing but absent packages is nobody's.
        if (getPackagesForUid(arg0) == null) {
            return null;
        }
        String name = base.getNameForUid(arg0);
        return archive != null && hostPackage.equals(name) ? archive.packageName : name;
    }

    @Override
    public int[] getPackageGids(java.lang.String arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        return base.getPackageGids(installed(arg0));
    }

    @Override
    public int[] getPackageGids(java.lang.String arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        return base.getPackageGids(installed(arg0), arg1);
    }

    @Override
    public android.content.pm.PackageInfo getPackageInfo(android.content.pm.VersionedPackage arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0 != null ? arg0.getPackageName() : null);
        if (isArchivePackage(arg0.getPackageName())) {
            return getPackageInfo(arg0.getPackageName(), arg1);
        }
        return base.getPackageInfo(arg0, arg1);
    }

    @Override
    public android.content.pm.PackageInstaller getPackageInstaller() {
        return base.getPackageInstaller();
    }

    @Override
    public int getPackageUid(java.lang.String arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        // The archive runs as the container's uid, as its own package would.
        return base.getPackageUid(installed(arg0), arg1);
    }

    @Override
    public java.lang.String[] getPackagesForUid(int arg0) {
        java.lang.String[] found = base.getPackagesForUid(arg0);
        if (found == null) {
            return null;
        }
        // The guest runs as the container's uid, so on that uid the package
        // is the guest's: SDKs read getPackagesForUid(myUid()) as "who am I"
        // and key their state or a provider check on the answer.
        java.util.List<java.lang.String> kept = new java.util.ArrayList<>();
        for (java.lang.String name : found) {
            if (archive != null && name.equals(hostPackage)) {
                kept.add(archive.packageName);
            } else if (!isAbsentPackage(name)) {
                kept.add(name);
            }
        }
        return kept.isEmpty() ? null : kept.toArray(new java.lang.String[0]);
    }

    @Override
    public java.util.List<android.content.pm.PackageInfo> getPackagesHoldingPermissions(java.lang.String[] arg0, int arg1) {
        return withoutAbsent(base.getPackagesHoldingPermissions(arg0, arg1), info -> info.packageName);
    }

    @Override
    public android.content.pm.PermissionGroupInfo getPermissionGroupInfo(java.lang.String arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        return base.getPermissionGroupInfo(arg0, arg1);
    }

    @Override
    public android.content.pm.PermissionInfo getPermissionInfo(java.lang.String arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        return base.getPermissionInfo(arg0, arg1);
    }

    @Override
    public int getPreferredActivities(java.util.List<android.content.IntentFilter> arg0, java.util.List<android.content.ComponentName> arg1, java.lang.String arg2) {
        return base.getPreferredActivities(arg0, arg1, arg2);
    }

    @Override
    public java.util.List<android.content.pm.PackageInfo> getPreferredPackages(int arg0) {
        return base.getPreferredPackages(arg0);
    }

    @Override
    public android.content.pm.ProviderInfo getProviderInfo(android.content.ComponentName arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        android.content.pm.ProviderInfo declared = archiveProvider(arg0, arg1);
        if (declared != null) {
            return declared;
        }
        requirePresent(arg0);
        requireNotArchive(arg0);
        return base.getProviderInfo(arg0, arg1);
    }

    @Override
    public android.content.pm.ActivityInfo getReceiverInfo(android.content.ComponentName arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        android.content.pm.ActivityInfo declared = archiveReceiver(arg0, arg1);
        if (declared != null) {
            return declared;
        }
        requirePresent(arg0);
        requireNotArchive(arg0);
        return base.getReceiverInfo(arg0, arg1);
    }

    @Override
    public android.content.res.Resources getResourcesForActivity(android.content.ComponentName arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        return base.getResourcesForActivity(arg0);
    }

    @Override
    public android.content.res.Resources getResourcesForApplication(android.content.pm.ApplicationInfo arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0 != null ? arg0.packageName : null);
        return base.getResourcesForApplication(arg0);
    }

    @Override
    public android.content.res.Resources getResourcesForApplication(java.lang.String arg0) throws android.content.pm.PackageManager.NameNotFoundException {
        requirePresent(arg0);
        if (isArchivePackage(arg0)) {
            return getResourcesForApplication(getApplicationInfo(arg0, 0));
        }
        return base.getResourcesForApplication(arg0);
    }

    @Override
    public android.content.pm.ServiceInfo getServiceInfo(android.content.ComponentName arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        android.content.pm.ServiceInfo declared = archiveService(arg0, arg1);
        if (declared != null) {
            return declared;
        }
        requirePresent(arg0);
        requireNotArchive(arg0);
        return base.getServiceInfo(arg0, arg1);
    }

    @Override
    public java.util.List<android.content.pm.SharedLibraryInfo> getSharedLibraries(int arg0) {
        return base.getSharedLibraries(arg0);
    }

    @Override
    public android.content.pm.FeatureInfo[] getSystemAvailableFeatures() {
        android.content.pm.FeatureInfo[] features = base.getSystemAvailableFeatures();
        if (features == null) {
            return null;
        }
        java.util.List<android.content.pm.FeatureInfo> kept = new java.util.ArrayList<>();
        for (android.content.pm.FeatureInfo feature : features) {
            if (feature == null || !isVulkanFeature(feature.name)) {
                kept.add(feature);
            }
        }
        return kept.toArray(new android.content.pm.FeatureInfo[0]);
    }

    /**
     * The device's Vulkan driver is 64-bit and the guest has no 32-bit one. The
     * container's Vulkan bridge (runtime/src/hle/guest_vulkan.cpp) is still
     * incomplete, so it is served only when the debug.armbat.vulkan switch is
     * on; otherwise the guest must not be told Vulkan exists: an engine that
     * picks its renderer from these features would choose Vulkan and find no
     * loader.
     */
    private static boolean isVulkanFeature(String name) {
        return name != null && name.startsWith("android.hardware.vulkan.") && !VulkanBridge.ON;
    }

    /** Read once, like the native side's VulkanBridgeEnabled(). */
    private static final class VulkanBridge {
        static final boolean ON = isOn(ArmbatLog.switchValue("debug.armbat.vulkan"));

        private static boolean isOn(String value) {
            return value != null && !value.isEmpty() && value.charAt(0) != '0';
        }
    }

    @Override
    public java.lang.String[] getSystemSharedLibraryNames() {
        return base.getSystemSharedLibraryNames();
    }

    @Override
    public java.lang.CharSequence getText(java.lang.String arg0, int arg1, android.content.pm.ApplicationInfo arg2) {
        return isAbsentPackage(arg0) ? null : base.getText(arg0, arg1, arg2);
    }

    @Override
    public android.graphics.drawable.Drawable getUserBadgedDrawableForDensity(android.graphics.drawable.Drawable arg0, android.os.UserHandle arg1, android.graphics.Rect arg2, int arg3) {
        return base.getUserBadgedDrawableForDensity(arg0, arg1, arg2, arg3);
    }

    @Override
    public android.graphics.drawable.Drawable getUserBadgedIcon(android.graphics.drawable.Drawable arg0, android.os.UserHandle arg1) {
        return base.getUserBadgedIcon(arg0, arg1);
    }

    @Override
    public java.lang.CharSequence getUserBadgedLabel(java.lang.CharSequence arg0, android.os.UserHandle arg1) {
        return base.getUserBadgedLabel(arg0, arg1);
    }

    @Override
    public android.content.res.XmlResourceParser getXml(java.lang.String arg0, int arg1, android.content.pm.ApplicationInfo arg2) {
        return isAbsentPackage(arg0) ? null : base.getXml(arg0, arg1, arg2);
    }

    @Override
    public boolean hasSystemFeature(java.lang.String arg0) {
        return !isVulkanFeature(arg0) && base.hasSystemFeature(arg0);
    }

    @Override
    public boolean hasSystemFeature(java.lang.String arg0, int arg1) {
        return !isVulkanFeature(arg0) && base.hasSystemFeature(arg0, arg1);
    }

    @Override
    public boolean isInstantApp() {
        return base.isInstantApp();
    }

    @Override
    public boolean isInstantApp(java.lang.String arg0) {
        return base.isInstantApp(arg0);
    }

    @Override
    public boolean isPermissionRevokedByPolicy(java.lang.String arg0, java.lang.String arg1) {
        return base.isPermissionRevokedByPolicy(arg0, arg1);
    }

    @Override
    public boolean isSafeMode() {
        return base.isSafeMode();
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryBroadcastReceivers(android.content.Intent arg0, int arg1) {
        android.content.pm.ActivityInfo declared = arg0 != null ? archiveReceiver(arg0.getComponent(), arg1) : null;
        if (declared != null) {
            android.content.pm.ResolveInfo resolved = new android.content.pm.ResolveInfo();
            resolved.activityInfo = declared;
            java.util.List<android.content.pm.ResolveInfo> answer = new java.util.ArrayList<>();
            answer.add(resolved);
            return answer;
        }
        java.util.List<android.content.pm.ResolveInfo> answer = archiveReceiversFor(arg0, arg1);
        // The archive alone answers for its package, as for its services.
        if (namesArchiveComponent(arg0) || arg0 != null && isArchivePackage(arg0.getPackage())) {
            return answer;
        }
        java.util.List<android.content.pm.ResolveInfo> platform = withoutAbsent(base.queryBroadcastReceivers(arg0, arg1));
        if (archive == null || platform == null) {
            return platform;
        }
        // A phone's own install of the archive is not a second one, and the
        // container is not a package of the archive's phone.
        platform.removeIf(found -> isArchivePackage(packageOf(found)) || hostPackage.equals(packageOf(found)));
        if (answer.isEmpty()) {
            return platform;
        }
        answer.addAll(platform);
        answer.sort(BY_PRIORITY);
        return answer;
    }

    @Override
    public java.util.List<android.content.pm.ProviderInfo> queryContentProviders(java.lang.String arg0, int arg1, int arg2) {
        return withoutAbsent(base.queryContentProviders(arg0, arg1, arg2), info -> info.packageName);
    }

    @Override
    public java.util.List<android.content.pm.InstrumentationInfo> queryInstrumentation(java.lang.String arg0, int arg1) {
        return base.queryInstrumentation(arg0, arg1);
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentActivities(android.content.Intent arg0, int arg1) {
        // An explicit intent for one of the archive's activities resolves to
        // it, as resolveActivity already does. Chartboost checks this way that
        // the application declared its CBImpressionActivity and, finding
        // nothing, never sets itself up; Good Pizza's AppActivity.onStart then
        // died in Chartboost.cacheInterstitial.
        android.content.pm.ActivityInfo declared = explicitArchiveActivity(arg0, arg1);
        if (declared != null) {
            android.content.pm.ResolveInfo resolved = new android.content.pm.ResolveInfo();
            resolved.activityInfo = declared;
            resolved.isDefault = true;
            java.util.List<android.content.pm.ResolveInfo> answer = new java.util.ArrayList<>();
            answer.add(resolved);
            return answer;
        }
        return namesArchiveComponent(arg0) ? new java.util.ArrayList<>()
                : withoutAbsent(base.queryIntentActivities(arg0, arg1));
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentActivityOptions(android.content.ComponentName arg0, android.content.Intent[] arg1, android.content.Intent arg2, int arg3) {
        return withoutAbsent(base.queryIntentActivityOptions(arg0, arg1, arg2, arg3));
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentContentProviders(android.content.Intent arg0, int arg1) {
        return withoutAbsent(base.queryIntentContentProviders(arg0, arg1));
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentServices(android.content.Intent arg0, int arg1) {
        // An explicit intent for one of the archive's services resolves to it,
        // as it would in an installed package; the platform only knows the
        // container's services.
        android.content.pm.ServiceInfo declared =
                arg0 != null ? archiveService(arg0.getComponent(), arg1) : null;
        if (declared != null) {
            android.content.pm.ResolveInfo resolved = new android.content.pm.ResolveInfo();
            resolved.serviceInfo = declared;
            java.util.List<android.content.pm.ResolveInfo> answer = new java.util.ArrayList<>();
            answer.add(resolved);
            return answer;
        }
        java.util.List<android.content.pm.ResolveInfo> declaredByFilter = archiveServicesFor(arg0, arg1);
        // An intent for the archive's package is answered from the archive
        // alone: the platform would answer from the phone's native install of
        // the same package, or from nothing.
        if (arg0 != null && guestPackage().equals(arg0.getPackage()) || namesArchiveComponent(arg0)) {
            return declaredByFilter;
        }
        java.util.List<android.content.pm.ResolveInfo> platform = withoutAbsent(base.queryIntentServices(arg0, arg1));
        if (declaredByFilter.isEmpty()) {
            return platform;
        }
        declaredByFilter.addAll(platform);
        return declaredByFilter;
    }

    @Override
    public java.util.List<android.content.pm.PermissionInfo> queryPermissionsByGroup(java.lang.String arg0, int arg1) throws android.content.pm.PackageManager.NameNotFoundException {
        return base.queryPermissionsByGroup(arg0, arg1);
    }

    @Override
    public void removePackageFromPreferred(java.lang.String arg0) {
        base.removePackageFromPreferred(arg0);
    }

    @Override
    public void removePermission(java.lang.String arg0) {
        base.removePermission(arg0);
    }

    @Override
    public android.content.pm.ResolveInfo resolveActivity(android.content.Intent arg0, int arg1) {
        android.content.pm.ActivityInfo declared = explicitArchiveActivity(arg0, arg1);
        if (declared != null) {
            android.content.pm.ResolveInfo info = new android.content.pm.ResolveInfo();
            info.activityInfo = declared;
            info.isDefault = true;
            return info;
        }
        if (namesArchiveComponent(arg0)) {
            return null;
        }
        android.content.pm.ResolveInfo found = base.resolveActivity(arg0, arg1);
        return found != null && isAbsentPackage(packageOf(found)) ? null : found;
    }

    @Override
    public android.content.pm.ProviderInfo resolveContentProvider(java.lang.String arg0, int arg1) {
        // The archive's own authority resolves to its own declaration, as it
        // does for an installed package. Facebook's SDK checks this way that
        // the application declared its FacebookContentProvider.
        android.content.pm.ProviderInfo declared = archiveProviderFor(arg0, arg1);
        if (declared != null) {
            return declared;
        }
        if (archiveProviderFor(arg0, arg1 | PackageManager.MATCH_DISABLED_COMPONENTS) != null) {
            // The archive's own, switched off.
            return null;
        }
        android.content.pm.ProviderInfo found = base.resolveContentProvider(arg0, arg1);
        return found != null && isAbsentPackage(found.packageName) ? null : found;
    }

    @Override
    public android.content.pm.ResolveInfo resolveService(android.content.Intent arg0, int arg1) {
        android.content.pm.ServiceInfo named =
                arg0 != null ? archiveService(arg0.getComponent(), arg1) : null;
        if (named != null) {
            android.content.pm.ResolveInfo resolved = new android.content.pm.ResolveInfo();
            resolved.serviceInfo = named;
            return resolved;
        }
        java.util.List<android.content.pm.ResolveInfo> declared = archiveServicesFor(arg0, arg1);
        if (!declared.isEmpty()) {
            return declared.get(0);
        }
        if (arg0 != null && guestPackage().equals(arg0.getPackage()) || namesArchiveComponent(arg0)) {
            return null;
        }
        android.content.pm.ResolveInfo found = base.resolveService(arg0, arg1);
        return found != null && found.serviceInfo != null && isAbsentPackage(found.serviceInfo.packageName)
                ? null : found;
    }

    @Override
    public void setApplicationCategoryHint(java.lang.String arg0, int arg1) {
        base.setApplicationCategoryHint(arg0, arg1);
    }

    @Override
    public void setApplicationEnabledSetting(java.lang.String arg0, int arg1, int arg2) {
        if (isArchivePackage(arg0)) {
            // The archive cannot be disabled as a package; there is none.
            return;
        }
        base.setApplicationEnabledSetting(arg0, arg1, arg2);
    }

    @Override
    public void setComponentEnabledSetting(android.content.ComponentName arg0, int arg1, int arg2) {
        if (arg0 != null && isArchivePackage(arg0.getPackageName())) {
            setArchiveComponentState(arg0, arg1);
            return;
        }
        base.setComponentEnabledSetting(arg0, arg1, arg2);
    }

    @Override
    public void setInstallerPackageName(java.lang.String arg0, java.lang.String arg1) {
        base.setInstallerPackageName(arg0, arg1);
    }

    @Override
    public void updateInstantAppCookie(byte[] arg0) {
        base.updateInstantAppCookie(arg0);
    }

    @Override
    public void verifyPendingInstall(int arg0, int arg1) {
        base.verifyPendingInstall(arg0, arg1);
    }

    // Android 13 added an overload with a Flags object for each query. The base
    // class answers those with UnsupportedOperationException ("not implemented
    // in subclass"), and libraries built against API 33 call them first (VLC's
    // getPackageInfoCompat, in a static initializer). Each one is answered by
    // the int form above, so the guest's own package keeps the archive's answer.
    // The int forms carry the low 32 bits; the higher flags concern archived
    // packages, which a guest does not ask about.

    @Override
    public PackageInfo getPackageInfo(String packageName, PackageInfoFlags flags)
            throws NameNotFoundException {
        return getPackageInfo(packageName, (int) flags.getValue());
    }

    @Override
    public PackageInfo getPackageInfo(android.content.pm.VersionedPackage versionedPackage,
                                      PackageInfoFlags flags) throws NameNotFoundException {
        return getPackageInfo(versionedPackage, (int) flags.getValue());
    }

    @Override
    public ApplicationInfo getApplicationInfo(String packageName, ApplicationInfoFlags flags)
            throws NameNotFoundException {
        return getApplicationInfo(packageName, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ActivityInfo getActivityInfo(android.content.ComponentName component,
                                                           ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getActivityInfo(component, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ActivityInfo getReceiverInfo(android.content.ComponentName component,
                                                           ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getReceiverInfo(component, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ServiceInfo getServiceInfo(android.content.ComponentName component,
                                                         ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getServiceInfo(component, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ProviderInfo getProviderInfo(android.content.ComponentName component,
                                                           ComponentInfoFlags flags)
            throws NameNotFoundException {
        return getProviderInfo(component, (int) flags.getValue());
    }

    @Override
    public java.util.List<ApplicationInfo> getInstalledApplications(ApplicationInfoFlags flags) {
        return getInstalledApplications((int) flags.getValue());
    }

    @Override
    public java.util.List<PackageInfo> getInstalledPackages(PackageInfoFlags flags) {
        return getInstalledPackages((int) flags.getValue());
    }

    // Not abstract: the platform's own body asks the overload below, which asks
    // this one, without an end (a game that reads its own file, Hatsune Miku).
    @Override
    public PackageInfo getPackageArchiveInfo(String archiveFilePath, int flags) {
        return base.getPackageArchiveInfo(archiveFilePath, flags);
    }

    @Override
    public PackageInfo getPackageArchiveInfo(String archiveFilePath, PackageInfoFlags flags) {
        return getPackageArchiveInfo(archiveFilePath, (int) flags.getValue());
    }

    @Override
    public int[] getPackageGids(String packageName, PackageInfoFlags flags)
            throws NameNotFoundException {
        return getPackageGids(packageName, (int) flags.getValue());
    }

    @Override
    public int getPackageUid(String packageName, PackageInfoFlags flags)
            throws NameNotFoundException {
        return getPackageUid(packageName, (int) flags.getValue());
    }

    @Override
    public java.util.List<PackageInfo> getPackagesHoldingPermissions(String[] permissions,
                                                                     PackageInfoFlags flags) {
        return getPackagesHoldingPermissions(permissions, (int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.SharedLibraryInfo> getSharedLibraries(
            PackageInfoFlags flags) {
        return getSharedLibraries((int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryBroadcastReceivers(
            android.content.Intent intent, ResolveInfoFlags flags) {
        return queryBroadcastReceivers(intent, (int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.ProviderInfo> queryContentProviders(
            String processName, int uid, ComponentInfoFlags flags) {
        return queryContentProviders(processName, uid, (int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentActivities(
            android.content.Intent intent, ResolveInfoFlags flags) {
        return queryIntentActivities(intent, (int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentActivityOptions(
            android.content.ComponentName caller, java.util.List<android.content.Intent> specifics,
            android.content.Intent intent, ResolveInfoFlags flags) {
        return queryIntentActivityOptions(caller, specifics.toArray(new android.content.Intent[0]),
                intent, (int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentContentProviders(
            android.content.Intent intent, ResolveInfoFlags flags) {
        return queryIntentContentProviders(intent, (int) flags.getValue());
    }

    @Override
    public java.util.List<android.content.pm.ResolveInfo> queryIntentServices(
            android.content.Intent intent, ResolveInfoFlags flags) {
        return queryIntentServices(intent, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ResolveInfo resolveActivity(android.content.Intent intent,
                                                          ResolveInfoFlags flags) {
        return resolveActivity(intent, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ProviderInfo resolveContentProvider(String authority,
                                                                  ComponentInfoFlags flags) {
        return resolveContentProvider(authority, (int) flags.getValue());
    }

    @Override
    public android.content.pm.ResolveInfo resolveService(android.content.Intent intent,
                                                         ResolveInfoFlags flags) {
        return resolveService(intent, (int) flags.getValue());
    }

    // Public methods whose PackageManager body is "throw new
    // UnsupportedOperationException()": the platform's ApplicationPackageManager
    // overrides them, a subclass that does not inherits the throw (Google ads
    // dies on getInstallSourceInfo). The list is every such method of the
    // Android 16 framework's PackageManager, read from its dex. A question about
    // the archive's own package is a question about the installed app that runs
    // it, the container, unless the archive itself holds the answer (its target
    // SDK, its signing certificates); the Play packages stay absent.

    /** The installed package that stands for [packageName]; the container for the archive. */
    private String installed(String packageName) throws NameNotFoundException {
        if (isAbsentPackage(packageName)) {
            throw new NameNotFoundException(packageName + " is not installed");
        }
        return isArchivePackage(packageName) ? hostPackage : packageName;
    }

    private String installedOrSame(String packageName) {
        return isArchivePackage(packageName) ? hostPackage : packageName;
    }

    private static final int SIGNER_FLAGS =
            PackageManager.GET_SIGNATURES | PackageManager.GET_SIGNING_CERTIFICATES;

    private volatile PackageInfo archiveSigned;
    private volatile android.content.pm.Signature[] archiveSigners;

    /**
     * The archive parsed for its signers once: the platform digests the whole
     * file to verify them. An archive it cannot verify answers with no signer.
     */
    private PackageInfo archiveSigned() {
        PackageInfo signed = archiveSigned;
        if (signed != null) {
            return signed;
        }
        try {
            signed = base.getPackageArchiveInfo(archivePath, SIGNER_FLAGS);
        } catch (RuntimeException ignored) {
            signed = null;
        }
        if (signed == null) {
            signed = new PackageInfo();
        }
        archiveSigned = signed;
        return signed;
    }

    /** The archive's signing certificates, past ones included, as the platform matches them. */
    private android.content.pm.Signature[] archiveSigners() {
        android.content.pm.Signature[] signers = archiveSigners;
        if (signers != null) {
            return signers;
        }
        java.util.List<android.content.pm.Signature> all = new java.util.ArrayList<>();
        android.content.pm.SigningInfo info = archiveSigned().signingInfo;
        if (info != null) {
            if (info.hasMultipleSigners()) {
                java.util.Collections.addAll(all, info.getApkContentsSigners());
            } else if (info.getSigningCertificateHistory() != null) {
                java.util.Collections.addAll(all, info.getSigningCertificateHistory());
            }
        }
        signers = all.toArray(new android.content.pm.Signature[0]);
        archiveSigners = signers;
        return signers;
    }

    private boolean archiveSignedWith(byte[] certificate, int type) {
        if (type != CERT_INPUT_RAW_X509 && type != CERT_INPUT_SHA256) {
            throw new IllegalArgumentException("Unknown cert input type " + type);
        }
        if (certificate == null) {
            return false;
        }
        for (android.content.pm.Signature signer : archiveSigners()) {
            byte[] bytes = signer.toByteArray();
            if (type == CERT_INPUT_SHA256) {
                try {
                    bytes = java.security.MessageDigest.getInstance("SHA-256").digest(bytes);
                } catch (java.security.NoSuchAlgorithmException e) {
                    throw new IllegalStateException(e);
                }
            }
            if (java.util.Arrays.equals(bytes, certificate)) {
                return true;
            }
        }
        return false;
    }

    @Override
    public boolean canPackageQuery(String sourcePackageName, String targetPackageName)
            throws NameNotFoundException {
        return base.canPackageQuery(installed(sourcePackageName), installed(targetPackageName));
    }

    @Override
    public boolean[] canPackageQuery(String sourcePackageName, String[] targetPackageNames)
            throws NameNotFoundException {
        String[] targets = new String[targetPackageNames.length];
        for (int i = 0; i < targets.length; i++) {
            targets[i] = installed(targetPackageNames[i]);
        }
        return base.canPackageQuery(installed(sourcePackageName), targets);
    }

    @Override
    public android.content.pm.ArchivedPackageInfo getArchivedPackage(String packageName) {
        return isAbsentPackage(packageName) ? null : base.getArchivedPackage(installedOrSame(packageName));
    }

    @Override
    public android.content.pm.InstallSourceInfo getInstallSourceInfo(String packageName)
            throws NameNotFoundException {
        return base.getInstallSourceInfo(installed(packageName));
    }

    @Override
    public java.util.List<android.content.pm.ModuleInfo> getInstalledModules(int flags) {
        return base.getInstalledModules(flags);
    }

    @Override
    public android.content.IntentSender getLaunchIntentSenderForPackage(String packageName) {
        return base.getLaunchIntentSenderForPackage(installedOrSame(packageName));
    }

    @Override
    public java.util.Set<String> getMimeGroup(String mimeGroup) {
        return base.getMimeGroup(mimeGroup);
    }

    @Override
    public android.content.pm.ModuleInfo getModuleInfo(String packageName, int flags)
            throws NameNotFoundException {
        return base.getModuleInfo(packageName, flags);
    }

    @Override
    public Property getProperty(String propertyName, android.content.ComponentName component)
            throws NameNotFoundException {
        if (component != null && (isArchivePackage(component.getPackageName())
                || isAbsentPackage(component.getPackageName()))) {
            // The archive's <property> entries are not read; none is declared.
            throw new NameNotFoundException("No property " + propertyName + " for " + component);
        }
        return base.getProperty(propertyName, component);
    }

    @Override
    public Property getProperty(String propertyName, String packageName)
            throws NameNotFoundException {
        if (isArchivePackage(packageName) || isAbsentPackage(packageName)) {
            throw new NameNotFoundException("No property " + propertyName + " for " + packageName);
        }
        return base.getProperty(propertyName, packageName);
    }

    @Override
    public Bundle getSuspendedPackageAppExtras() {
        return base.getSuspendedPackageAppExtras();
    }

    @Override
    public boolean getSyntheticAppDetailsActivityEnabled(String packageName) {
        return base.getSyntheticAppDetailsActivityEnabled(installedOrSame(packageName));
    }

    @Override
    public int getTargetSdkVersion(String packageName) throws NameNotFoundException {
        if (isArchivePackage(packageName)) {
            return archive.targetSdkVersion;
        }
        return base.getTargetSdkVersion(installed(packageName));
    }

    @Override
    public boolean hasSigningCertificate(int uid, byte[] certificate, int type) {
        if (archive != null && uid == android.os.Process.myUid()) {
            return archiveSignedWith(certificate, type);
        }
        return base.hasSigningCertificate(uid, certificate, type);
    }

    @Override
    public boolean hasSigningCertificate(String packageName, byte[] certificate, int type) {
        if (isArchivePackage(packageName)) {
            return archiveSignedWith(certificate, type);
        }
        return !isAbsentPackage(packageName) && base.hasSigningCertificate(packageName, certificate, type);
    }

    @Override
    public boolean isAppArchivable(String packageName) throws NameNotFoundException {
        return base.isAppArchivable(installed(packageName));
    }

    @Override
    public boolean isAutoRevokeWhitelisted() {
        return base.isAutoRevokeWhitelisted();
    }

    @Override
    public boolean isPackageStopped(String packageName) throws NameNotFoundException {
        return base.isPackageStopped(installed(packageName));
    }

    @Override
    public boolean isPackageSuspended() {
        return base.isPackageSuspended();
    }

    @Override
    public boolean isPackageSuspended(String packageName) throws NameNotFoundException {
        return base.isPackageSuspended(installed(packageName));
    }

    @Override
    public <T> T parseAndroidManifest(android.os.ParcelFileDescriptor apkFileDescriptor,
            java.util.function.Function<android.content.res.XmlResourceParser, T> parserFunction)
            throws java.io.IOException {
        return base.parseAndroidManifest(apkFileDescriptor, parserFunction);
    }

    @Override
    public <T> T parseAndroidManifest(java.io.File apkFile,
            java.util.function.Function<android.content.res.XmlResourceParser, T> parserFunction)
            throws java.io.IOException {
        return base.parseAndroidManifest(apkFile, parserFunction);
    }

    @Override
    public java.util.List<Property> queryActivityProperty(String propertyName) {
        return base.queryActivityProperty(propertyName);
    }

    @Override
    public java.util.List<Property> queryApplicationProperty(String propertyName) {
        return base.queryApplicationProperty(propertyName);
    }

    @Override
    public java.util.List<Property> queryProviderProperty(String propertyName) {
        return base.queryProviderProperty(propertyName);
    }

    @Override
    public java.util.List<Property> queryReceiverProperty(String propertyName) {
        return base.queryReceiverProperty(propertyName);
    }

    @Override
    public java.util.List<Property> queryServiceProperty(String propertyName) {
        return base.queryServiceProperty(propertyName);
    }

    @Override
    public void relinquishUpdateOwnership(String targetPackage) {
        if (isArchivePackage(targetPackage)) {
            // The archive has no update owner to give up.
            return;
        }
        base.relinquishUpdateOwnership(targetPackage);
    }

    @Override
    public void requestChecksums(String packageName, boolean includeSplits, int required,
            java.util.List<java.security.cert.Certificate> trustedInstallers,
            OnChecksumsReadyListener onChecksumsReadyListener)
            throws java.security.cert.CertificateEncodingException, NameNotFoundException {
        base.requestChecksums(packageName, includeSplits, required, trustedInstallers,
                onChecksumsReadyListener);
    }

    @Override
    public void setComponentEnabledSettings(java.util.List<ComponentEnabledSetting> settings) {
        java.util.List<ComponentEnabledSetting> platform = new java.util.ArrayList<>();
        for (ComponentEnabledSetting setting : settings) {
            android.content.ComponentName component = setting.getComponentName();
            if (component != null && isArchivePackage(component.getPackageName())) {
                setArchiveComponentState(component, setting.getEnabledState());
            } else {
                platform.add(setting);
            }
        }
        if (!platform.isEmpty()) {
            base.setComponentEnabledSettings(platform);
        }
    }

    @Override
    public void setMimeGroup(String mimeGroup, java.util.Set<String> mimeTypes) {
        base.setMimeGroup(mimeGroup, mimeTypes);
    }

    // Hidden abstract methods. PackageManager declares about eighty more abstract
    // methods than android.jar shows (the list below is the Android 16 framework's,
    // read from its dex). A class that leaves one out still loads, and the first
    // framework call of it -- a text selection menu loading an activity icon --
    // is an AbstractMethodError that takes the container down. Each one is
    // forwarded to the container's manager through reflection, since its
    // declaration is not visible to the compiler; queries for this user are
    // answered by the public forms above, so the guest's own package keeps the
    // archive's answer. Hidden types are declared for the compiler in app/stubs.

    /** The user this process runs as (UserHandle.PER_USER_RANGE is 100000). */
    private static int ownUser() {
        return android.os.Process.myUid() / 100000;
    }

    private Object callBase(String name, Class<?>[] types, Object... args) {
        java.lang.reflect.Method method;
        try {
            method = PackageManager.class.getDeclaredMethod(name, types);
            method.setAccessible(true);
        } catch (ReflectiveOperationException | RuntimeException e) {
            throw new UnsupportedOperationException(
                    "PackageManager." + name + " is not open to the container", e);
        }
        try {
            return method.invoke(base, args);
        } catch (java.lang.reflect.InvocationTargetException e) {
            throw GuestPackageManager.<RuntimeException>rethrow(e.getCause());
        } catch (IllegalAccessException e) {
            throw new UnsupportedOperationException(
                    "PackageManager." + name + " is not open to the container", e);
        }
    }

    /** Rethrows what the platform threw, checked or not, as it was. */
    @SuppressWarnings("unchecked")
    private static <T extends Throwable> T rethrow(Throwable thrown) throws T {
        throw (T) thrown;
    }

    public void addCrossProfileIntentFilter(android.content.IntentFilter arg0, int arg1, int arg2, int arg3) {
        callBase("addCrossProfileIntentFilter", new Class<?>[] {android.content.IntentFilter.class, int.class, int.class, int.class}, arg0, arg1, arg2, arg3);
    }

    public void addOnPermissionsChangeListener(android.content.pm.PackageManager$OnPermissionsChangedListener arg0) {
        callBase("addOnPermissionsChangeListener", new Class<?>[] {android.content.pm.PackageManager$OnPermissionsChangedListener.class}, arg0);
    }

    public boolean arePermissionsIndividuallyControlled() {
        return (Boolean) callBase("arePermissionsIndividuallyControlled", new Class<?>[] {});
    }

    public void clearApplicationUserData(java.lang.String arg0, android.content.pm.IPackageDataObserver arg1) {
        callBase("clearApplicationUserData", new Class<?>[] {java.lang.String.class, android.content.pm.IPackageDataObserver.class}, arg0, arg1);
    }

    public void clearCrossProfileIntentFilters(int arg0) {
        callBase("clearCrossProfileIntentFilters", new Class<?>[] {int.class}, arg0);
    }

    public void deleteApplicationCacheFiles(java.lang.String arg0, android.content.pm.IPackageDataObserver arg1) {
        callBase("deleteApplicationCacheFiles", new Class<?>[] {java.lang.String.class, android.content.pm.IPackageDataObserver.class}, arg0, arg1);
    }

    public void deleteApplicationCacheFilesAsUser(java.lang.String arg0, int arg1, android.content.pm.IPackageDataObserver arg2) {
        callBase("deleteApplicationCacheFilesAsUser", new Class<?>[] {java.lang.String.class, int.class, android.content.pm.IPackageDataObserver.class}, arg0, arg1, arg2);
    }

    public void deletePackage(java.lang.String arg0, android.content.pm.IPackageDeleteObserver arg1, int arg2) {
        callBase("deletePackage", new Class<?>[] {java.lang.String.class, android.content.pm.IPackageDeleteObserver.class, int.class}, arg0, arg1, arg2);
    }

    public void deletePackageAsUser(java.lang.String arg0, android.content.pm.IPackageDeleteObserver arg1, int arg2, int arg3) {
        callBase("deletePackageAsUser", new Class<?>[] {java.lang.String.class, android.content.pm.IPackageDeleteObserver.class, int.class, int.class}, arg0, arg1, arg2, arg3);
    }

    public void flushPackageRestrictionsAsUser(int arg0) {
        callBase("flushPackageRestrictionsAsUser", new Class<?>[] {int.class}, arg0);
    }

    public void freeStorage(java.lang.String arg0, long arg1, android.content.IntentSender arg2) {
        callBase("freeStorage", new Class<?>[] {java.lang.String.class, long.class, android.content.IntentSender.class}, arg0, arg1, arg2);
    }

    public void freeStorageAndNotify(java.lang.String arg0, long arg1, android.content.pm.IPackageDataObserver arg2) {
        callBase("freeStorageAndNotify", new Class<?>[] {java.lang.String.class, long.class, android.content.pm.IPackageDataObserver.class}, arg0, arg1, arg2);
    }

    public java.util.List getAllIntentFilters(java.lang.String arg0) {
        return (java.util.List) callBase("getAllIntentFilters", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public boolean getApplicationHiddenSettingAsUser(java.lang.String arg0, android.os.UserHandle arg1) {
        return (Boolean) callBase("getApplicationHiddenSettingAsUser", new Class<?>[] {java.lang.String.class, android.os.UserHandle.class}, arg0, arg1);
    }

    public android.content.pm.ApplicationInfo getApplicationInfoAsUser(java.lang.String arg0, int arg1, int arg2) throws NameNotFoundException {
        if (arg2 == ownUser()) {
            return getApplicationInfo(arg0, arg1);
        }
        return (android.content.pm.ApplicationInfo) callBase("getApplicationInfoAsUser", new Class<?>[] {java.lang.String.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.Intent getCarLaunchIntentForPackage(java.lang.String arg0) {
        return (android.content.Intent) callBase("getCarLaunchIntentForPackage", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public java.lang.String getDefaultBrowserPackageNameAsUser(int arg0) {
        return (java.lang.String) callBase("getDefaultBrowserPackageNameAsUser", new Class<?>[] {int.class}, arg0);
    }

    public android.content.ComponentName getHomeActivities(java.util.List arg0) {
        return (android.content.ComponentName) callBase("getHomeActivities", new Class<?>[] {java.util.List.class}, arg0);
    }

    public int getInstallReason(java.lang.String arg0, android.os.UserHandle arg1) {
        return (Integer) callBase("getInstallReason", new Class<?>[] {java.lang.String.class, android.os.UserHandle.class}, arg0, arg1);
    }

    public java.util.List getInstalledApplicationsAsUser(int arg0, int arg1) {
        if (arg1 == ownUser()) {
            return getInstalledApplications(arg0);
        }
        return (java.util.List) callBase("getInstalledApplicationsAsUser", new Class<?>[] {int.class, int.class}, arg0, arg1);
    }

    public java.util.List getInstalledPackagesAsUser(int arg0, int arg1) {
        if (arg1 == ownUser()) {
            return getInstalledPackages(arg0);
        }
        return (java.util.List) callBase("getInstalledPackagesAsUser", new Class<?>[] {int.class, int.class}, arg0, arg1);
    }

    public java.lang.String getInstantAppAndroidId(java.lang.String arg0, android.os.UserHandle arg1) {
        return (java.lang.String) callBase("getInstantAppAndroidId", new Class<?>[] {java.lang.String.class, android.os.UserHandle.class}, arg0, arg1);
    }

    public int getInstantAppCookieMaxSize() {
        return (Integer) callBase("getInstantAppCookieMaxSize", new Class<?>[] {});
    }

    public android.graphics.drawable.Drawable getInstantAppIcon(java.lang.String arg0) {
        return (android.graphics.drawable.Drawable) callBase("getInstantAppIcon", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public android.content.ComponentName getInstantAppInstallerComponent() {
        return (android.content.ComponentName) callBase("getInstantAppInstallerComponent", new Class<?>[] {});
    }

    public android.content.ComponentName getInstantAppResolverSettingsComponent() {
        return (android.content.ComponentName) callBase("getInstantAppResolverSettingsComponent", new Class<?>[] {});
    }

    public java.util.List getInstantApps() {
        return (java.util.List) callBase("getInstantApps", new Class<?>[] {});
    }

    public java.util.List getIntentFilterVerifications(java.lang.String arg0) {
        return (java.util.List) callBase("getIntentFilterVerifications", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public int getIntentVerificationStatusAsUser(java.lang.String arg0, int arg1) {
        return (Integer) callBase("getIntentVerificationStatusAsUser", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public android.content.pm.KeySet getKeySetByAlias(java.lang.String arg0, java.lang.String arg1) {
        return (android.content.pm.KeySet) callBase("getKeySetByAlias", new Class<?>[] {java.lang.String.class, java.lang.String.class}, arg0, arg1);
    }

    public int getMoveStatus(int arg0) {
        return (Integer) callBase("getMoveStatus", new Class<?>[] {int.class}, arg0);
    }

    public java.lang.String[] getNamesForUids(int[] arg0) {
        return (java.lang.String[]) callBase("getNamesForUids", new Class<?>[] {int[].class}, arg0);
    }

    public java.util.List getPackageCandidateVolumes(android.content.pm.ApplicationInfo arg0) {
        return (java.util.List) callBase("getPackageCandidateVolumes", new Class<?>[] {android.content.pm.ApplicationInfo.class}, arg0);
    }

    public android.os.storage.VolumeInfo getPackageCurrentVolume(android.content.pm.ApplicationInfo arg0) {
        return (android.os.storage.VolumeInfo) callBase("getPackageCurrentVolume", new Class<?>[] {android.content.pm.ApplicationInfo.class}, arg0);
    }

    public android.content.pm.PackageInfo getPackageInfoAsUser(java.lang.String arg0, int arg1, int arg2) throws NameNotFoundException {
        if (arg2 == ownUser()) {
            return getPackageInfo(arg0, arg1);
        }
        return (android.content.pm.PackageInfo) callBase("getPackageInfoAsUser", new Class<?>[] {java.lang.String.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public void getPackageSizeInfoAsUser(java.lang.String arg0, int arg1, android.content.pm.IPackageStatsObserver arg2) {
        callBase("getPackageSizeInfoAsUser", new Class<?>[] {java.lang.String.class, int.class, android.content.pm.IPackageStatsObserver.class}, arg0, arg1, arg2);
    }

    public int getPackageUidAsUser(java.lang.String arg0, int arg1) throws NameNotFoundException {
        if (arg1 == ownUser()) {
            return getPackageUid(arg0, 0);
        }
        return (int) callBase("getPackageUidAsUser", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public int getPackageUidAsUser(java.lang.String arg0, int arg1, int arg2) throws NameNotFoundException {
        if (arg2 == ownUser()) {
            return getPackageUid(arg0, arg1);
        }
        return (int) callBase("getPackageUidAsUser", new Class<?>[] {java.lang.String.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public int getPermissionFlags(java.lang.String arg0, java.lang.String arg1, android.os.UserHandle arg2) {
        return (Integer) callBase("getPermissionFlags", new Class<?>[] {java.lang.String.class, java.lang.String.class, android.os.UserHandle.class}, arg0, arg1, arg2);
    }

    public java.util.List getPrimaryStorageCandidateVolumes() {
        return (java.util.List) callBase("getPrimaryStorageCandidateVolumes", new Class<?>[] {});
    }

    public android.os.storage.VolumeInfo getPrimaryStorageCurrentVolume() {
        return (android.os.storage.VolumeInfo) callBase("getPrimaryStorageCurrentVolume", new Class<?>[] {});
    }

    public android.content.res.Resources getResourcesForApplicationAsUser(java.lang.String arg0, int arg1) throws NameNotFoundException {
        if (arg1 == ownUser()) {
            return getResourcesForApplication(arg0);
        }
        return (android.content.res.Resources) callBase("getResourcesForApplicationAsUser", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public java.lang.String getServicesSystemSharedLibraryPackageName() {
        return (java.lang.String) callBase("getServicesSystemSharedLibraryPackageName", new Class<?>[] {});
    }

    public java.util.List getSharedLibrariesAsUser(int arg0, int arg1) {
        if (arg1 == ownUser()) {
            return getSharedLibraries(arg0);
        }
        return (java.util.List) callBase("getSharedLibrariesAsUser", new Class<?>[] {int.class, int.class}, arg0, arg1);
    }

    public java.lang.String getSharedSystemSharedLibraryPackageName() {
        return (java.lang.String) callBase("getSharedSystemSharedLibraryPackageName", new Class<?>[] {});
    }

    public android.content.pm.KeySet getSigningKeySet(java.lang.String arg0) {
        return (android.content.pm.KeySet) callBase("getSigningKeySet", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public int getUidForSharedUser(java.lang.String arg0) {
        return (Integer) callBase("getUidForSharedUser", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public android.graphics.drawable.Drawable getUserBadgeForDensity(android.os.UserHandle arg0, int arg1) {
        return (android.graphics.drawable.Drawable) callBase("getUserBadgeForDensity", new Class<?>[] {android.os.UserHandle.class, int.class}, arg0, arg1);
    }

    public android.graphics.drawable.Drawable getUserBadgeForDensityNoBackground(android.os.UserHandle arg0, int arg1) {
        return (android.graphics.drawable.Drawable) callBase("getUserBadgeForDensityNoBackground", new Class<?>[] {android.os.UserHandle.class, int.class}, arg0, arg1);
    }

    public android.content.pm.VerifierDeviceIdentity getVerifierDeviceIdentity() {
        return (android.content.pm.VerifierDeviceIdentity) callBase("getVerifierDeviceIdentity", new Class<?>[] {});
    }

    public void grantRuntimePermission(java.lang.String arg0, java.lang.String arg1, android.os.UserHandle arg2) {
        callBase("grantRuntimePermission", new Class<?>[] {java.lang.String.class, java.lang.String.class, android.os.UserHandle.class}, arg0, arg1, arg2);
    }

    public int installExistingPackage(java.lang.String arg0) {
        return (Integer) callBase("installExistingPackage", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public int installExistingPackage(java.lang.String arg0, int arg1) {
        return (Integer) callBase("installExistingPackage", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public int installExistingPackageAsUser(java.lang.String arg0, int arg1) {
        return (Integer) callBase("installExistingPackageAsUser", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public boolean isPackageAvailable(java.lang.String arg0) {
        return (Boolean) callBase("isPackageAvailable", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public boolean isPackageSuspendedForUser(java.lang.String arg0, int arg1) {
        return (Boolean) callBase("isPackageSuspendedForUser", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public boolean isSignedBy(java.lang.String arg0, android.content.pm.KeySet arg1) {
        return (Boolean) callBase("isSignedBy", new Class<?>[] {java.lang.String.class, android.content.pm.KeySet.class}, arg0, arg1);
    }

    public boolean isSignedByExactly(java.lang.String arg0, android.content.pm.KeySet arg1) {
        return (Boolean) callBase("isSignedByExactly", new Class<?>[] {java.lang.String.class, android.content.pm.KeySet.class}, arg0, arg1);
    }

    public boolean isUpgrade() {
        return (Boolean) callBase("isUpgrade", new Class<?>[] {});
    }

    public boolean isWirelessConsentModeEnabled() {
        return (Boolean) callBase("isWirelessConsentModeEnabled", new Class<?>[] {});
    }

    public android.graphics.drawable.Drawable loadItemIcon(android.content.pm.PackageItemInfo arg0, android.content.pm.ApplicationInfo arg1) {
        return arg0.loadIcon(base);
    }

    public android.graphics.drawable.Drawable loadUnbadgedItemIcon(android.content.pm.PackageItemInfo arg0, android.content.pm.ApplicationInfo arg1) {
        return arg0.loadUnbadgedIcon(base);
    }

    public int movePackage(java.lang.String arg0, android.os.storage.VolumeInfo arg1) {
        return (Integer) callBase("movePackage", new Class<?>[] {java.lang.String.class, android.os.storage.VolumeInfo.class}, arg0, arg1);
    }

    public int movePrimaryStorage(android.os.storage.VolumeInfo arg0) {
        return (Integer) callBase("movePrimaryStorage", new Class<?>[] {android.os.storage.VolumeInfo.class}, arg0);
    }

    public java.util.List queryBroadcastReceiversAsUser(android.content.Intent arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryBroadcastReceivers(arg0, arg1);
        }
        return (java.util.List) callBase("queryBroadcastReceiversAsUser", new Class<?>[] {android.content.Intent.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public java.util.List queryIntentActivitiesAsUser(android.content.Intent arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryIntentActivities(arg0, arg1);
        }
        return (java.util.List) callBase("queryIntentActivitiesAsUser", new Class<?>[] {android.content.Intent.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public java.util.List queryIntentContentProvidersAsUser(android.content.Intent arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryIntentContentProviders(arg0, arg1);
        }
        return (java.util.List) callBase("queryIntentContentProvidersAsUser", new Class<?>[] {android.content.Intent.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public java.util.List queryIntentServicesAsUser(android.content.Intent arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryIntentServices(arg0, arg1);
        }
        return (java.util.List) callBase("queryIntentServicesAsUser", new Class<?>[] {android.content.Intent.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public void registerDexModule(java.lang.String arg0, android.content.pm.PackageManager$DexModuleRegisterCallback arg1) {
        callBase("registerDexModule", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager$DexModuleRegisterCallback.class}, arg0, arg1);
    }

    public void registerMoveCallback(android.content.pm.PackageManager$MoveCallback arg0, android.os.Handler arg1) {
        callBase("registerMoveCallback", new Class<?>[] {android.content.pm.PackageManager$MoveCallback.class, android.os.Handler.class}, arg0, arg1);
    }

    public void removeOnPermissionsChangeListener(android.content.pm.PackageManager$OnPermissionsChangedListener arg0) {
        callBase("removeOnPermissionsChangeListener", new Class<?>[] {android.content.pm.PackageManager$OnPermissionsChangedListener.class}, arg0);
    }

    public void replacePreferredActivity(android.content.IntentFilter arg0, int arg1, android.content.ComponentName[] arg2, android.content.ComponentName arg3) {
        callBase("replacePreferredActivity", new Class<?>[] {android.content.IntentFilter.class, int.class, android.content.ComponentName[].class, android.content.ComponentName.class}, arg0, arg1, arg2, arg3);
    }

    public android.content.pm.ResolveInfo resolveActivityAsUser(android.content.Intent arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return resolveActivity(arg0, arg1);
        }
        return (android.content.pm.ResolveInfo) callBase("resolveActivityAsUser", new Class<?>[] {android.content.Intent.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.pm.ProviderInfo resolveContentProviderAsUser(java.lang.String arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return resolveContentProvider(arg0, arg1);
        }
        return (android.content.pm.ProviderInfo) callBase("resolveContentProviderAsUser", new Class<?>[] {java.lang.String.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.pm.ResolveInfo resolveServiceAsUser(android.content.Intent arg0, int arg1, int arg2) {
        if (arg2 == ownUser()) {
            return resolveService(arg0, arg1);
        }
        return (android.content.pm.ResolveInfo) callBase("resolveServiceAsUser", new Class<?>[] {android.content.Intent.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public void revokeRuntimePermission(java.lang.String arg0, java.lang.String arg1, android.os.UserHandle arg2) {
        callBase("revokeRuntimePermission", new Class<?>[] {java.lang.String.class, java.lang.String.class, android.os.UserHandle.class}, arg0, arg1, arg2);
    }

    public boolean setApplicationHiddenSettingAsUser(java.lang.String arg0, boolean arg1, android.os.UserHandle arg2) {
        return (Boolean) callBase("setApplicationHiddenSettingAsUser", new Class<?>[] {java.lang.String.class, boolean.class, android.os.UserHandle.class}, arg0, arg1, arg2);
    }

    public boolean setDefaultBrowserPackageNameAsUser(java.lang.String arg0, int arg1) {
        return (Boolean) callBase("setDefaultBrowserPackageNameAsUser", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public boolean setInstantAppCookie(byte[] arg0) {
        return (Boolean) callBase("setInstantAppCookie", new Class<?>[] {byte[].class}, arg0);
    }

    public void setUpdateAvailable(java.lang.String arg0, boolean arg1) {
        callBase("setUpdateAvailable", new Class<?>[] {java.lang.String.class, boolean.class}, arg0, arg1);
    }

    public void unregisterMoveCallback(android.content.pm.PackageManager$MoveCallback arg0) {
        callBase("unregisterMoveCallback", new Class<?>[] {android.content.pm.PackageManager$MoveCallback.class}, arg0);
    }

    public boolean updateIntentVerificationStatusAsUser(java.lang.String arg0, int arg1, int arg2) {
        return (Boolean) callBase("updateIntentVerificationStatusAsUser", new Class<?>[] {java.lang.String.class, int.class, int.class}, arg0, arg1, arg2);
    }

    public void updatePermissionFlags(java.lang.String arg0, java.lang.String arg1, int arg2, int arg3, android.os.UserHandle arg4) {
        callBase("updatePermissionFlags", new Class<?>[] {java.lang.String.class, java.lang.String.class, int.class, int.class, android.os.UserHandle.class}, arg0, arg1, arg2, arg3, arg4);
    }

    public void verifyIntentFilter(int arg0, int arg1, java.util.List arg2) {
        callBase("verifyIntentFilter", new Class<?>[] {int.class, int.class, java.util.List.class}, arg0, arg1, arg2);
    }

    // Hidden methods whose PackageManager body throws UnsupportedOperationException
    // (the Android 16 framework's list, read from its dex). Like the abstract ones
    // above they are forwarded to the container's manager; a query for this user
    // takes the public form, which answers the archive's own package.
    // getContentCaptureServicePackageName is final there and cannot be replaced.

    public void addUniquePreferredActivity(android.content.IntentFilter arg0, int arg1, android.content.ComponentName[] arg2, android.content.ComponentName arg3) {
        callBase("addUniquePreferredActivity", new Class<?>[] {android.content.IntentFilter.class, int.class, android.content.ComponentName[].class, android.content.ComponentName.class}, arg0, arg1, arg2, arg3);
    }

    public boolean canUserUninstall(java.lang.String arg0, android.os.UserHandle arg1) {
        return (Boolean) callBase("canUserUninstall", new Class<?>[] {java.lang.String.class, android.os.UserHandle.class}, arg0, arg1);
    }

    public android.content.res.TypedArray extractPackageItemInfoAttributes(android.content.pm.PackageItemInfo arg0, java.lang.String arg1, java.lang.String arg2, int[] arg3) {
        return (android.content.res.TypedArray) callBase("extractPackageItemInfoAttributes", new Class<?>[] {android.content.pm.PackageItemInfo.class, java.lang.String.class, java.lang.String.class, int[].class}, arg0, arg1, arg2, arg3);
    }

    public android.os.PersistableBundle getAppMetadata(java.lang.String arg0) {
        return (android.os.PersistableBundle) callBase("getAppMetadata", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public int getAppMetadataSource(java.lang.String arg0) {
        return (Integer) callBase("getAppMetadataSource", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public java.lang.String getAppPredictionServicePackageName() {
        return (java.lang.String) callBase("getAppPredictionServicePackageName", new Class<?>[] {});
    }

    public android.content.pm.ApplicationInfo getApplicationInfoAsUser(java.lang.String arg0, android.content.pm.PackageManager.ApplicationInfoFlags arg1, int arg2) throws NameNotFoundException {
        if (arg2 == ownUser()) {
            return getApplicationInfo(arg0, arg1);
        }
        return (android.content.pm.ApplicationInfo) callBase("getApplicationInfoAsUser", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager.ApplicationInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.pm.dex.ArtManager getArtManager() {
        return (android.content.pm.dex.ArtManager) callBase("getArtManager", new Class<?>[] {});
    }

    public java.lang.String getAttentionServicePackageName() {
        return (java.lang.String) callBase("getAttentionServicePackageName", new Class<?>[] {});
    }

    public java.util.List getDeclaredSharedLibraries(java.lang.String arg0, int arg1) {
        return (java.util.List) callBase("getDeclaredSharedLibraries", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public java.util.List getDeclaredSharedLibraries(java.lang.String arg0, android.content.pm.PackageManager.PackageInfoFlags arg1) {
        return (java.util.List) callBase("getDeclaredSharedLibraries", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager.PackageInfoFlags.class}, arg0, arg1);
    }

    public java.lang.String getDefaultTextClassifierPackageName() {
        return (java.lang.String) callBase("getDefaultTextClassifierPackageName", new Class<?>[] {});
    }

    public java.lang.CharSequence getHarmfulAppWarning(java.lang.String arg0) {
        return (java.lang.CharSequence) callBase("getHarmfulAppWarning", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public java.lang.String getIncidentReportApproverPackageName() {
        return (java.lang.String) callBase("getIncidentReportApproverPackageName", new Class<?>[] {});
    }

    public java.util.List getInstalledApplicationsAsUser(android.content.pm.PackageManager.ApplicationInfoFlags arg0, int arg1) {
        if (arg1 == ownUser()) {
            return getInstalledApplications(arg0);
        }
        return (java.util.List) callBase("getInstalledApplicationsAsUser", new Class<?>[] {android.content.pm.PackageManager.ApplicationInfoFlags.class, int.class}, arg0, arg1);
    }

    public java.util.List getInstalledPackagesAsUser(android.content.pm.PackageManager.PackageInfoFlags arg0, int arg1) {
        if (arg1 == ownUser()) {
            return getInstalledPackages(arg0);
        }
        return (java.util.List) callBase("getInstalledPackagesAsUser", new Class<?>[] {android.content.pm.PackageManager.PackageInfoFlags.class, int.class}, arg0, arg1);
    }

    public android.content.Intent getLaunchIntentForPackage(java.lang.String arg0, boolean arg1) {
        return (android.content.Intent) callBase("getLaunchIntentForPackage", new Class<?>[] {java.lang.String.class, boolean.class}, arg0, arg1);
    }

    public android.content.pm.PackageInfo getPackageInfoAsUser(java.lang.String arg0, android.content.pm.PackageManager.PackageInfoFlags arg1, int arg2) throws NameNotFoundException {
        if (arg2 == ownUser()) {
            return getPackageInfo(arg0, arg1);
        }
        return (android.content.pm.PackageInfo) callBase("getPackageInfoAsUser", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager.PackageInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public int getPackageUidAsUser(java.lang.String arg0, android.content.pm.PackageManager.PackageInfoFlags arg1, int arg2) throws NameNotFoundException {
        if (arg2 == ownUser()) {
            return getPackageUid(arg0, arg1);
        }
        return (Integer) callBase("getPackageUidAsUser", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager.PackageInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public java.lang.String getPageSizeCompatWarningMessage(java.lang.String arg0) {
        return (java.lang.String) callBase("getPageSizeCompatWarningMessage", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public android.content.pm.PackageManager.Property getPropertyAsUser(java.lang.String arg0, java.lang.String arg1, java.lang.String arg2, int arg3) {
        return (android.content.pm.PackageManager.Property) callBase("getPropertyAsUser", new Class<?>[] {java.lang.String.class, java.lang.String.class, java.lang.String.class, int.class}, arg0, arg1, arg2, arg3);
    }

    public java.lang.String getRotationResolverPackageName() {
        return (java.lang.String) callBase("getRotationResolverPackageName", new Class<?>[] {});
    }

    public java.lang.String getSetupWizardPackageName() {
        return (java.lang.String) callBase("getSetupWizardPackageName", new Class<?>[] {});
    }

    public java.util.List getSharedLibrariesAsUser(android.content.pm.PackageManager.PackageInfoFlags arg0, int arg1) {
        if (arg1 == ownUser()) {
            return getSharedLibraries(arg0);
        }
        return (java.util.List) callBase("getSharedLibrariesAsUser", new Class<?>[] {android.content.pm.PackageManager.PackageInfoFlags.class, int.class}, arg0, arg1);
    }

    public java.lang.String getSuspendingPackage(java.lang.String arg0) {
        return (java.lang.String) callBase("getSuspendingPackage", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public java.lang.String getSystemCaptionsServicePackageName() {
        return (java.lang.String) callBase("getSystemCaptionsServicePackageName", new Class<?>[] {});
    }

    public java.lang.String getSystemTextClassifierPackageName() {
        return (java.lang.String) callBase("getSystemTextClassifierPackageName", new Class<?>[] {});
    }

    public java.lang.String[] getUnsuspendablePackages(java.lang.String[] arg0) {
        return (java.lang.String[]) callBase("getUnsuspendablePackages", new Class<?>[] {java.lang.String[].class}, arg0);
    }

    public java.lang.String getWellbeingPackageName() {
        return (java.lang.String) callBase("getWellbeingPackageName", new Class<?>[] {});
    }

    public boolean isPackageQuarantined(java.lang.String arg0) {
        return (Boolean) callBase("isPackageQuarantined", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public boolean isPackageStateProtected(java.lang.String arg0, int arg1) {
        return (Boolean) callBase("isPackageStateProtected", new Class<?>[] {java.lang.String.class, int.class}, arg0, arg1);
    }

    public boolean isPageSizeCompatEnabled(java.lang.String arg0) {
        return (Boolean) callBase("isPageSizeCompatEnabled", new Class<?>[] {java.lang.String.class}, arg0);
    }

    public void makeUidVisible(int arg0, int arg1) {
        callBase("makeUidVisible", new Class<?>[] {int.class, int.class}, arg0, arg1);
    }

    public java.util.List queryBroadcastReceiversAsUser(android.content.Intent arg0, android.content.pm.PackageManager.ResolveInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryBroadcastReceivers(arg0, arg1);
        }
        return (java.util.List) callBase("queryBroadcastReceiversAsUser", new Class<?>[] {android.content.Intent.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public java.util.List queryIntentActivitiesAsUser(android.content.Intent arg0, android.content.pm.PackageManager.ResolveInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryIntentActivities(arg0, arg1);
        }
        return (java.util.List) callBase("queryIntentActivitiesAsUser", new Class<?>[] {android.content.Intent.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public java.util.List queryIntentContentProvidersAsUser(android.content.Intent arg0, android.content.pm.PackageManager.ResolveInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryIntentContentProviders(arg0, arg1);
        }
        return (java.util.List) callBase("queryIntentContentProvidersAsUser", new Class<?>[] {android.content.Intent.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public java.util.List queryIntentServicesAsUser(android.content.Intent arg0, android.content.pm.PackageManager.ResolveInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return queryIntentServices(arg0, arg1);
        }
        return (java.util.List) callBase("queryIntentServicesAsUser", new Class<?>[] {android.content.Intent.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public void registerPackageMonitorCallback(android.os.IRemoteCallback arg0, int arg1) {
        callBase("registerPackageMonitorCallback", new Class<?>[] {android.os.IRemoteCallback.class, int.class}, arg0, arg1);
    }

    public boolean removeCrossProfileIntentFilter(android.content.IntentFilter arg0, int arg1, int arg2, int arg3) {
        return (Boolean) callBase("removeCrossProfileIntentFilter", new Class<?>[] {android.content.IntentFilter.class, int.class, int.class, int.class}, arg0, arg1, arg2, arg3);
    }

    public android.content.pm.ResolveInfo resolveActivityAsUser(android.content.Intent arg0, android.content.pm.PackageManager.ResolveInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return resolveActivity(arg0, arg1);
        }
        return (android.content.pm.ResolveInfo) callBase("resolveActivityAsUser", new Class<?>[] {android.content.Intent.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.pm.ResolveInfo resolveActivityAsUser(android.content.Intent arg0, java.lang.String arg1, android.content.pm.PackageManager.ResolveInfoFlags arg2, int arg3) {
        return (android.content.pm.ResolveInfo) callBase("resolveActivityAsUser", new Class<?>[] {android.content.Intent.class, java.lang.String.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2, arg3);
    }

    public android.content.pm.ProviderInfo resolveContentProviderAsUser(java.lang.String arg0, android.content.pm.PackageManager.ComponentInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return resolveContentProvider(arg0, arg1);
        }
        return (android.content.pm.ProviderInfo) callBase("resolveContentProviderAsUser", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager.ComponentInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.pm.ProviderInfo resolveContentProviderForUid(java.lang.String arg0, android.content.pm.PackageManager.ComponentInfoFlags arg1, int arg2) {
        return (android.content.pm.ProviderInfo) callBase("resolveContentProviderForUid", new Class<?>[] {java.lang.String.class, android.content.pm.PackageManager.ComponentInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public android.content.pm.ResolveInfo resolveServiceAsUser(android.content.Intent arg0, android.content.pm.PackageManager.ResolveInfoFlags arg1, int arg2) {
        if (arg2 == ownUser()) {
            return resolveService(arg0, arg1);
        }
        return (android.content.pm.ResolveInfo) callBase("resolveServiceAsUser", new Class<?>[] {android.content.Intent.class, android.content.pm.PackageManager.ResolveInfoFlags.class, int.class}, arg0, arg1, arg2);
    }

    public void sendDeviceCustomizationReadyBroadcast() {
        callBase("sendDeviceCustomizationReadyBroadcast", new Class<?>[] {});
    }

    public java.lang.String[] setDistractingPackageRestrictions(java.lang.String[] arg0, int arg1) {
        return (java.lang.String[]) callBase("setDistractingPackageRestrictions", new Class<?>[] {java.lang.String[].class, int.class}, arg0, arg1);
    }

    public void setHarmfulAppWarning(java.lang.String arg0, java.lang.CharSequence arg1) {
        callBase("setHarmfulAppWarning", new Class<?>[] {java.lang.String.class, java.lang.CharSequence.class}, arg0, arg1);
    }

    public java.lang.String[] setPackagesSuspended(java.lang.String[] arg0, boolean arg1, android.os.PersistableBundle arg2, android.os.PersistableBundle arg3, android.content.pm.SuspendDialogInfo arg4) {
        return (java.lang.String[]) callBase("setPackagesSuspended", new Class<?>[] {java.lang.String[].class, boolean.class, android.os.PersistableBundle.class, android.os.PersistableBundle.class, android.content.pm.SuspendDialogInfo.class}, arg0, arg1, arg2, arg3, arg4);
    }

    public java.lang.String[] setPackagesSuspended(java.lang.String[] arg0, boolean arg1, android.os.PersistableBundle arg2, android.os.PersistableBundle arg3, android.content.pm.SuspendDialogInfo arg4, int arg5) {
        return (java.lang.String[]) callBase("setPackagesSuspended", new Class<?>[] {java.lang.String[].class, boolean.class, android.os.PersistableBundle.class, android.os.PersistableBundle.class, android.content.pm.SuspendDialogInfo.class, int.class}, arg0, arg1, arg2, arg3, arg4, arg5);
    }

    public java.lang.String[] setPackagesSuspended(java.lang.String[] arg0, boolean arg1, android.os.PersistableBundle arg2, android.os.PersistableBundle arg3, java.lang.String arg4) {
        return (java.lang.String[]) callBase("setPackagesSuspended", new Class<?>[] {java.lang.String[].class, boolean.class, android.os.PersistableBundle.class, android.os.PersistableBundle.class, java.lang.String.class}, arg0, arg1, arg2, arg3, arg4);
    }

    public void setPageSizeAppCompatFlagsSettingsOverride(java.lang.String arg0, boolean arg1) {
        callBase("setPageSizeAppCompatFlagsSettingsOverride", new Class<?>[] {java.lang.String.class, boolean.class}, arg0, arg1);
    }

    public void setSyntheticAppDetailsActivityEnabled(java.lang.String arg0, boolean arg1) {
        callBase("setSyntheticAppDetailsActivityEnabled", new Class<?>[] {java.lang.String.class, boolean.class}, arg0, arg1);
    }

    public boolean shouldShowNewAppInstalledNotification() {
        return (Boolean) callBase("shouldShowNewAppInstalledNotification", new Class<?>[] {});
    }

    public void unregisterPackageMonitorCallback(android.os.IRemoteCallback arg0) {
        callBase("unregisterPackageMonitorCallback", new Class<?>[] {android.os.IRemoteCallback.class}, arg0);
    }

}
