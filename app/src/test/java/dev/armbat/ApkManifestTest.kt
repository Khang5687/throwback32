// Modified for Throwback32: the compiled XML writer is in CompiledXml.kt; the header an import reads.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ApkManifestTest {

    @Test
    fun picksLauncherDeclaredAfterHelperActivity() {
        assertEquals(
            "com.nvidia.residentevil5.UE3JavaDownloaderActivity",
            ApkManifest.launcherActivity(residentEvilShaped(utf8 = false)),
        )
    }

    @Test
    fun readsUtf8StringPool() {
        assertEquals(
            "com.nvidia.residentevil5.UE3JavaDownloaderActivity",
            ApkManifest.launcherActivity(residentEvilShaped(utf8 = true)),
        )
    }

    @Test
    fun prefersLauncherOverMainOnlyActivity() {
        val manifest = document(
            element(
                "manifest",
                element(
                    "application",
                    element(
                        "activity",
                        mapOf("name" to "com.example.Service"),
                        element("intent-filter", element("action", main())),
                    ),
                    element("activity", mapOf("name" to "com.example.Launcher"), launcherFilter()),
                ),
            ),
        )

        assertEquals("com.example.Launcher", ApkManifest.launcherActivity(manifest))
    }

    @Test
    fun skipsDisabledLauncher() {
        val manifest = document(
            element(
                "manifest",
                element(
                    "application",
                    element(
                        "activity",
                        mapOf("name" to "com.example.Disabled", "enabled" to false),
                        launcherFilter(),
                    ),
                    element("activity", mapOf("name" to "com.example.Launcher"), launcherFilter()),
                ),
            ),
        )

        assertEquals("com.example.Launcher", ApkManifest.launcherActivity(manifest))
    }

    @Test
    fun followsAliasTarget() {
        val manifest = document(
            element(
                "manifest",
                element(
                    "application",
                    element("activity", mapOf("name" to "com.example.Target")),
                    element(
                        "activity-alias",
                        mapOf("name" to "com.example.Alias", "targetActivity" to "com.example.Target"),
                        launcherFilter(),
                    ),
                ),
            ),
        )

        assertEquals("com.example.Target", ApkManifest.launcherActivity(manifest))
    }

    @Test
    fun expandsRelativeComponentName() {
        val manifest = document(
            element(
                "manifest",
                mapOf("package" to "com.example"),
                element(
                    "application",
                    element("activity", mapOf("name" to ".Main"), launcherFilter()),
                ),
            ),
        )

        assertEquals("com.example.Main", ApkManifest.launcherActivity(manifest))
    }

    @Test
    fun manifestWithoutEntryPointAnswersNothing() {
        val manifest = document(
            element(
                "manifest",
                element(
                    "application",
                    element("activity", mapOf("name" to "com.example.Helper")),
                ),
            ),
        )

        assertNull(ApkManifest.launcherActivity(manifest))
    }

    @Test
    fun malformedManifestAnswersNothing() {
        assertNull(ApkManifest.launcherActivity(byteArrayOf(1, 2, 3)))
    }

    @Test
    fun headerSaysWhatAnImportNeeds() {
        val manifest = document(
            element(
                "manifest",
                mapOf("package" to "com.example", "versionCode" to 7, "versionName" to "1.2", "isSplitRequired" to true),
                element("uses-sdk", mapOf("minSdkVersion" to 19)),
                element("application"),
            ),
        )

        assertEquals(ApkManifest.Header("com.example", null, 7, "1.2", 19, true), ApkManifest.header(manifest))
    }

    @Test
    fun headerNamesASplit() {
        val manifest = document(
            element("manifest", mapOf("package" to "com.example", "split" to "config.xhdpi"), element("application")),
        )

        assertEquals("config.xhdpi", ApkManifest.header(manifest)?.split)
        assertNull(ApkManifest.header(byteArrayOf(1, 2, 3)))
    }

    /** The shape Resident Evil 5 has: a Play Games wrapper first, the launcher second. */
    private fun residentEvilShaped(utf8: Boolean): ByteArray = document(
        utf8 = utf8,
        root = element(
            "manifest",
            element(
                "application",
                element("activity", mapOf("name" to "com.nvidia.residentevil5.NvidiaGPGS")),
                element(
                    "activity",
                    mapOf("name" to "com.nvidia.residentevil5.UE3JavaDownloaderActivity"),
                    launcherFilter(),
                ),
            ),
        ),
    )

    private fun launcherFilter(): Node = element(
        "intent-filter",
        element("action", main()),
        element("category", mapOf("name" to "android.intent.category.LAUNCHER")),
    )

    private fun main(): Map<String, String> =
        mapOf("name" to "android.intent.action.MAIN")
}
