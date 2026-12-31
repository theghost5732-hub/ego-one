package com.m19.egoone;

import android.content.Context;
import android.os.Build;
import android.os.Vibrator;
import android.os.VibrationEffect;
import android.util.Base64;
import android.webkit.JavascriptInterface;

import org.json.JSONArray;
import org.json.JSONObject;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Native side of the EGO One app.
 *
 * The dashboard runs in a WebView; browsers cannot open raw UDP sockets, so this
 * class does it for them and exposes exactly the four calls the dashboard uses:
 * ping, send, sendMedia, discover. Every reply is the real datagram the robot sent
 * back; nothing here invents device state.
 *
 * Wire format is the firmware's: ASCII lines on UDP 4210, and a 1025-byte packet
 * (1 type byte + 1024-byte XBM) for MEDIA frames.
 */
public class NativeBridge {

    private static final int PING_TIMEOUT_MS = 900;
    private static final int PING_ATTEMPTS = 2;

    private final Context context;
    private final ExecutorService pool = Executors.newFixedThreadPool(3);
    private final Map<String, String> results = new ConcurrentHashMap<>();
    private final AtomicInteger seq = new AtomicInteger();

    public NativeBridge(Context context) {
        this.context = context;
    }

    // ---- async plumbing -----------------------------------------------------
    // Blocking socket work never runs on the WebView's JS thread: every call
    // returns an id immediately and the page collects the answer with
    // takeResults(). A blocking @JavascriptInterface call would freeze the UI
    // for up to the socket timeout on every poll.

