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

import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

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

    /**
     * v1.5.2 envelope: AUTH2 &lt;client&gt; &lt;nonce&gt; &lt;hmac&gt; &lt;command&gt;, where
     * hmac = HMAC-SHA256(key = the 32 ASCII characters of the pairing token,
     *                    message = client + " " + nonce + " " + epoch + " " + command),
     * where epoch is the robot's boot epoch from its PONG (v1.7.0, EGO-SEC-008).
     *
     * The client id is this app's own ("a1"); the device keeps a replay floor
     * per client, so the phone's commands are not refused because the PC
     * bridge's counter is ahead.
     *
     * The token itself never goes on the wire, so a phone on the same Wi-Fi
     * cannot hand an attacker a working credential by getting sniffed. The
     * firmware refuses the old AUTH frame on every network channel.
     */
    /** This app's client id on the robot's per-client replay floor. */
    static final String CLIENT_ID = "a1";

    /**
     * v1.7.0 (EGO-SEC-008): the robot's boot epoch, taken from its PONG
     * ("EPOCH=<n>"). Every AUTH2 MAC is bound to it, so a command captured
     * before a reboot does not verify after it. Zero until the first PONG
     * arrives, which is why discovery runs before the first command.
     */
    private static volatile long bootEpoch = 0;

    static void setBootEpoch(long epoch) {
        if (epoch >= 0) bootEpoch = epoch;
    }

    static long bootEpoch() {
        return bootEpoch;
    }

    /** Reads "EPOCH=<n>" out of a PONG line, or -1 when it is not there. */
    static long parseEpoch(String pong) {
        if (pong == null) return -1;
        for (String part : pong.split("\\s+")) {
            if (part.startsWith("EPOCH=")) {
                try {
                    return Long.parseLong(part.substring(6));
                } catch (NumberFormatException bad) {
                    return -1;
                }
            }
        }
        return -1;
    }

    private String frame(String token, String command) {
        if (token == null || token.isEmpty()) {
            return command;
        }
        long value = nextNonce();
        String nonce = Long.toString(value);
        String mac;
        try {
            mac = authMac(token, CLIENT_ID, nonce, command);
        } catch (Exception e) {
            return command;   // no MAC means no usable frame; the device refuses it
        }
        return "AUTH2 " + CLIENT_ID + " " + nonce + " " + mac + " " + command;
    }

    /** HMAC-SHA256(token, client + " " + nonce + " " + bootEpoch + " " + command). */
    static String authMac(String token, String client, String nonce, String command) throws Exception {
        if (token == null || token.length() != 32) throw new Exception("no robot token");
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(token.getBytes(StandardCharsets.UTF_8), "HmacSHA256"));
        byte[] digest = mac.doFinal((client + " " + nonce + " " + bootEpoch + " " + command)
                .getBytes(StandardCharsets.UTF_8));
        StringBuilder hex = new StringBuilder(digest.length * 2);
        for (byte b : digest) hex.append(String.format("%02x", b & 0xFF));
        return hex.toString();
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
        if (command.length() >= 160) return err("command longer than the firmware buffer (256 bytes with the envelope)");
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
    public int mediaAsync(final String host, final int port, final int type,
                          final String xbmBase64, final String token, final String bootHex) {
        final int id = seq.incrementAndGet();
        pool.execute(new Runnable() {
            @Override
            public void run() {
                complete(id, sendMedia(host, port, type, xbmBase64, token, bootHex));
            }
        });
        return id;
    }

    /** Counter for the authenticated media stream. It only goes up while this
     *  app runs; the robot's boot id is part of the key, so a reboot of the
     *  robot makes old frames useless instead of requiring persisted state. */
    private final AtomicInteger mediaCounter = new AtomicInteger(0);

    /** 16-byte tag over counter||payload with key = HMAC-SHA256(token, boot id).
     *  v1.7.0 (EGO-SEC-007): the tag was 8 bytes; the firmware now wants 16. */
    private static byte[] streamTag(String token, String bootHex, int counter, byte[] payload)
            throws Exception {
        if (token == null || token.length() != 32) throw new Exception("no robot token");
        long bootValue;
        try {
            bootValue = Long.parseLong(bootHex == null ? "" : bootHex.trim(), 16);
        } catch (NumberFormatException e) {
            throw new Exception("no boot id from PING");
        }
        int boot = (int) bootValue;
        byte[] bootBytes = {(byte) (boot >>> 24), (byte) (boot >>> 16),
                (byte) (boot >>> 8), (byte) boot};
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(token.getBytes(StandardCharsets.UTF_8), "HmacSHA256"));
        byte[] key = mac.doFinal(bootBytes);
        byte[] message = new byte[4 + payload.length];
        message[0] = (byte) (counter >>> 24);
        message[1] = (byte) (counter >>> 16);
        message[2] = (byte) (counter >>> 8);
        message[3] = (byte) counter;
        System.arraycopy(payload, 0, message, 4, payload.length);
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        byte[] full = mac.doFinal(message);
        byte[] tag = new byte[16];
        System.arraycopy(full, 0, tag, 0, 16);
        return tag;
    }

    /** Push a 128x64 XBM frame to the MEDIA screen.
     *  v1.7.0 wire format: [type 1][counter 4][bitmap 1024][tag 16] = 1045 bytes.
     *  The tag is why a spoofed source address can no longer draw on the screen.
     *  The tag was 8 bytes (a 1037-byte frame) up to v1.6.0; firmware 1.7.0 checks
     *  the length exactly and drops anything else, so the tag is copied whole. */
    public String sendMedia(String host, int port, int type, String xbmBase64,
                            String token, String bootHex) {
        if (host == null || host.trim().isEmpty()) return err("no host");
        DatagramSocket socket = null;
        try {
            byte[] bitmap = Base64.decode(xbmBase64, Base64.DEFAULT);
            if (bitmap.length != 1024) return err("xbm must be 1024 bytes, got " + bitmap.length);
            int counter = mediaCounter.incrementAndGet();
            byte[] tag = streamTag(token, bootHex, counter, bitmap);
            byte[] packet = new byte[1 + 4 + 1024 + 16];
            packet[0] = (byte) (type & 0xFF);
            packet[1] = (byte) (counter >>> 24);
            packet[2] = (byte) (counter >>> 16);
            packet[3] = (byte) (counter >>> 8);
            packet[4] = (byte) counter;
            System.arraycopy(bitmap, 0, packet, 5, 1024);
            System.arraycopy(tag, 0, packet, 5 + 1024, 16);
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
                    long epoch = parseEpoch(raw);
                    if (epoch >= 0) setBootEpoch(epoch);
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
