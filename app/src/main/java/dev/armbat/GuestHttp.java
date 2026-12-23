// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.MalformedURLException;
import java.net.ProtocolException;
import java.net.Proxy;
import java.net.URL;
import java.net.URLConnection;
import java.security.Permission;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * A guest's http connection, which also follows a redirect from http to
 * https. The app sends a guest's {@code URL.openConnection()} here (GuestDex);
 * the root module, which runs the installed app's own classes, asks it from
 * the http handler of the process (module/src/fixes). Plain Java, so both
 * build this one file.
 *
 * <p>Some game servers that still work have moved: the plain http address in
 * the archive answers with a redirect to https. The platform's
 * HttpURLConnection follows a redirect only within one protocol, so the guest
 * gets the empty 301 body instead of its file. Asphalt 8's installer reads
 * that as a file of 0 bytes, reports an error and starts over, for ever, while
 * the 1.4 GB it wants is still there behind the https address.
 *
 * <p>The guest's address is opened as it is, never as https from the start:
 * the same server sends Cars: Fast as Lightning on to another plain http
 * address, and from https to http nobody follows. The platform follows all it
 * does today, and only the step it refuses is taken here. The certificate is
 * checked as for any other connection.
 */
public final class GuestHttp {
    private static final Set<String> logged = Collections.synchronizedSet(new HashSet<>());

    private GuestHttp() {
    }

    public static URLConnection openConnection(URL url) throws IOException {
        return following(url.openConnection(), null);
    }

    /**
     * {@code opened}, not connected yet, and its redirect to https when there
     * is one, through {@code proxy} unless that is null. Only the platform's
     * own http connection: a guest's own network library follows by its own
     * rules, and the guest may cast what that opened.
     */
    static URLConnection following(URLConnection opened, Proxy proxy) {
        return opened instanceof HttpURLConnection
                && "http".equals(opened.getURL().getProtocol())
                && opened.getClass().getClassLoader() == HttpURLConnection.class.getClassLoader()
                ? new Following((HttpURLConnection) opened, proxy) : opened;
    }

    /**
     * The platform's connection, and after a redirect to https the one there:
     * as on the platform, the guest then sees the last answer and its address.
     */
    private static final class Following extends HttpURLConnection {
        private final Proxy proxy;
        /** What the guest set: the platform does not tell once it is connected. */
        private final List<String[]> requestHeaders = new ArrayList<>();
        private volatile HttpURLConnection current; // disconnect() may come from another thread
        private boolean answered;
        private IOException failure;

        Following(HttpURLConnection opened, Proxy proxy) {
            super(opened.getURL());
            current = opened;
            this.proxy = proxy;
        }

        /** The connection with the last answer, or the reason there is none, the same one each time. */
        private HttpURLConnection answer() throws IOException {
            if (failure != null) {
                throw failure;
            }
            if (!answered) {
                try {
                    URL moved = movedToHttps();
                    if (moved != null) {
                        follow(moved);
                    }
                    answered = true;
                } catch (IOException error) {
                    failure = error;
                    throw error;
                }
            }
            return current;
        }

        /** Where the answer sends a GET or HEAD on to https; null when it does not. */
        private URL movedToHttps() throws IOException {
            boolean reads = !current.getDoOutput()
                    && (current.getRequestMethod().equals("GET") || current.getRequestMethod().equals("HEAD"));
            int code = current.getResponseCode();
            // The codes the platform follows within one protocol.
            if (!reads || !current.getInstanceFollowRedirects()
                    || !(code >= 300 && code <= 303 || code == 307 || code == 308)) {
                return null;
            }
            String location = current.getHeaderField("Location");
            if (location == null) {
                return null;
            }
            try {
                URL next = new URL(current.getURL(), location);
                return next.getProtocol().equals("https") ? next : null;
            } catch (MalformedURLException notAnAddress) {
                return null;
            }
        }

        // From here on it is https, which the platform follows alone: this
        // step happens once, and the platform's limit holds on either side.
        private void follow(URL moved) throws IOException {
            HttpURLConnection next =
                    (HttpURLConnection) (proxy == null ? moved.openConnection() : moved.openConnection(proxy));
            next.setRequestMethod(current.getRequestMethod());
            next.setInstanceFollowRedirects(true);
            next.setConnectTimeout(current.getConnectTimeout());
            next.setReadTimeout(current.getReadTimeout());
            next.setUseCaches(current.getUseCaches());
            next.setDoInput(current.getDoInput());
            next.setAllowUserInteraction(current.getAllowUserInteraction());
            next.setIfModifiedSince(current.getIfModifiedSince());
            boolean sameHost = moved.getHost().equalsIgnoreCase(url.getHost());
            for (String[] header : requestHeaders) {
                if (sameHost || !isForOneHost(header[0])) {
                    next.addRequestProperty(header[0], header[1]);
                }
            }
            if (logged.add(url.getHost())) {
                ArmbatLog.INSTANCE.i("Armbat", "http: " + url.getHost() + " sends this on to https ("
                        + moved.getHost() + "); following");
            }
            HttpURLConnection left = current;
            current = next;
            try {
                left.getInputStream().close();
            } catch (IOException nothingToClose) {
                // It has no body to read; the answer is the next one's.
            }
            next.getResponseCode();
        }

