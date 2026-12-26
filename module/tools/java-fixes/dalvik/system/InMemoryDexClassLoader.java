// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dalvik.system;

import java.net.MalformedURLException;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.ByteBuffer;
import java.nio.file.Path;

/**
 * Android's class of this name, for a JVM on the PC (java-fixes-test.sh): it
 * checks that it was given a dex, and answers with the same classes compiled
 * for the JVM, from the folders of the property tb32.fixes.classes.
 */
public final class InMemoryDexClassLoader extends URLClassLoader {
    /** How often a dex was loaded in this process. */
    public static int loads;

    public InMemoryDexClassLoader(ByteBuffer dex, ClassLoader parent) {
        super(folders(), parent);
        if (dex.remaining() < 112 || dex.get(0) != 'd' || dex.get(1) != 'e' || dex.get(2) != 'x' || dex.get(3) != '\n') {
            throw new IllegalArgumentException("not a dex, " + dex.remaining() + " bytes");
        }
        loads++;
    }

    @Override protected Class<?> loadClass(String name, boolean resolve) throws ClassNotFoundException {
        return name.startsWith("android.net.NetworkInfo") ? Class.forName(name) : super.loadClass(name, resolve);
    }

    private static URL[] folders() {
        String[] names = System.getProperty("tb32.fixes.classes").split(":");
        URL[] urls = new URL[names.length];
        for (int i = 0; i < names.length; i++) {
            try {
                urls[i] = Path.of(names[i]).toUri().toURL();
            } catch (MalformedURLException impossible) {
                throw new AssertionError(impossible);
            }
        }
        return urls;
    }
}
