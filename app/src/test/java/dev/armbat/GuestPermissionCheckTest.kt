// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.Manifest
import android.app.AppOpsManager
import android.content.pm.ApplicationInfo
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.os.Environment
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

/**
 * An archive asks PackageManager.checkPermission(permission, its own package)
 * before it uses the network (Google Mobile Ads in Hill Climb Racing). The
 * archive is not installed, so the platform denied everything; a phone answers
 * from what the archive requests and holds.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestPermissionCheckTest {
    private val app = RuntimeEnvironment.getApplication()
    private lateinit var packages: GuestPackageManager

    @Before
    fun setUp() {
        val shadow = shadowOf(app.packageManager)
        // The container holds INTERNET and ACCESS_WIFI_STATE; CAMERA is
        // declared but not granted. (Robolectric grants every permission the
        // test application itself declares, so the container is a package of
        // its own here.)
        shadow.installPackage(
            PackageInfo().apply {
                packageName = HOST
                applicationInfo = ApplicationInfo().apply { packageName = HOST }
                requestedPermissions = arrayOf(
                    Manifest.permission.INTERNET,
                    Manifest.permission.CAMERA,
                    Manifest.permission.ACCESS_WIFI_STATE,
                )
                requestedPermissionsFlags = intArrayOf(
                    PackageInfo.REQUESTED_PERMISSION_GRANTED,
                    0,
                    PackageInfo.REQUESTED_PERMISSION_GRANTED,
                )
            },
        )
        // The archive requests INTERNET, CAMERA and storage, not
        // ACCESS_WIFI_STATE.
        shadow.setPackageArchiveInfo(
            ARCHIVE_PATH,
            PackageInfo().apply {
                packageName = ARCHIVE
                requestedPermissions = arrayOf(
                    Manifest.permission.INTERNET,
                    Manifest.permission.CAMERA,
                    Manifest.permission.READ_EXTERNAL_STORAGE,
                )
            },
        )
        val archive = ApplicationInfo().apply { packageName = ARCHIVE }
        packages = GuestPackageManager(app.packageManager, archive, ARCHIVE_PATH, null, HOST, app.cacheDir)
    }

    @Test
    fun archivePermissionFollowsItsManifestAndTheContainersGrant() {
        assertEquals(PackageManager.PERMISSION_GRANTED, packages.checkPermission(Manifest.permission.INTERNET, ARCHIVE))
        // Requested but not granted to the container: the runtime answer.
        assertEquals(PackageManager.PERMISSION_DENIED, packages.checkPermission(Manifest.permission.CAMERA, ARCHIVE))
        // Not in the archive's manifest: denied, as for an app that never
        // asked, although the container holds it.
        assertEquals(
            PackageManager.PERMISSION_DENIED,
            packages.checkPermission(Manifest.permission.ACCESS_WIFI_STATE, ARCHIVE),
        )
    }

    /**
     * All files access stands in for the storage permissions only; it used to
     * answer every permission of the archive "granted", camera included.
     */
    @Test
    fun allFilesAccessGrantsStorageOnly() {
        // isExternalStorageManager asks about the first external volume.
        ShadowEnvironment.addExternalDir(java.io.File(app.cacheDir, "external").path)
        val uid = android.os.Process.myUid()
        shadowOf(app.packageManager).setPackagesForUid(uid, app.packageName)
        shadowOf(app.getSystemService(AppOpsManager::class.java)).setMode(
            "android:manage_external_storage", // AppOpsManager.OPSTR_MANAGE_EXTERNAL_STORAGE, hidden
            uid,
            app.packageName,
            AppOpsManager.MODE_ALLOWED,
        )
        assertTrue(Environment.isExternalStorageManager())

        assertEquals(
            PackageManager.PERMISSION_GRANTED,
            packages.checkPermission(Manifest.permission.READ_EXTERNAL_STORAGE, ARCHIVE),
        )
        assertEquals(PackageManager.PERMISSION_DENIED, packages.checkPermission(Manifest.permission.CAMERA, ARCHIVE))
    }

    /**
     * A phone grants an app at install the normal and signature permissions
     * it defines itself and the normal ones an installed package defines;
     * FIFA Mobile quit over its own C2D_MESSAGE and the Play Store's
     * CHECK_LICENSE being denied. Dangerous ones stay runtime grants, another
     * package's signature permission is not granted, an undefined one is not
     * granted, and a platform permission the container does not hold keeps
     * its "denied" because the platform enforces it against the container.
     */
    @Test
    fun permissionsAPhoneGrantsAtInstall() {
        val own = "$ARCHIVE.permission.C2D_MESSAGE"
        val ownDangerous = "$ARCHIVE.permission.READ_SAVES"
        val licence = "com.android.vending.CHECK_LICENSE"
        val storeSignature = "com.android.vending.TB32_SIGNATURE"
        val storeDangerous = "com.android.vending.TB32_DANGEROUS"
        val platformNormal = "android.permission.TB32_NORMAL"
        val undefined = "com.example.other.permission.UNDEFINED"
        val manager = shadowOf(app.packageManager)
        fun define(permission: String, owner: String, protection: Int) =
            manager.addPermissionInfo(
                android.content.pm.PermissionInfo().apply {
                    name = permission
                    packageName = owner
                    protectionLevel = protection
                },
            )
        define(licence, "com.android.vending", android.content.pm.PermissionInfo.PROTECTION_NORMAL)
        define(storeSignature, "com.android.vending", android.content.pm.PermissionInfo.PROTECTION_SIGNATURE)
        define(storeDangerous, "com.android.vending", android.content.pm.PermissionInfo.PROTECTION_DANGEROUS)
        define(platformNormal, "android", android.content.pm.PermissionInfo.PROTECTION_NORMAL)
        manager.setPackageArchiveInfo(
            DEFINING_PATH,
            PackageInfo().apply {
                packageName = ARCHIVE
                requestedPermissions = arrayOf(
                    own, ownDangerous, licence, storeSignature, storeDangerous, platformNormal, undefined,
                )
                permissions = arrayOf(
                    android.content.pm.PermissionInfo().apply {
                        name = own
                        protectionLevel = android.content.pm.PermissionInfo.PROTECTION_SIGNATURE
                    },
                    android.content.pm.PermissionInfo().apply {
                        name = ownDangerous
                        protectionLevel = android.content.pm.PermissionInfo.PROTECTION_DANGEROUS
                    },
                )
            },
        )
        val archive = ApplicationInfo().apply { packageName = ARCHIVE }
        val defining = GuestPackageManager(app.packageManager, archive, DEFINING_PATH, null, HOST, app.cacheDir)

        assertEquals(PackageManager.PERMISSION_GRANTED, defining.checkPermission(own, ARCHIVE))
        assertEquals(PackageManager.PERMISSION_GRANTED, defining.checkPermission(licence, ARCHIVE))
        for (denied in listOf(ownDangerous, storeSignature, storeDangerous, platformNormal, undefined)) {
            assertEquals(denied, PackageManager.PERMISSION_DENIED, defining.checkPermission(denied, ARCHIVE))
        }
        // The archive's PackageInfo shows the same grants.
        @Suppress("DEPRECATION")
        val info = defining.getPackageInfo(ARCHIVE, PackageManager.GET_PERMISSIONS)
        val flags = info.requestedPermissions!!.zip(info.requestedPermissionsFlags!!.toList()).toMap()
        assertEquals(PackageInfo.REQUESTED_PERMISSION_GRANTED, flags.getValue(licence) and PackageInfo.REQUESTED_PERMISSION_GRANTED)
        assertEquals(0, flags.getValue(storeDangerous) and PackageInfo.REQUESTED_PERMISSION_GRANTED)
    }

    private companion object {
        const val HOST = "dev.armbat.host"
        const val ARCHIVE = "com.example.game"
        const val ARCHIVE_PATH = "/game.apk"
        const val DEFINING_PATH = "/defining.apk"
    }
}