        private static boolean isForOneHost(String header) {
            return header.equalsIgnoreCase("Authorization") || header.equalsIgnoreCase("Cookie")
                    || header.equalsIgnoreCase("Host");
        }

        /** {@link #answer}, or null where the platform keeps the reason to itself. */
        private HttpURLConnection answerOrNull() {
            try {
                return answer();
            } catch (IOException kept) {
                return null;
            }
        }

        // The answer. What is not here (getContentLength, getHeaderFieldInt,
        // getContent and so on) asks these.

        @Override
        public int getResponseCode() throws IOException {
            return answer().getResponseCode();
        }

        @Override
        public String getResponseMessage() throws IOException {
            return answer().getResponseMessage();
        }

        @Override
        public String getHeaderField(String name) {
            HttpURLConnection answer = answerOrNull();
            return answer == null ? null : answer.getHeaderField(name);
        }

        @Override
        public String getHeaderField(int position) {
            HttpURLConnection answer = answerOrNull();
            return answer == null ? null : answer.getHeaderField(position);
        }

        @Override
        public String getHeaderFieldKey(int position) {
            HttpURLConnection answer = answerOrNull();
            return answer == null ? null : answer.getHeaderFieldKey(position);
        }

        @Override
        public Map<String, List<String>> getHeaderFields() {
            HttpURLConnection answer = answerOrNull();
            return answer == null ? Collections.emptyMap() : answer.getHeaderFields();
        }

        @Override
        public InputStream getInputStream() throws IOException {
            // Without doInput the platform refuses before it asks the server.
            return (getDoInput() ? answer() : current).getInputStream();
        }

        @Override
        public InputStream getErrorStream() {
            HttpURLConnection answer = answerOrNull();
            return answer == null ? null : answer.getErrorStream();
        }

        // The connection.

        @Override
        public void connect() throws IOException {
            current.connect();
        }

        @Override
        public void disconnect() {
            current.disconnect();
        }

        @Override
        public boolean usingProxy() {
            return current.usingProxy();
        }

        @Override
        public Permission getPermission() throws IOException {
            return current.getPermission();
        }

        @Override
        public OutputStream getOutputStream() throws IOException {
            return current.getOutputStream();
        }

        @Override
        public URL getURL() {
            return current.getURL();
        }

        @Override
        public String toString() {
            return current.toString();
        }

        // The request.

        @Override
        public void setRequestProperty(String name, String value) {
            current.setRequestProperty(name, value);
            if (value != null) { // the platform ignores it too
                requestHeaders.removeIf(header -> header[0].equalsIgnoreCase(name));
                requestHeaders.add(new String[] {name, value});
            }
        }

        @Override
        public void addRequestProperty(String name, String value) {
            current.addRequestProperty(name, value);
            if (value != null) {
                requestHeaders.add(new String[] {name, value});
            }
        }

        @Override
        public String getRequestProperty(String name) {
            return current.getRequestProperty(name);
        }

        @Override
        public Map<String, List<String>> getRequestProperties() {
            return current.getRequestProperties();
        }

        @Override
        public void setRequestMethod(String method) throws ProtocolException {
            current.setRequestMethod(method);
        }

        @Override
        public String getRequestMethod() {
            return current.getRequestMethod();
        }

        @Override
        public void setInstanceFollowRedirects(boolean follow) {
            current.setInstanceFollowRedirects(follow);
        }

        @Override
        public boolean getInstanceFollowRedirects() {
            return current.getInstanceFollowRedirects();
        }

        @Override
        public void setFixedLengthStreamingMode(int length) {
            current.setFixedLengthStreamingMode(length);
        }

        @Override
        public void setFixedLengthStreamingMode(long length) {
            current.setFixedLengthStreamingMode(length);
        }

        @Override
        public void setChunkedStreamingMode(int length) {
            current.setChunkedStreamingMode(length);
        }

        @Override
        public void setConnectTimeout(int milliseconds) {
            current.setConnectTimeout(milliseconds);
        }

        @Override
        public int getConnectTimeout() {
            return current.getConnectTimeout();
        }

        @Override
        public void setReadTimeout(int milliseconds) {
            current.setReadTimeout(milliseconds);
        }

        @Override
        public int getReadTimeout() {
            return current.getReadTimeout();
        }

        @Override
        public void setDoInput(boolean input) {
            current.setDoInput(input);
        }

        @Override
        public boolean getDoInput() {
            return current.getDoInput();
        }

        @Override
        public void setDoOutput(boolean output) {
            current.setDoOutput(output);
        }

        @Override
        public boolean getDoOutput() {
            return current.getDoOutput();
        }

        @Override
        public void setUseCaches(boolean use) {
            current.setUseCaches(use);
        }

        @Override
        public boolean getUseCaches() {
            return current.getUseCaches();
        }

        @Override
        public void setIfModifiedSince(long time) {
            current.setIfModifiedSince(time);
        }

        @Override
        public long getIfModifiedSince() {
            return current.getIfModifiedSince();
        }

        @Override
        public void setAllowUserInteraction(boolean allow) {
            current.setAllowUserInteraction(allow);
        }

        @Override
        public boolean getAllowUserInteraction() {
            return current.getAllowUserInteraction();
        }

        @Override
        public void setDefaultUseCaches(boolean use) {
            current.setDefaultUseCaches(use);
        }

        @Override
        public boolean getDefaultUseCaches() {
            return current.getDefaultUseCaches();
        }
    }
}
