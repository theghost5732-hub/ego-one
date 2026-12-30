# The WebView talks to the app through @JavascriptInterface methods only.
-keepclassmembers class com.m19.egoone.NativeBridge {
    public *;
}
