// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.Manifest
import android.app.AppOpsManager
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.PermissionInfo
import android.hardware.display.DisplayManager
import android.os.Environment
import android.view.Display
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowEnvironment
import java.io.File
import java.lang.reflect.Proxy
import kotlin.random.Random

/**
 * A permission the archive holds reads as held whoever is asked, and one it
 * does not hold never does. The rule is a phone's: an app holds what its own
 * manifest asks for, when that is granted at install (a normal permission of an
 * installed package, or its own normal or signature one) or by the player.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class GuestPermissionPropertyTest {
    private val app = RuntimeEnvironment.getApplication()
    private val granted = PackageManager.PERMISSION_GRANTED

    /** One phone, one container and one archive. */
    private inner class Setup(random: Random) {
        val own = OWN.associateWith { LEVELS.random(random) }
        val others = OTHERS.associateWith { LEVELS.random(random) }
        val asked = (PLATFORM + STORAGE + OWN + OTHERS + "com.nobody.permission.LOST").filter { random.nextInt(3) > 0 }
        val held = (PLATFORM + STORAGE).filter { random.nextBoolean() }
        val allFiles = random.nextBoolean()
        private val path = "/games/permissions.apk"
        val archive = ApplicationInfo().apply {
            packageName = ARCHIVE
            targetSdkVersion = listOf(10, 22, 23, 35).random(random)
        }
        val packages: GuestPackageManager
        val context: Context

        init {
            val shadow = shadowOf(app.packageManager)
            for ((permission, level) in others) shadow.addPermissionInfo(info(permission, level, "com.other"))
            shadow.installPackage(PackageInfo().apply {
                packageName = HOST
                applicationInfo = ApplicationInfo().apply { packageName = HOST }
                requestedPermissions = held.toTypedArray()
                requestedPermissionsFlags = IntArray(held.size) { PackageInfo.REQUESTED_PERMISSION_GRANTED }
            })
            shadow.setPackageArchiveInfo(path, PackageInfo().apply {
                packageName = ARCHIVE
                applicationInfo = archive
                requestedPermissions = asked.toTypedArray()
                permissions = own.map { (name, level) -> info(name, level, ARCHIVE) }.toTypedArray()
            })
            shadowOf(app.getSystemService(AppOpsManager::class.java)).setMode(
                "android:manage_external_storage", // AppOpsManager.OPSTR_MANAGE_EXTERNAL_STORAGE, hidden
                android.os.Process.myUid(),
                app.packageName,
                if (allFiles) AppOpsManager.MODE_ALLOWED else AppOpsManager.MODE_ERRORED,
            )
            assertEquals(allFiles, Environment.isExternalStorageManager())
            packages = GuestPackageManager(app.packageManager, archive, path, null, HOST, app.cacheDir)
            context = guestContext(Container(held.toSet()), path, archive)
        }

        /** What a phone answers. All files access is this container's stand-in for the storage permissions. */
        fun holds(permission: String): Boolean = permission in asked && when (permission) {
            in own -> own[permission] != PermissionInfo.PROTECTION_DANGEROUS
            in others -> others[permission] == PermissionInfo.PROTECTION_NORMAL
            in STORAGE -> allFiles || permission in held
            // An app from before Android 6 is never told that it lost one; ours hears it of the phone state.
            Manifest.permission.READ_PHONE_STATE -> archive.targetSdkVersion < 23 || permission in held
            else -> permission in held
        }

        override fun toString() = "target ${archive.targetSdkVersion}, asked $asked, held $held, own $own, others $others, all files $allFiles"
    }

    /** The container's own context: the platform's answers for its process. */
    private inner class Container(private val held: Set<String>) : ContextWrapper(app) {
        private fun answer(permission: String) = if (permission in held) granted else PackageManager.PERMISSION_DENIED
        override fun getPackageName() = HOST
        override fun checkPermission(permission: String, pid: Int, uid: Int) = answer(permission)
        override fun checkSelfPermission(permission: String) = answer(permission)
        override fun checkCallingOrSelfPermission(permission: String) = answer(permission)
        override fun enforcePermission(permission: String, pid: Int, uid: Int, message: String?) = enforce(permission)
        override fun enforceCallingOrSelfPermission(permission: String, message: String?) = enforce(permission)
        private fun enforce(permission: String) {
            if (permission !in held) throw SecurityException(permission)
        }
    }

    private fun info(permission: String, level: Int, definer: String) = PermissionInfo().apply {
        name = permission
        packageName = definer
        protectionLevel = level
    }

    private fun guestContext(container: Context, path: String, archive: ApplicationInfo): Context {
        val processes = GuestServiceProcesses.read(app, path)
        return GuestLauncher.GuestContext(
            container,
            app.resources,
            javaClass.classLoader!!,
            path,
            archive,
            null,
            app.getSystemService(DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY),
            ARCHIVE,
            startGuest = { false },
            services = GuestServices({ null }, { _, _, _ -> error("no services") }),
            slots = GuestSlots(app, path, ARCHIVE, processes, ownProcess = null),
            guestResourcesFor = { null },
        )
    }

    /** Every way Context answers, as one yes or no each. */
    private fun Context.answers(permission: String): Map<String, Boolean> {
        val pid = android.os.Process.myPid()
        val uid = android.os.Process.myUid()
        fun allowed(check: () -> Unit) = try {
            check()
            true
        } catch (refused: SecurityException) {
            false
        }
        return mapOf(
            "checkSelfPermission" to (checkSelfPermission(permission) == granted),
            "checkPermission" to (checkPermission(permission, pid, uid) == granted),
            "checkCallingOrSelfPermission" to (checkCallingOrSelfPermission(permission) == granted),
            "enforcePermission" to allowed { enforcePermission(permission, pid, uid, null) },
            "enforceCallingOrSelfPermission" to allowed { enforceCallingOrSelfPermission(permission, null) },
        )
    }

    @Before
    fun setUp() {
        ShadowEnvironment.addExternalDir(File(app.cacheDir, "external").path)
        val shadow = shadowOf(app.packageManager)
        shadow.setPackagesForUid(android.os.Process.myUid(), app.packageName)
        for (permission in PLATFORM) {
            val level = if (permission in DANGEROUS) PermissionInfo.PROTECTION_DANGEROUS else PermissionInfo.PROTECTION_NORMAL
            shadow.addPermissionInfo(info(permission, level, "android"))
        }
    }

    @Test
    fun thePackageManagerAnswersFromTheArchivesManifest() {
        var yes = 0
        forAll(300) { random ->
            val setup = Setup(random)
            for (permission in ALL) {
                // All files access also answers storage the archive never asked for: it can reach the files.
                if (permission in STORAGE && permission !in setup.asked && setup.allFiles) continue
                val expected = setup.holds(permission)
                assertEquals("$permission: $setup", expected, setup.packages.checkPermission(permission, ARCHIVE) == granted)
                if (expected && permission !in setup.held) yes++
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("granted at install: $yes", yes > 200)
    }

    @Test
    fun aContextAnswersLikeThePackageManagerForWhatIsAskedFor() = forAll(300) { random ->
        val setup = Setup(random)
        for (permission in setup.asked) {
            val expected = setup.holds(permission)
            for ((way, answer) in setup.context.answers(permission)) assertEquals("$way($permission): $setup", expected, answer)
        }
    }

    /** The container holds a pool of permissions for every archive; one this archive never asked for is not its own. */
    @Test
    fun aContextNeverGrantsWhatTheManifestDoesNotAskFor() = forAll(300) { random ->
        val setup = Setup(random)
        for (permission in ALL - setup.asked.toSet() - STORAGE) {
            for ((way, answer) in setup.context.answers(permission)) assertEquals("$way($permission): $setup", false, answer)
        }
    }

    private fun flags(setup: Setup): Map<String, Boolean> {
        val info = setup.packages.getPackageInfo(ARCHIVE, PackageManager.GET_PERMISSIONS)
        assertEquals(setup.asked, info.requestedPermissions!!.toList())
        return info.requestedPermissions!!.zip(info.requestedPermissionsFlags!!.map {
            (it and PackageInfo.REQUESTED_PERMISSION_GRANTED) != 0
        }).toMap()
    }

    @Test
    fun thePackageInfoSaysWhatIsGranted() = forAll(300) { random ->
        val setup = Setup(random)
        for ((permission, answer) in flags(setup)) {
            if (permission !in STORAGE || !setup.allFiles) assertEquals("$permission: $setup", setup.holds(permission), answer)
        }
    }

    /** Storage under all files access is granted in the package info too. */
    @Test
    fun thePackageInfoSaysStorageIsGranted() = forAll(300) { random ->
        val setup = Setup(random)
        for ((permission, answer) in flags(setup)) assertEquals("$permission: $setup", setup.holds(permission), answer)
    }

    private fun appOps(random: Random, permissions: List<String>) {
        val type = Class.forName("com.android.internal.app.IAppOpsService")
        val holds = permissions.filter { random.nextBoolean() }.toSet()
        val platform = Proxy.newProxyInstance(type.classLoader, arrayOf(type)) { _, method, args ->
            if (method.name == "checkOperation") {
                assertEquals("the platform knows only the container", BuildConfig.APPLICATION_ID, args[2])
                AppOpsManager.MODE_IGNORED
            } else {
                null
            }
        }
        val service = GuestAppOps.wrap(type, platform, ARCHIVE) { it in holds }
        val check = type.getMethod("checkOperation", Int::class.javaPrimitiveType, Int::class.javaPrimitiveType, String::class.java)
        val number = AppOpsManager::class.java.getMethod("strOpToOp", String::class.java)
        for (permission in permissions) {
            val op = number.invoke(null, checkNotNull(AppOpsManager.permissionToOp(permission)) { "no op for $permission" })
            val expected = if (permission in holds) AppOpsManager.MODE_ALLOWED else AppOpsManager.MODE_IGNORED
            assertEquals("op $op of $permission with $holds", expected, check.invoke(service, op, 10_000, ARCHIVE))
        }
    }

    /** The support library asks both: the permission, then its app op (ES File Explorer read "denied" from the second). */
    @Test
    fun anAppOpFollowsItsStoragePermission() = forAll(50) { random -> appOps(random, STORAGE.take(2)) }

    /** The same for the picture, video and sound permissions of Android 13 and 14. */
    @Test
    fun anAppOpFollowsItsMediaPermission() = forAll(50) { random -> appOps(random, STORAGE.drop(2)) }

    private companion object {
        const val ARCHIVE = "com.example.game"
        const val HOST = "dev.armbat.host"
        val DANGEROUS = listOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO, Manifest.permission.READ_PHONE_STATE)
        val PLATFORM = DANGEROUS + listOf(Manifest.permission.INTERNET, Manifest.permission.VIBRATE)
        val STORAGE = listOf(
            Manifest.permission.READ_EXTERNAL_STORAGE,
            Manifest.permission.WRITE_EXTERNAL_STORAGE,
            Manifest.permission.READ_MEDIA_AUDIO,
            Manifest.permission.READ_MEDIA_VIDEO,
            Manifest.permission.READ_MEDIA_IMAGES,
            Manifest.permission.READ_MEDIA_VISUAL_USER_SELECTED,
            Manifest.permission.ACCESS_MEDIA_LOCATION,
        )
        val OWN = List(3) { "$ARCHIVE.permission.P$it" }
        val OTHERS = List(3) { "com.other.permission.P$it" }
        val ALL = PLATFORM + STORAGE + OWN + OTHERS + "com.nobody.permission.LOST"
        val LEVELS = listOf(PermissionInfo.PROTECTION_NORMAL, PermissionInfo.PROTECTION_DANGEROUS, PermissionInfo.PROTECTION_SIGNATURE)
    }
}
