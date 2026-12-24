// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.pm.ActivityInfo
import android.content.pm.ApplicationInfo
import android.content.pm.PackageItemInfo
import android.content.pm.PackageManager
import android.content.pm.ProviderInfo
import android.content.pm.ServiceInfo
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.Drawable
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.ReferenceInstruction
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** A guest that asks an item for its icon, on a phone whose framework calls a hidden method only its own manager has. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31], application = Application::class)
class GuestIconsTest {
    private val app = RuntimeEnvironment.getApplication()
    private val picture = ColorDrawable(0xff00ff)

    /** The maker's loadIcon: any manager but the platform's lacks the method it calls. */
    private inner class Item : PackageItemInfo() {
        var asked: PackageManager? = null

        override fun loadIcon(pm: PackageManager): Drawable {
            asked = pm
            if (pm is GuestPackageManager) throw UnsupportedOperationException("loadItemIcon() not implemented in subclass")
            return picture
        }
    }

    @Test
    fun theIconComesFromThePlatformsManager() {
        val archive = ApplicationInfo().apply { packageName = "com.example.game" }
        val guest = GuestPackageManager(app.packageManager, archive, "/games/a.apk", null, app.packageName, app.cacheDir)
        for (manager in listOf(guest, app.packageManager)) {
            val item = Item()
            assertSame(picture, GuestIcons.loadIcon(item, manager))
            assertSame(app.packageManager, item.asked)
        }
    }

    // A dex names the class of the item it holds; a super call stays the subclass's own.
    @Test
    fun everyKindOfItemMoves() {
        val none = GuestDex.Lineage(emptyList())
        val manager = PackageManager::class.java.descriptorString()
        val drawable = Drawable::class.java.descriptorString()
        val kinds = listOf(PackageItemInfo::class, ApplicationInfo::class, ActivityInfo::class, ServiceInfo::class, ProviderInfo::class)
        for (kind in kinds.map { it.java.descriptorString() }) {
            for (name in listOf("loadIcon", "loadLogo")) {
                val call = ImmutableMethodReference(kind, name, listOf(manager), drawable)
                val moved = GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 2, 3, 4, 0, 0, 0, call), none)
                if (name == "loadLogo") {
                    assertNull(moved)
                    continue
                }
                assertEquals(Opcode.INVOKE_STATIC, moved!!.opcode)
                val target = (moved as ReferenceInstruction).reference as MethodReference
                val found = GuestIcons::class.java.getMethod("loadIcon", PackageItemInfo::class.java, PackageManager::class.java)
                assertEquals(GuestIcons::class.java.descriptorString(), target.definingClass)
                assertEquals(found.parameterTypes.map { it.descriptorString() }, target.parameterTypes.map { it.toString() })
                assertEquals(found.returnType.descriptorString(), target.returnType)
                assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_SUPER, 2, 3, 4, 0, 0, 0, call), none))
            }
        }
    }
}
