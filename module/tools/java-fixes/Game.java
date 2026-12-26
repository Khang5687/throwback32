// Throwback32 file, GPL-3.0-or-later; see LICENSE.
import android.net.IConnectivityManager;
import android.os.ServiceManager;
import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;
import com.sun.net.httpserver.HttpsConfigurator;
import com.sun.net.httpserver.HttpsServer;
import dalvik.system.InMemoryDexClassLoader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;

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

    /**
     * Run before the fixes: the platform has made its http handler by then, as a zygote may have, and the game has
     * its GameOptions.jpk (FPSLimit 30) in {@code files} from an earlier run.
     */
    public static void before(String files) throws Exception {
        new URL("http://example.com/");
        byte[] options = "[\n\"FPSLimit\",\n30.0,\n\"FPSLimit\",\n\"[0;99]\"\n]".getBytes(StandardCharsets.UTF_8);
        ZipEntry entry = new ZipEntry("GameOptions.json");
        entry.setMethod(ZipEntry.STORED);
        entry.setSize(options.length);
        CRC32 crc = new CRC32();
        crc.update(options);
        entry.setCrc(crc.getValue());
        try (ZipOutputStream zip = new ZipOutputStream(new FileOutputStream(new File(files, "GameOptions.jpk")))) {
            zip.putNextEntry(entry);
            zip.write(options);
        }
    }

    /** The checks for a package with the http fix ({@code fixed}) or without; returns how many failed. */
    public static int play(boolean fixed, int dexLoads, String files, int fps, boolean offline) throws Exception {
        if (offline && System.getenv("TB32_BLOCKED") != null) {
            network(false);
            android.net.NetworkInfo.state = android.net.NetworkInfo.DetailedState.BLOCKED;
        }
        network(offline);
        check("the dex was loaded " + dexLoads + " times", InMemoryDexClassLoader.loads == dexLoads);
        try (ZipFile zip = new ZipFile(new File(files, "GameOptions.jpk"));
                InputStream options = zip.getInputStream(zip.getEntry("GameOptions.json"))) {
            String text = new String(options.readAllBytes(), StandardCharsets.UTF_8);
            check("FPSLimit is " + fps, text.contains("\"FPSLimit\",\n" + fps + ".0,"));
        }

        // Nothing connects here: every address opens as the game wrote it, down to the URL object.
        for (String address : new String[] {"http://" + ASKED, "http://dl.gameloft.com:8080/x",
                "http://user@example.com/a?b#c"}) {
            URL url = new URL(address);
            check(address + " opens as it is", url.openConnection().getURL() == url && url.getDefaultPort() == 80);
        }
        check("https is left alone", new URL("https://" + ASKED).openConnection() instanceof HttpsURLConnection);
        try {
            new URL("http://example.com/").openConnection((Proxy) null);
            check("a null proxy is refused as before", false);
        } catch (IllegalArgumentException expected) {
            check("a null proxy is refused as before", true);
        }

        SSLContext tls = tls();
        HttpsURLConnection.setDefaultSSLSocketFactory(tls.getSocketFactory());
        InetSocketAddress any = new InetSocketAddress(InetAddress.getLoopbackAddress(), 0);
        HttpServer plain = HttpServer.create(any, 0);
        HttpsServer secure = HttpsServer.create(any, 0);
        secure.setHttpsConfigurator(new HttpsConfigurator(tls));
        String http = "http://127.0.0.1:" + plain.getAddress().getPort();
        String https = "https://127.0.0.1:" + secure.getAddress().getPort();
        plain.createContext("/file", Game::file);
        secure.createContext("/file", Game::file);
        plain.createContext("/asphalt8", exchange -> redirect(exchange, https + "/file?a8"));
        plain.createContext("/cars", exchange -> redirect(exchange, "/file?cars"));
        plain.start();
        secure.start();

        check("a plain http download works", read(http + "/file?b=c").equals("200 got /file?b=c from " + http));
        check("from http to http, as Android does",
                read(http + "/cars").equals("200 got /file?cars from " + http));
        check("from http to https: " + (fixed ? "followed" : "left to the game"), read(http + "/asphalt8")
                .equals(fixed ? "200 got /file?a8 from " + https : "301  from " + http));

        // This proxy is the plain server, which cannot tunnel: asked to, it refuses, and that shows the way taken.
        Proxy proxy = new Proxy(Proxy.Type.HTTP, plain.getAddress());
        HttpURLConnection proxied = (HttpURLConnection) new URL("http://proxied.example/asphalt8").openConnection(proxy);
        String answer;
        try {
            answer = "" + proxied.getResponseCode();
        } catch (IOException refused) {
            answer = refused.getMessage();
        }
        check("the same through a proxy: " + answer, fixed ? answer.contains("tunnel through proxy") : answer.equals("301"));
        plain.stop(0);
        secure.stop(0);

        // A game may set its own factory (OkHttp does); it may do so once, and ours must not be that once.
        URL.setURLStreamHandlerFactory(protocol -> null);
        check("the game can still set its own handler factory",
                new URL("http://" + ASKED).openConnection().getClass().getName().startsWith("sun."));
        return failures;
    }

    /**
     * The firewall took the network, and Android names it still, as blocked: getActiveNetworkInfo answers while
     * getActiveNetwork does not. Hill Climb Racing's ads (InMobi) ask for the first and then use the second.
     */
    private static void network(boolean offline) {
        // What a ConnectivityManager made from now on holds.
        IConnectivityManager service =
                IConnectivityManager.Stub.asInterface(ServiceManager.getService("connectivity"));
        boolean none = service.getActiveNetworkInfo("game", null) == null;
        check(offline ? "offline: no active network, as in flight mode" : "the platform's own network answers",
                none == offline);
        check("a call that is no question about the network reaches the system", service.isNetworkSupported(1));
        check("the binder is the system's", ServiceManager.getService("connectivity").pingBinder());
    }

    /** What a game gets: the code, the body, and the server its connection names afterwards. */
    private static String read(String address) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(address).openConnection();
        try (InputStream body = connection.getInputStream()) {
            String text = new String(body.readAllBytes(), StandardCharsets.UTF_8);
            URL last = connection.getURL();
            return connection.getResponseCode() + " " + text + " from " + last.getProtocol() + "://" + last.getAuthority();
        }
    }

    private static void file(HttpExchange exchange) throws IOException {
        byte[] body = ("got " + exchange.getRequestURI()).getBytes(StandardCharsets.UTF_8);
        exchange.sendResponseHeaders(200, body.length);
        exchange.getResponseBody().write(body);
        exchange.close();
    }

    private static void redirect(HttpExchange exchange, String location) throws IOException {
        exchange.getResponseHeaders().set("Location", location);
        exchange.sendResponseHeaders(301, -1);
        exchange.close();
    }

    /** Serves with, and trusts, the certificate java-fixes-test.sh made. */
    private static SSLContext tls() throws Exception {
        char[] password = "tb32test".toCharArray();
        KeyStore keys = KeyStore.getInstance("PKCS12");
        try (InputStream file = new FileInputStream(System.getenv("TB32_TEST_KEYS"))) {
            keys.load(file, password);
        }
        KeyManagerFactory own = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        own.init(keys, password);
        KeyStore trusted = KeyStore.getInstance("PKCS12");
        trusted.load(null, null);
        trusted.setCertificateEntry("server", keys.getCertificate("server"));
        TrustManagerFactory trust = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        trust.init(trusted);
        SSLContext tls = SSLContext.getInstance("TLS");
        tls.init(own.getKeyManagers(), trust.getTrustManagers(), null);
        return tls;
    }
}
