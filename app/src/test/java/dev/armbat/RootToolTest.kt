// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * Root mode on KernelSU, Magisk and APatch: the module's switch per tool (as
 * module/phone/toggle.sh), the tool from the probe's output, and the manager
 * the "allow root" banner and the module notice open.
 */
class RootToolTest {
    private val prop = "id=throwback32\nversion=0.2.2\nversionCode=4\n"

    @Test
    fun kernelSuSwitchIsKsud() {
        assertEquals("ksud module enable throwback32", RootTool.KSU.switchScript("throwback32", true))
        assertEquals("ksud module disable throwback32", RootTool.KSU.switchScript("throwback32", false))
    }

    @Test
    fun apatchSwitchIsApd() {
        assertEquals("/data/adb/apd module enable throwback32", RootTool.APATCH.switchScript("throwback32", true))
        assertEquals("/data/adb/apd module disable throwback32", RootTool.APATCH.switchScript("throwback32", false))
    }

    @Test
    fun magiskSwitchIsTheDisableFile() {
        assertEquals("rm -f /data/adb/modules/throwback32/disable", RootTool.MAGISK.switchScript("throwback32", true))
        assertEquals("touch /data/adb/modules/throwback32/disable", RootTool.MAGISK.switchScript("throwback32", false))
    }

    @Test
    fun probeOutputNamesTheTool() {
        assertEquals(RootTool.KSU, RootModule.parseState(prop + "tb32.tool=ksu\n")?.tool)
        assertEquals(RootTool.MAGISK, RootModule.parseState(prop + "tb32.tool=magisk\n")?.tool)
        assertEquals(RootTool.APATCH, RootModule.parseState(prop + "tb32.tool=apatch\n")?.tool)
        assertNull(RootModule.parseState(prop + "tb32.tool=\n")?.tool)
    }

    @Test
    fun kernelSuManagerByPackageOrHiddenLabel() {
        assertEquals(RootTool.KSU to "com.rifsxd.ksunext", RootTool.manager(listOf("com.rifsxd.ksunext" to "KernelSU Next"), RootTool.KSU))
        // KernelSU-Next hidden under a random package name (the OnePlus 13).
        val hidden = listOf("com.android.chrome" to "Chrome", "kqvdie.zeykvw.hpbcyd" to "KernelSU-Next")
        assertEquals(RootTool.KSU to "kqvdie.zeykvw.hpbcyd", RootTool.manager(hidden, RootTool.KSU))
    }

    @Test
    fun magiskManagerByPackageOrHiddenLabel() {
        assertEquals(RootTool.MAGISK to "com.topjohnwu.magisk", RootTool.manager(listOf("com.topjohnwu.magisk" to "Magisk"), RootTool.MAGISK))
        // Magisk's "hide the app" gives the stub a random package name; its label stays "Magisk" unless renamed.
        assertEquals(RootTool.MAGISK to "io.abc.xyz", RootTool.manager(listOf("io.abc.xyz" to "Magisk"), RootTool.MAGISK))
    }

    @Test
    fun apatchManagerByPackage() {
        assertEquals(RootTool.APATCH to "me.bmax.apatch", RootTool.manager(listOf("me.bmax.apatch" to "APatch"), RootTool.APATCH))
    }

    @Test
    fun knownToolNeverOpensAnotherToolsManager() {
        assertNull(RootTool.manager(listOf("com.topjohnwu.magisk" to "Magisk"), RootTool.KSU))
    }

    @Test
    fun unknownToolTakesAnyManager() {
        assertEquals(RootTool.APATCH to "me.bmax.apatch", RootTool.manager(listOf("me.bmax.apatch" to "APatch"), null))
        assertNull(RootTool.manager(listOf("com.android.chrome" to "Chrome"), null))
    }
}
