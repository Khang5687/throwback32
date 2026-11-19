// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package android.content;

/**
 * Compile-time stand-in for a platform type that android.jar hides. It names
 * the provider handle of ContentResolver's hidden acquire and release methods,
 * which GuestContentResolver overrides; it is never packaged, and the runtime
 * uses the platform interface.
 */
public interface IContentProvider extends android.os.IInterface {
}
