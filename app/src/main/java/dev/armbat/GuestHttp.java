// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import java.io.IOException;
import java.net.MalformedURLException;
import java.net.URL;
import java.net.URLConnection;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/**
 * Where a guest's http address is opened. The app sends a guest's
 * {@code URL.openConnection()} here (GuestDex); the root module, which runs
 * the installed app's own classes, asks it from the http handler of the
 * process (module/src/fixes). Plain Java, so both build this one file.
 *
 * <p>Some game servers that still work have moved: the plain http address in
 * the archive answers with a redirect to https. The platform's
 * HttpURLConnection follows a redirect only within one protocol, so the guest
 * gets the empty 301 body instead of its file. Asphalt 8's installer reads
 * that as a file of 0 bytes, reports an error and starts over, for ever, while
 * the 1.4 GB it wants is still there behind the https address.
 *
 * <p>For the servers known to answer this way the connection is opened as
 * https from the start; the certificate is checked as for any other
 * connection. Every other address goes to the platform unchanged.
 */
public final class GuestHttp {
    // Each one measured: the same path and query over https reaches the same
    // file, and over http only a redirect to https. The module installs its
    // handler only in the packages java_fixes.cpp lists: add the game there too.
    private static final Set<String> MOVED_TO_HTTPS =
            new HashSet<>(Arrays.asList("dl.gameloft.com"));

    private static final int HTTP_PORT = 80;

    private static final Set<String> logged = Collections.synchronizedSet(new HashSet<>());

    private GuestHttp() {
    }

    public static URLConnection openConnection(URL url) throws IOException {
        return address(url).openConnection();
    }

    /** {@code url}, or its https form when its server only redirects there. */
    static URL address(URL url) throws MalformedURLException {
        if (!"http".equals(url.getProtocol()) || (url.getPort() != -1 && url.getPort() != HTTP_PORT)) {
            return url;
        }
        String host = url.getHost().toLowerCase(Locale.ROOT);
        if (!MOVED_TO_HTTPS.contains(host)) {
            return url;
        }
        if (logged.add(host)) {
            ArmbatLog.INSTANCE.i("Armbat", "http: " + host + " answers only over https; opening it there");
        }
        return new URL("https", url.getHost(), url.getFile());
    }
}
