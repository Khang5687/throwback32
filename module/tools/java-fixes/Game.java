// Throwback32 file, GPL-3.0-or-later; see LICENSE.
import com.sun.net.httpserver.HttpServer;
import dalvik.system.InMemoryDexClassLoader;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.URL;
import java.net.URLConnection;
import java.nio.charset.StandardCharsets;
import javax.net.ssl.HttpsURLConnection;

/** A game's own network code, run by main.cpp after InstallJavaFixes (java-fixes-test.sh). */
public final class Game {
    private static final String ASKED = "dl.gameloft.com/partners/androidmarket/d.cdn.php?model=a%20b&product=1780";
    private static int failures;

    private static void check(String what, boolean good) {
        System.out.println((good ? "  ok    " : "  FAIL  ") + what);
        if (!good) {
            failures++;
        }
    }

    /** Run before the fixes: the platform has made its http handler by then, as a zygote may have. */
    public static void before() throws Exception {
        new URL("http://example.com/");
    }

    /** The checks for a package with the http fix ({@code fixed}) or without; returns how many failed. */
    public static int play(boolean fixed, int dexLoads) throws Exception {
        check("the dex was loaded " + dexLoads + " times", InMemoryDexClassLoader.loads == dexLoads);

        // Asphalt 8's installer: new URL(...).openConnection() on the http address of its data. Nothing
        // connects here; the kind of connection and its address are what the fix decides.
        for (String host : new String[] {ASKED, ASKED.replace(".com/", ".com:80/")}) {
            URLConnection data = new URL("http://" + host).openConnection();
            check("http://" + host.substring(0, 24) + " opens as " + data.getURL().getProtocol(),
                    (data instanceof HttpsURLConnection) == fixed
                            && data.getURL().toString().equals(fixed ? "https://" + ASKED : "http://" + host));
        }
        Proxy proxy = new Proxy(Proxy.Type.HTTP, InetSocketAddress.createUnresolved("proxy.example", 3128));
        check("the same through a proxy",
                new URL("http://" + ASKED).openConnection(proxy) instanceof HttpsURLConnection == fixed);

        // Every other address stays the platform's, down to the URL object the connection reports.
        for (String address : new String[] {"http://not-dl.gameloft.com/x", "http://dl.gameloft.com:8080/x",
                "http://user@example.com/a?b#c"}) {
            URL url = new URL(address);
            check(address + " is left alone", url.openConnection().getURL() == url && url.getDefaultPort() == 80);
        }
        check("https is left alone", new URL("https://" + ASKED).openConnection() instanceof HttpsURLConnection);
        try {
            new URL("http://example.com/").openConnection((Proxy) null);
            check("a null proxy is refused as before", false);
        } catch (IllegalArgumentException expected) {
            check("a null proxy is refused as before", true);
        }

        // A whole exchange with a plain http server.
        HttpServer server = HttpServer.create(new InetSocketAddress(InetAddress.getLoopbackAddress(), 0), 0);
        server.createContext("/", exchange -> {
            byte[] body = ("got " + exchange.getRequestURI()).getBytes(StandardCharsets.UTF_8);
            exchange.sendResponseHeaders(200, body.length);
            exchange.getResponseBody().write(body);
            exchange.close();
        });
        server.start();
        URL plain = new URL("http://127.0.0.1:" + server.getAddress().getPort() + "/a?b=c");
        HttpURLConnection connection = (HttpURLConnection) plain.openConnection();
        String body = new String(connection.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        server.stop(0);
        check("a plain http download works: " + body, body.equals("got /a?b=c") && connection.getResponseCode() == 200);

        // A game may set its own factory (OkHttp does); it may do so once, and ours must not be that once.
        URL.setURLStreamHandlerFactory(protocol -> null);
        check("the game can still set its own handler factory",
                !(new URL("http://" + ASKED).openConnection() instanceof HttpsURLConnection));
        return failures;
    }
}
