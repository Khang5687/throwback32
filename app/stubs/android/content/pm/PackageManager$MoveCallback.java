// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.content.pm;

/**
 * Compile-time stand-in for a platform type that android.jar hides. It names a
 * parameter of a hidden PackageManager method that GuestPackageManager
 * forwards; it is never packaged, and the runtime uses the platform class.
 */
// The platform's nested PackageManager.MoveCallback; a top-level class with
// the same binary name gives the compiler the same descriptor.
public abstract class PackageManager$MoveCallback {
}
