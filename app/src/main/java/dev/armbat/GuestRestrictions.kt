// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.RestrictionEntry
import android.content.RestrictionsManager
import android.content.res.Resources
import android.content.res.XmlResourceParser
import android.os.Bundle
import android.os.UserManager
import android.util.Xml
import org.xmlpull.v1.XmlPullParser

/**
 * Where a guest's managed-configuration lookups for its own package land
 * ([GuestDex]).
 *
 * The archive is not installed: the platform answers these calls by the
 * package name, and the archive's name is not the calling process's.
 * - UserManager.getApplicationRestrictions(<own package>) throws "Only system
 *   may: get application restrictions for other user/app" (Dropbox, through
 *   Play services' helper, at every start).
 * - RestrictionsManager.getManifestRestrictions(<own package>) throws
 *   IllegalArgumentException "No such package" (Adobe Reader's EMM check in
 *   its viewer's onResume, which ended the activity).
 *
 * The guest runs as the container, so an administrator's configuration for it
 * is the container's: that is what the first call answers. The second reads
 * the archive's own manifest declaration, as the platform does for an
 * installed package. Any other package goes to the platform unchanged.
 */
object GuestRestrictions {

    /** The guest's context, set when its Application is made ([GuestLauncher.guestApplication]). */
    @Volatile
    internal var context: Context? = null

    private const val TAG_RESTRICTION = "restriction"

    // Sorted: obtainStyledAttributes needs ascending attribute ids.
    private val ATTRIBUTES = intArrayOf(
        android.R.attr.title,
        android.R.attr.key,
        android.R.attr.description,
        android.R.attr.entries,
        android.R.attr.defaultValue,
        android.R.attr.entryValues,
        android.R.attr.restrictionType,
    ).sortedArray()

    private fun own(packageName: String?): Boolean =
        packageName != null && GuestProcess.guestPackage.isNotEmpty() && packageName == GuestProcess.guestPackage

    @JvmStatic
    fun getApplicationRestrictions(manager: UserManager, packageName: String?): Bundle? =
        manager.getApplicationRestrictions(
            if (own(packageName)) BuildConfig.APPLICATION_ID else packageName,
        )

    @JvmStatic
    fun getManifestRestrictions(manager: RestrictionsManager, packageName: String?): List<RestrictionEntry>? {
        val guest = context
        if (!own(packageName) || guest == null) {
            return manager.getManifestRestrictions(packageName)
        }
        val declared = guest.packageManager
            .getApplicationInfo(packageName!!, android.content.pm.PackageManager.GET_META_DATA)
            .metaData
        if (declared == null || !declared.containsKey(RestrictionsManager.META_DATA_APP_RESTRICTIONS)) {
            return null
        }
        val id = declared.getInt(RestrictionsManager.META_DATA_APP_RESTRICTIONS)
        // As the platform: a declaration it cannot read declares nothing.
        return try {
            guest.resources.getXml(id).use { read(guest, it) }
        } catch (unreadable: org.xmlpull.v1.XmlPullParserException) {
            ArmbatLog.w("Armbat", "restrictions: $packageName", unreadable)
            null
        } catch (unreadable: java.io.IOException) {
            ArmbatLog.w("Armbat", "restrictions: $packageName", unreadable)
            null
        }
    }

    /** The platform's RestrictionsManager.loadManifestRestrictions, against the guest's resources. */
    internal fun read(context: Context, xml: XmlResourceParser): List<RestrictionEntry> {
        val entries = ArrayList<RestrictionEntry>()
        var tag = xml.next()
        while (tag != XmlPullParser.END_DOCUMENT) {
            if (tag == XmlPullParser.START_TAG) {
                element(context, xml)?.let(entries::add)
            }
            tag = xml.next()
        }
        return entries
    }

    private fun element(context: Context, xml: XmlResourceParser): RestrictionEntry? {
        if (xml.name != TAG_RESTRICTION) {
            return null
        }
        val values = context.obtainStyledAttributes(Xml.asAttributeSet(xml), ATTRIBUTES)
        try {
            val type = values.getInt(index(android.R.attr.restrictionType), -1)
            val key = values.getString(index(android.R.attr.key))
            if (type == -1 || key == null) {
                return null
            }
            val entry = RestrictionEntry(type, key)
            entry.title = values.getString(index(android.R.attr.title))
            entry.description = values.getString(index(android.R.attr.description))
            val choices = values.getResourceId(index(android.R.attr.entries), 0)
            if (choices != 0) {
                entry.choiceEntries = context.resources.getStringArray(choices)
            }
            val choiceValues = values.getResourceId(index(android.R.attr.entryValues), 0)
            if (choiceValues != 0) {
                entry.choiceValues = context.resources.getStringArray(choiceValues)
            }
            val default = index(android.R.attr.defaultValue)
            when (type) {
                RestrictionEntry.TYPE_NULL, RestrictionEntry.TYPE_STRING, RestrictionEntry.TYPE_CHOICE ->
                    entry.selectedString = values.getString(default)
                RestrictionEntry.TYPE_INTEGER -> entry.intValue = values.getInt(default, 0)
                RestrictionEntry.TYPE_MULTI_SELECT -> {
                    val array = values.getResourceId(default, 0)
                    if (array != 0) {
                        entry.allSelectedStrings = context.resources.getStringArray(array)
                    }
                }
                RestrictionEntry.TYPE_BOOLEAN -> entry.selectedState = values.getBoolean(default, false)
                RestrictionEntry.TYPE_BUNDLE, RestrictionEntry.TYPE_BUNDLE_ARRAY -> {
                    val depth = xml.depth
                    val children = ArrayList<RestrictionEntry>()
                    var tag = xml.next()
                    while (tag != XmlPullParser.END_DOCUMENT &&
                        (tag != XmlPullParser.END_TAG || xml.depth > depth)
                    ) {
                        if (tag == XmlPullParser.START_TAG) {
                            element(context, xml)?.let(children::add)
                        }
                        tag = xml.next()
                    }
                    entry.restrictions = children.toTypedArray()
                }
            }
            return entry
        } catch (missing: Resources.NotFoundException) {
            ArmbatLog.w("Armbat", "restrictions: ${xml.positionDescription}", missing)
            return null
        } finally {
            values.recycle()
        }
    }

    private fun index(attribute: Int): Int = ATTRIBUTES.indexOf(attribute)
}
