// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.location.Address
import android.location.Geocoder
import androidx.annotation.RequiresApi
import java.lang.reflect.Field

/**
 * Where a guest's Geocoder calls land.
 *
 * A Geocoder sends the package name of the context it was made with, and the
 * location service checks that name against the caller's uid: the archive's
 * name is not this uid's, so every lookup throws a SecurityException ("invalid
 * package com.opera.mini.native for uid 10411"; a phone's lookup only ever
 * throws IOException, which is what an archive catches). The geocoder is
 * given the container's name before its first lookup: Android 15 and newer
 * read it from the context they keep, older releases from the parameters
 * built in the constructor.
 *
 * Geocoder is a final class, so the calls are redirected ([GuestDex]) and not
 * its constructor; the receiver comes first.
 */
object GuestGeocoder {
    private const val TAG = "Armbat"

    private val context: Field? by lazy { find(Geocoder::class.java, "mContext") }
    private val params: Field? by lazy { find(Geocoder::class.java, "mParams") }

    private fun find(type: Class<*>, name: String): Field? =
        runCatching { GuestReflection.getDeclaredField(type, name).apply { isAccessible = true } }.getOrNull()

    /** [geocoder], asking as the container. */
    internal fun own(geocoder: Geocoder): Geocoder {
        val host = GuestPendingIntents.host ?: return geocoder
        runCatching {
            val asking = context
            if (asking != null) {
                if ((asking.get(geocoder) as Context?)?.packageName != host.packageName) {
                    asking.set(geocoder, host)
                }
                return geocoder
            }
            val built = checkNotNull(params) { "neither mContext nor mParams" }.get(geocoder) ?: return geocoder
            checkNotNull(find(built.javaClass, "mPackageName")) { "no mPackageName" }.set(built, host.packageName)
        }.onFailure { ArmbatLog.w(TAG, "geocoder: still asks as the archive: $it") }
        return geocoder
    }

    @Suppress("DEPRECATION")
    @JvmStatic
    fun getFromLocation(geocoder: Geocoder, latitude: Double, longitude: Double, maxResults: Int): List<Address>? =
        own(geocoder).getFromLocation(latitude, longitude, maxResults)

    @RequiresApi(33)
    @JvmStatic
    fun getFromLocation(
        geocoder: Geocoder,
        latitude: Double,
        longitude: Double,
        maxResults: Int,
        listener: Geocoder.GeocodeListener,
    ) = own(geocoder).getFromLocation(latitude, longitude, maxResults, listener)

    @Suppress("DEPRECATION")
    @JvmStatic
    fun getFromLocationName(geocoder: Geocoder, name: String, maxResults: Int): List<Address>? =
        own(geocoder).getFromLocationName(name, maxResults)

    @RequiresApi(33)
    @JvmStatic
    fun getFromLocationName(
        geocoder: Geocoder,
        name: String,
        maxResults: Int,
        listener: Geocoder.GeocodeListener,
    ) = own(geocoder).getFromLocationName(name, maxResults, listener)

    @Suppress("DEPRECATION")
    @JvmStatic
    fun getFromLocationName(
        geocoder: Geocoder,
        name: String,
        maxResults: Int,
        south: Double,
        west: Double,
        north: Double,
        east: Double,
    ): List<Address>? = own(geocoder).getFromLocationName(name, maxResults, south, west, north, east)

    @RequiresApi(33)
    @JvmStatic
    fun getFromLocationName(
        geocoder: Geocoder,
        name: String,
        maxResults: Int,
        south: Double,
        west: Double,
        north: Double,
        east: Double,
        listener: Geocoder.GeocodeListener,
    ) = own(geocoder).getFromLocationName(name, maxResults, south, west, north, east, listener)
}
