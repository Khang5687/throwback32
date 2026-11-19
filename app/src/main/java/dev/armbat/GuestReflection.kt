// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.lang.reflect.Field

/**
 * Where a guest's Class.getDeclaredField lands ([GuestDex]).
 *
 * The platform hides most of its private fields from a caller by that
 * caller's target SDK, and the archive's code runs in the container's process,
 * which targets the current one. A field an archive built for an older SDK
 * could still look up on a device is then missing: Adobe Reader's Calligraphy
 * reads LayoutInflater.mConstructorArgs (max-target-p), gets null and fails
 * every layout it inflates.
 *
 * A field the platform's own class does have is looked up again from a thread
 * the policy trusts ([GuestNatives.trustedDeclaredField]); everything else
 * answers exactly as Class.getDeclaredField does.
 */
object GuestReflection {
    // The loader of a platform class: Object's, whatever the runtime answers
    // for it (the boot class loader's instance on a device).
    private val platformLoader: ClassLoader? = Any::class.java.classLoader

    // Swapped by tests, which have no native library; a lambda, so the
    // natives object is only touched when a lookup needs it.
    internal var trusted: (Class<*>, String) -> Field? = { type, name ->
        GuestNatives.trustedDeclaredField(type, name)
    }

    @JvmStatic
    fun getDeclaredField(type: Class<*>, name: String): Field {
        try {
            return type.getDeclaredField(name)
        } catch (missing: NoSuchFieldException) {
            // A class of the archive's own, or of the container's, hides
            // nothing: the field is not there.
            if (type.classLoader !== platformLoader) {
                throw missing
            }
            return trusted(type, name) ?: throw missing
        }
    }
}
