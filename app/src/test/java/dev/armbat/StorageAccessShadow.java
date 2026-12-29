// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import android.os.Environment;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowEnvironment;

/**
 * A phone where nobody granted all files access, unless a test sets it up
 * (ShadowEnvironment.addExternalDir and the app op). Robolectric has no storage
 * volume by itself, and Android's own code reads the first of none.
 * robolectric.properties gives it to every test.
 */
@Implements(Environment.class)
public class StorageAccessShadow extends ShadowEnvironment {
    @Implementation
    protected static boolean isExternalStorageManager() {
        try {
            return Shadow.<Boolean, Environment>directlyOn(Environment.class, "isExternalStorageManager");
        } catch (ArrayIndexOutOfBoundsException noVolume) {
            return false;
        }
    }
}
