import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.database.sqlite.SQLiteDatabase;
import android.util.Log;
import android.webkit.WebView;
import java.security.MessageDigest;
import javax.crypto.Cipher;
import javax.net.ssl.X509TrustManager;
import java.security.cert.X509Certificate;

public class BuggyAndroid extends Activity {
    private static final String API_KEY = "supersecretapikey123";

    public void checkTls() {
        X509TrustManager tm = new X509TrustManager() {
            public void checkClientTrusted(X509Certificate[] chain, String authType) {}
            public void checkServerTrusted(X509Certificate[] chain, String authType) {}
            public X509Certificate[] getAcceptedIssuers() { return new X509Certificate[0]; }
        };
    }

    public void testAll(WebView wv, SQLiteDatabase db, String user, String password) throws Exception {
        String url = "http://insecure.example.net/api";
        wv.getSettings().setJavaScriptEnabled(true);
        wv.getSettings().setAllowFileAccess(true);

        Cursor c = db.rawQuery("SELECT * FROM users WHERE name = '" + user + "'", null);

        Intent fwd = getIntent().getParcelableExtra("next");
        startActivity(fwd);

        MessageDigest.getInstance("MD5");
        Cipher.getInstance("AES");

        if (user == "admin") {
            Log.d("Auth", "pw=" + password);
        }

        try {
            Runtime.getRuntime().exec(user);
        } catch (Exception e) {}
    }
}
