// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.pm.PackageItemInfo
import android.content.pm.PackageManager
import android.graphics.drawable.Drawable

/**
 * Where a guest's `PackageItemInfo.loadIcon(PackageManager)` lands ([GuestDex]).
 *
 * The platform's loadIcon calls back into the manager it is given, through a
 * hidden method. AOSP's is loadItemIcon(PackageItemInfo, ApplicationInfo),
 * which [GuestPackageManager] has. A maker's framework may use another one:
 * Samsung's Android 17 does, and the base class answers "loadItemIcon() not
 * implemented in subclass". [GuestPackageManager]'s own loadItemIcon asks the
 * container's manager for the icon, so asking that one from the start gives
 * the same icon whatever the method is called.
 */
object GuestIcons {

    @JvmStatic
    fun loadIcon(item: PackageItemInfo, manager: PackageManager): Drawable? =
        item.loadIcon((manager as? GuestPackageManager)?.platform() ?: manager)
}