    private int submit(final String jsonCall, final Runnable work) {
        final int id = seq.incrementAndGet();
        pool.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    work.run();
                } catch (Exception e) {
                    results.put("r" + id, err(String.valueOf(e)));
                }
            }
        });
        return id;
    }

    private void complete(int id, String json) {
        results.put("r" + id, json);
    }

    /** Drain finished calls: {"r7": "<json result>", ...}. */
    @JavascriptInterface
    public String takeResults() {
        JSONObject out = new JSONObject();
        try {
            for (Iterator<Map.Entry<String, String>> it = results.entrySet().iterator(); it.hasNext(); ) {
                Map.Entry<String, String> entry = it.next();
                out.put(entry.getKey(), entry.getValue());
                it.remove();
            }
        } catch (Exception ignored) {
        }
        return out.toString();
    }

    /** Last nonce this app sent. The device refuses anything not strictly above
     *  the highest one it has accepted, and it keeps that floor across a reboot. */
    private long nonce = 0;

    private synchronized long nextNonce() {
        long now = System.currentTimeMillis() / 1000L;
        nonce = Math.max(now, nonce + 1);
        return nonce;
    }

    private String frame(String token, String command) {
        if (token != null && !token.isEmpty()) {
            return "AUTH " + token + " " + nextNonce() + " " + command;
        }
        return command;
    }

    private static String err(String message) {
        try {
            JSONObject o = new JSONObject();
            o.put("ok", false);
            o.put("error", message);
            return o.toString();
        } catch (Exception e) {
            return "{\"ok\":false,\"error\":\"json\"}";
        }
    }

    /** PING the robot on a worker thread; collect with takeResults(). */
    @JavascriptInterface
    public int pingAsync(final String host, final int port, final String token) {
        final int id = seq.incrementAndGet();
        pool.execute(new Runnable() {
            @Override
            public void run() {
                complete(id, ping(host, port, token));
            }
        });
        return id;
    }

    /** PING the robot; returns {ok, raw, rtt_ms} or {ok:false, error}. */
    public String ping(String host, int port, String token) {
        if (host == null || host.trim().isEmpty()) {
            return err("no host");
        }
        String lastError = "timeout";
        for (int attempt = 0; attempt < PING_ATTEMPTS; attempt++) {
            DatagramSocket socket = null;
            try {
                socket = new DatagramSocket();
                socket.setSoTimeout(PING_TIMEOUT_MS);
                InetAddress address = InetAddress.getByName(host.trim());
                byte[] out = frame(token, "PING").getBytes(StandardCharsets.UTF_8);
                long started = System.nanoTime();
                socket.send(new DatagramPacket(out, out.length, address, port));
                byte[] buf = new byte[512];
                DatagramPacket in = new DatagramPacket(buf, buf.length);
                socket.receive(in);
                long rtt = (System.nanoTime() - started) / 1000000L;
                String raw = new String(in.getData(), 0, in.getLength(), StandardCharsets.UTF_8).trim();
                JSONObject o = new JSONObject();
                o.put("ok", true);
                o.put("raw", raw);
                o.put("rtt_ms", rtt);
                o.put("from", in.getAddress().getHostAddress());
                return o.toString();
            } catch (Exception e) {
                lastError = e.getClass().getSimpleName() + ": " + e.getMessage();
            } finally {
                if (socket != null) socket.close();
            }
        }
        return err(lastError);
    }

    /** Send one protocol line on a worker thread; collect with takeResults(). */
    @JavascriptInterface
    public int sendAsync(final String host, final int port, final String token, final String command) {
        final int id = seq.incrementAndGet();
        pool.execute(new Runnable() {
            @Override
            public void run() {
                complete(id, send(host, port, token, command));
            }
        });
        return id;
    }

    /** Send one protocol line. No reply is expected for commands in v0.9.0. */
    public String send(String host, int port, String token, String command) {
        if (host == null || host.trim().isEmpty()) return err("no host");
        if (command == null || command.trim().isEmpty()) return err("empty command");
        if (command.length() >= 128) return err("command longer than the firmware buffer (128 bytes)");
        DatagramSocket socket = null;
        try {
            socket = new DatagramSocket();
            InetAddress address = InetAddress.getByName(host.trim());
            byte[] out = frame(token, command.trim()).getBytes(StandardCharsets.UTF_8);
            socket.send(new DatagramPacket(out, out.length, address, port));
            JSONObject o = new JSONObject();
            o.put("ok", true);
            o.put("sent", command.trim());
            return o.toString();
        } catch (Exception e) {
            return err(e.getClass().getSimpleName() + ": " + e.getMessage());
        } finally {
            if (socket != null) socket.close();
        }
    }

    /** Push a 128x64 XBM frame on a worker thread; collect with takeResults(). */
    @JavascriptInterface
    public int mediaAsync(final String host, final int port, final int type, final String xbmBase64) {
        final int id = seq.incrementAndGet();
        pool.execute(new Runnable() {
            @Override
            public void run() {
                complete(id, sendMedia(host, port, type, xbmBase64));
            }
        });
        return id;
    }

    /** Push a 128x64 XBM frame to the MEDIA screen: 1 type byte + 1024 bytes. */
    public String sendMedia(String host, int port, int type, String xbmBase64) {
        if (host == null || host.trim().isEmpty()) return err("no host");
        DatagramSocket socket = null;
        try {
            byte[] bitmap = Base64.decode(xbmBase64, Base64.DEFAULT);
            if (bitmap.length != 1024) return err("xbm must be 1024 bytes, got " + bitmap.length);
            byte[] packet = new byte[1025];
            packet[0] = (byte) (type & 0xFF);
            System.arraycopy(bitmap, 0, packet, 1, 1024);
            socket = new DatagramSocket();
            InetAddress address = InetAddress.getByName(host.trim());
            socket.send(new DatagramPacket(packet, packet.length, address, port));
            JSONObject o = new JSONObject();
            o.put("ok", true);
            o.put("bytes", packet.length);
            return o.toString();
        } catch (Exception e) {
            return err(e.getClass().getSimpleName() + ": " + e.getMessage());
        } finally {
            if (socket != null) socket.close();
        }
    }

    /** Broadcast PING on a worker thread; collect with takeResults(). */
    @JavascriptInterface
    public int discoverAsync(final int port, final int seconds) {
        final int id = seq.incrementAndGet();
        pool.execute(new Runnable() {
            @Override
            public void run() {
                complete(id, discover(port, seconds));
            }
        });
        return id;
    }

    /** Broadcast PING and collect every robot that answers within the window. */
    public String discover(int port, int seconds) {
        Map<String, String> found = new LinkedHashMap<>();
        DatagramSocket socket = null;
        try {
            socket = new DatagramSocket();
            socket.setBroadcast(true);
            socket.setSoTimeout(400);
            byte[] out = "PING".getBytes(StandardCharsets.UTF_8);
            socket.send(new DatagramPacket(out, out.length, InetAddress.getByName("255.255.255.255"), port));
            long deadline = System.currentTimeMillis() + seconds * 1000L;
            byte[] buf = new byte[512];
            while (System.currentTimeMillis() < deadline) {
                DatagramPacket in = new DatagramPacket(buf, buf.length);
                try {
                    socket.receive(in);
                } catch (Exception timeout) {
                    continue;
                }
                String raw = new String(in.getData(), 0, in.getLength(), StandardCharsets.UTF_8).trim();
                if (raw.startsWith("PONG")) {
                    found.put(in.getAddress().getHostAddress(), raw);
                }
            }
            JSONArray arr = new JSONArray();
            for (Map.Entry<String, String> entry : found.entrySet()) {
                JSONObject o = new JSONObject();
                o.put("ip", entry.getKey());
                String[] parts = entry.getValue().split("\\s+");
                o.put("version", parts.length > 2 ? parts[2] : JSONObject.NULL);
                o.put("raw", entry.getValue());
                arr.put(o);
            }
            JSONObject result = new JSONObject();
            result.put("ok", true);
            result.put("devices", arr);
            return result.toString();
        } catch (Exception e) {
            return err(e.getClass().getSimpleName() + ": " + e.getMessage());
        } finally {
            if (socket != null) socket.close();
        }
    }

    /** App + device facts, so the dashboard can show what it is running on. */
    @JavascriptInterface
    public String info() {
        try {
            JSONObject o = new JSONObject();
            o.put("app_version", appVersion());
            o.put("android", Build.VERSION.RELEASE);
            o.put("sdk", Build.VERSION.SDK_INT);
            o.put("model", Build.MANUFACTURER + " " + Build.MODEL);
            return o.toString();
        } catch (Exception e) {
            return err("info failed");
        }
    }

    private String appVersion() {
        try {
            return context.getPackageManager().getPackageInfo(context.getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "unknown";
        }
    }

    @JavascriptInterface
    public void vibrate(int ms) {
        try {
            Vibrator v = (Vibrator) context.getSystemService(Context.VIBRATOR_SERVICE);
            if (v == null || !v.hasVibrator()) return;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                v.vibrate(VibrationEffect.createOneShot(ms, VibrationEffect.DEFAULT_AMPLITUDE));
            } else {
                v.vibrate(ms);
            }
        } catch (Exception ignored) {
        }
    }
}
