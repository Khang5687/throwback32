// Throwback32 file, GPL-3; see COPYING.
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
        packages = GuestPackageManager(app.packageManager, archive, ARCHIVE_PATH, null, HOST)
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
     * A phone grants an app the normal and signature permissions it defines
     * itself; FIFA Mobile quit over its own C2D_MESSAGE being denied. A
     * permission another package defines (the Play Store's licence check)
     * keeps the container's answer, and the app's own dangerous one stays a
     * runtime grant.
     */
    @Test
    fun permissionsTheArchiveDefinesAreItsOwn() {
        val own = "$ARCHIVE.permission.C2D_MESSAGE"
        val ownDangerous = "$ARCHIVE.permission.READ_SAVES"
        val licence = "com.android.vending.CHECK_LICENSE"
        shadowOf(app.packageManager).setPackageArchiveInfo(
            DEFINING_PATH,
            PackageInfo().apply {
                packageName = ARCHIVE
                requestedPermissions = arrayOf(own, ownDangerous, licence)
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
        val defining = GuestPackageManager(app.packageManager, archive, DEFINING_PATH, null, HOST)

        assertEquals(PackageManager.PERMISSION_GRANTED, defining.checkPermission(own, ARCHIVE))
        assertEquals(PackageManager.PERMISSION_DENIED, defining.checkPermission(ownDangerous, ARCHIVE))
        assertEquals(PackageManager.PERMISSION_DENIED, defining.checkPermission(licence, ARCHIVE))
    }

    private companion object {
        const val HOST = "dev.armbat.host"
        const val ARCHIVE = "com.example.game"
        const val ARCHIVE_PATH = "/game.apk"
        const val DEFINING_PATH = "/defining.apk"
    }
}
