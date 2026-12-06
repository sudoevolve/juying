package dev.aino.bridge;

import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.Uri;
import java.io.ByteArrayOutputStream;
import java.io.BufferedInputStream;
import java.io.Closeable;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ConcurrentHashMap;
import java.util.zip.GZIPInputStream;
import java.util.zip.InflaterInputStream;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

/** Bounded HTTP and image bridge shared by all native callers. */
public final class AinoNet {
    private AinoNet() {}
    public static final class TextResponse {
        public final int status;
        public final byte[] body;
        public final String error;
        private TextResponse(int status, byte[] body, String error) {
            this.status = status;
            this.body = body;
            this.error = error;
        }
    }
    public static final class HttpResponse {
        public int status;
        public byte[] body = new byte[0];
        public String err = "", finalUrl = "", location = "", contentType = "";
        public long contentLength = -1;
        public String[] headerPairs = new String[0];
    }
    private static final ConcurrentHashMap<Thread, Closeable> activeRequests = new ConcurrentHashMap<>();
    public static void cancelRequest(Thread thread) {
        thread.interrupt();
        Closeable io = activeRequests.remove(thread);
        if (io != null) try { io.close(); } catch (IOException ignored) { }
    }
    private static void track(Closeable io) throws IOException {
        activeRequests.put(Thread.currentThread(), io);
        if (Thread.currentThread().isInterrupted()) { io.close(); throw new IOException("Cancelled"); }
    }
    private static boolean httpToken(String value) {
        if (value == null || value.isEmpty()) return false;
        for (int i = 0; i < value.length(); ++i) {
            char c = value.charAt(i);
            if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && "!#$%&'*+-.^_`|~".indexOf(c) < 0) return false;
        }
        return true;
    }
    private static String header(String[] pairs, String name) {
        for (int i = 0; i + 1 < pairs.length; i += 2) if (pairs[i].equalsIgnoreCase(name)) return pairs[i + 1];
        return "";
    }
    private static void putHeader(List<String> pairs, String name, String value) {
        for (int i = pairs.size() - 2; i >= 0; i -= 2) if (pairs.get(i).equalsIgnoreCase(name)) { pairs.remove(i + 1); pairs.remove(i); }
        pairs.add(name); pairs.add(value);
    }
    private static boolean redirectStatus(int s) { return s == 301 || s == 302 || s == 303 || s == 307 || s == 308; }
    private static String origin(URL u) { return u.getProtocol().toLowerCase(Locale.ROOT) + "://" + u.getHost().toLowerCase(Locale.ROOT) + ":" + (u.getPort() < 0 ? u.getDefaultPort() : u.getPort()); }
    private static void finishHeaders(HttpResponse r, List<String> headers) throws IOException {
        r.headerPairs = headers.toArray(new String[0]);
        r.location = header(r.headerPairs, "Location"); r.contentType = header(r.headerPairs, "Content-Type");
        for (int i = 0; i < r.headerPairs.length; i += 2) if (r.headerPairs[i].equalsIgnoreCase("Content-Length")) {
            String text = r.headerPairs[i + 1];
            if (!text.matches("[0-9]+")) throw new IOException("Invalid Content-Length");
            long length = Long.parseLong(text);
            if (r.contentLength >= 0 && r.contentLength != length) throw new IOException("Conflicting Content-Length");
            r.contentLength = length;
        }
    }
    private static String readLine(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        int c;
        while ((c = in.read()) >= 0) {
            if (c == '\n') {
                byte[] bytes = out.toByteArray();
                if (bytes.length == 0 || bytes[bytes.length - 1] != '\r') throw new IOException("Invalid HTTP line");
                return new String(bytes, 0, bytes.length - 1, StandardCharsets.ISO_8859_1);
            }
            if (out.size() >= 8192) throw new IOException("HTTP line exceeds limit");
            out.write(c);
        }
        throw new IOException("Truncated HTTP line");
    }
    private static final class ChunkedInput extends InputStream {
        final InputStream in;
        long left;
        boolean end, delimiter;
        ChunkedInput(InputStream in) { this.in = in; }
        public int read() throws IOException { byte[] one = new byte[1]; return read(one, 0, 1) < 0 ? -1 : one[0] & 255; }
        public int read(byte[] bytes, int offset, int length) throws IOException {
            if (length == 0) return 0;
            if (end) return -1;
            if (left == 0) {
                if (delimiter && !readLine(in).isEmpty()) throw new IOException("Invalid chunk delimiter");
                String line = readLine(in).split(";", 2)[0];
                if (!line.matches("[0-9a-fA-F]+")) throw new IOException("Invalid chunk size");
                try { left = Long.parseLong(line, 16); } catch (NumberFormatException e) { throw new IOException("Invalid chunk size"); }
                delimiter = true;
                if (left == 0) {
                    int total = 0;
                    while (!(line = readLine(in)).isEmpty()) if ((total += line.length()) > 65536) throw new IOException("Trailers exceed limit");
                    end = true; return -1;
                }
            }
            int count = in.read(bytes, offset, (int)Math.min(length, left));
            if (count < 0) throw new IOException("Truncated chunk");
            left -= count; return count;
        }
    }
    private static byte[] readBody(InputStream input, HttpResponse r, boolean decodeGzip, int maxBytes) throws IOException {
        if (input == null) return new byte[0];
        String encoding = header(r.headerPairs, "Content-Encoding");
        boolean decoded = decodeGzip && (encoding.equalsIgnoreCase("gzip") || encoding.equalsIgnoreCase("deflate"));
        InputStream in = decoded ? (encoding.equalsIgnoreCase("gzip") ? new GZIPInputStream(input) : new InflaterInputStream(input)) : input;
        long expected = decoded || !header(r.headerPairs, "Transfer-Encoding").isEmpty() ? -1 : r.contentLength;
        if (expected > maxBytes) throw new IOException("Response exceeds byte limit");
        ByteArrayOutputStream out = new ByteArrayOutputStream(Math.min(65536, maxBytes));
        byte[] bytes = new byte[65536];
        while (expected < 0 || out.size() < expected) {
            int room = (int)Math.min(bytes.length, (long)maxBytes - out.size() + 1);
            if (expected >= 0) room = (int)Math.min(room, expected - out.size());
            int n = in.read(bytes, 0, room);
            if (n < 0) break;
            if (n > maxBytes - out.size()) throw new IOException("Response exceeds byte limit");
            out.write(bytes, 0, n);
        }
        if (expected >= 0 && out.size() != expected) throw new IOException("Truncated response");
        return out.toByteArray();
    }
    // Public URLConnection rejects DAV verbs. This fallback uses only supported JDK sockets/TLS.
    private static void socketRequest(String method, URL url, String[] headers, byte[] body, long deadline,
                                      boolean followRedirects, boolean decodeGzip, int maxBytes, HttpResponse r) throws IOException {
        Socket socket = new Socket();
        try {
            track(socket);
            int port = url.getPort() < 0 ? url.getDefaultPort() : url.getPort();
            socket.connect(new InetSocketAddress(url.getHost(), port), remaining(deadline));
            socket.setSoTimeout(remaining(deadline));
            if (url.getProtocol().equalsIgnoreCase("https")) {
                SSLSocket tls = (SSLSocket)((SSLSocketFactory)SSLSocketFactory.getDefault()).createSocket(socket, url.getHost(), port, true);
                socket = tls; track(socket);
                SSLParameters params = tls.getSSLParameters(); params.setEndpointIdentificationAlgorithm("HTTPS");
                tls.setSSLParameters(params); tls.startHandshake();
            }
            final Socket active = socket;
            String path = url.getFile().isEmpty() ? "/" : url.getFile();
            if (path.charAt(0) == '?') path = "/" + path;
            StringBuilder request = new StringBuilder(method + " " + path + " HTTP/1.1\r\nHost: " + url.getAuthority() + "\r\nConnection: close\r\nContent-Length: " + body.length + "\r\n");
            for (int i = 0; i < headers.length; i += 2) request.append(headers[i]).append(": ").append(headers[i + 1]).append("\r\n");
            OutputStream output = socket.getOutputStream();
            output.write(request.append("\r\n").toString().getBytes(StandardCharsets.UTF_8)); output.write(body); output.flush();
            InputStream input = new BufferedInputStream(new FilterInputStream(socket.getInputStream()) {
                public int read() throws IOException { active.setSoTimeout(remaining(deadline)); return in.read(); }
                public int read(byte[] b, int o, int n) throws IOException { active.setSoTimeout(remaining(deadline)); return in.read(b, o, n); }
            });
            List<String> response = new ArrayList<>();
            for (int interim = 0; ; ++interim) {
                String status = readLine(input);
                if (!status.matches("HTTP/1\\.[01] [0-9]{3}.*") || interim > 8) throw new IOException("Invalid status line");
                r.status = Integer.parseInt(status.substring(9, 12)); response.clear();
                String line; int total = 0;
                while (!(line = readLine(input)).isEmpty()) {
                    if ((total += line.length()) > 65536) throw new IOException("Headers exceed limit");
                    int colon = line.indexOf(':');
                    if (colon <= 0 || !httpToken(line.substring(0, colon))) throw new IOException("Invalid header");
                    response.add(line.substring(0, colon)); response.add(line.substring(colon + 1).trim());
                }
                if (r.status >= 200) break;
            }
            finishHeaders(r, response);
            if (method.equals("HEAD") || r.status == 204 || r.status == 304 || (followRedirects && redirectStatus(r.status))) return;
            String transfer = header(r.headerPairs, "Transfer-Encoding");
            if (!transfer.isEmpty() && !transfer.equalsIgnoreCase("chunked")) throw new IOException("Unsupported transfer encoding");
            if (!transfer.isEmpty()) input = new ChunkedInput(input);
            r.body = readBody(input, r, decodeGzip, maxBytes);
        } finally { activeRequests.remove(Thread.currentThread()); socket.close(); }
    }
    public static HttpResponse request(String method, String url, String[] headerPairs, byte[] body, int timeoutMs,
                                       boolean followRedirects, boolean decodeGzip, int maxBytes) {
        HttpResponse r = new HttpResponse();
        long deadline = System.nanoTime() + Math.max(1L, timeoutMs) * 1000000L;
        try {
            if (!httpToken(method) || !safeUrl(url) || maxBytes < 0 || new URL(url).getUserInfo() != null) throw new IOException("Unsafe request");
            if (body == null) body = new byte[0];
            if (headerPairs == null) headerPairs = new String[0];
            if (headerPairs.length % 2 != 0) throw new IOException("Invalid header pairs");
            List<String> outgoing = new ArrayList<>(Arrays.asList("User-Agent", "Mozilla/5.0 (Linux; Android 13) Chrome/120.0.0.0 Mobile Safari/537.36", "Accept", "*/*", "Accept-Encoding", decodeGzip ? "gzip, deflate" : "identity"));
            for (int i = 0; i < headerPairs.length; i += 2) {
                String name = headerPairs[i], value = headerPairs[i + 1];
                if (!httpToken(name) || value == null || name.equalsIgnoreCase("Host") || name.equalsIgnoreCase("Connection") || name.equalsIgnoreCase("Content-Length") || name.equalsIgnoreCase("Transfer-Encoding")) throw new IOException("Invalid header");
                for (int j = 0; j < value.length(); ++j) if ((value.charAt(j) < 32 && value.charAt(j) != '\t') || value.charAt(j) == 127) throw new IOException("Invalid header value");
                putHeader(outgoing, name, value);
            }
            for (int redirects = 0; ; ++redirects) {
                r = new HttpResponse(); r.finalUrl = url;
                if (Thread.currentThread().isInterrupted()) throw new IOException("Cancelled");
                URL current = new URL(url);
                String[] pairs = outgoing.toArray(new String[0]);
                if (!Arrays.asList("GET", "POST", "HEAD", "OPTIONS", "PUT", "DELETE", "TRACE").contains(method)) {
                    socketRequest(method, current, pairs, body, deadline, followRedirects, decodeGzip, maxBytes, r);
                } else {
                    final HttpURLConnection conn = (HttpURLConnection)current.openConnection();
                    try {
                        track(() -> conn.disconnect());
                        conn.setConnectTimeout(remaining(deadline)); conn.setReadTimeout(remaining(deadline));
                        conn.setInstanceFollowRedirects(false); conn.setRequestMethod(method);
                        for (int i = 0; i < pairs.length; i += 2) conn.setRequestProperty(pairs[i], pairs[i + 1]);
                        if (body.length > 0 || method.equals("POST") || method.equals("PUT")) {
                            conn.setDoOutput(true); conn.setFixedLengthStreamingMode(body.length);
                            try (OutputStream out = conn.getOutputStream()) { out.write(body); }
                        }
                        r.status = conn.getResponseCode();
                        List<String> response = new ArrayList<>();
                        for (int i = 1; conn.getHeaderFieldKey(i) != null || conn.getHeaderField(i) != null; ++i) {
                            if (conn.getHeaderFieldKey(i) != null) { response.add(conn.getHeaderFieldKey(i)); response.add(conn.getHeaderField(i)); }
                        }
                        finishHeaders(r, response);
                        if (!method.equals("HEAD") && r.status != 204 && r.status != 304 && !(followRedirects && redirectStatus(r.status))) {
                            InputStream raw = r.status >= 400 ? conn.getErrorStream() : conn.getInputStream();
                            if (raw != null) try (InputStream in = new FilterInputStream(raw) {
                                public int read() throws IOException { conn.setReadTimeout(remaining(deadline)); return in.read(); }
                                public int read(byte[] b, int o, int n) throws IOException { conn.setReadTimeout(remaining(deadline)); return in.read(b, o, n); }
                            }) { r.body = readBody(in, r, decodeGzip, maxBytes); }
                        }
                    } finally { activeRequests.remove(Thread.currentThread()); conn.disconnect(); }
                }
                if (!followRedirects || !redirectStatus(r.status)) return r;
                if (redirects >= 8 || r.location.isEmpty()) throw new IOException("Invalid redirect");
                String next = r.location.charAt(0) == '?' ? url.split("[?#]", 2)[0] + r.location : new URL(current, r.location).toString();
                URL destination = new URL(next);
                if (!safeUrl(next) || destination.getUserInfo() != null || (current.getProtocol().equalsIgnoreCase("https") && !destination.getProtocol().equalsIgnoreCase("https"))) throw new IOException("Unsafe redirect");
                if (!origin(current).equals(origin(destination))) for (int i = outgoing.size() - 2; i >= 0; i -= 2) {
                    if (outgoing.get(i).equalsIgnoreCase("Authorization") || outgoing.get(i).equalsIgnoreCase("Cookie")) { outgoing.remove(i + 1); outgoing.remove(i); }
                }
                if ((r.status == 303 && !method.equals("HEAD")) || ((r.status == 301 || r.status == 302) && method.equals("POST"))) {
                    method = "GET"; body = new byte[0];
                    for (int i = outgoing.size() - 2; i >= 0; i -= 2) if (outgoing.get(i).equalsIgnoreCase("Content-Type")) { outgoing.remove(i + 1); outgoing.remove(i); }
                }
                url = next;
            }
        } catch (Exception error) { r.body = new byte[0]; r.err = "HTTP " + error.getClass().getSimpleName(); return r; }
    }
    private static boolean safeUrl(String text) {
        if (text == null) return false;
        for (int i = 0; i < text.length(); ++i) {
            char c = text.charAt(i);
            if (c < 32 || c == 127 || c == '"' || c == '\'' || c == '\\') return false;
        }
        try {
            URL url = new URL(text);
            return (url.getProtocol().equals("http") || url.getProtocol().equals("https")) && !url.getHost().isEmpty() && !url.getHost().contains(" ");
        } catch (Exception error) { return false; }
    }
    private static int remaining(long deadline) throws SocketTimeoutException {
        long nanos = deadline - System.nanoTime();
        if (nanos <= 0) throw new SocketTimeoutException("Request deadline exceeded");
        return (int)Math.min(Integer.MAX_VALUE, Math.max(1, nanos / 1000000));
    }
    private static TextResponse download(String url, int timeoutMs, String referer, int cap, boolean prefix) {
        HttpURLConnection conn = null;
        int status = 0;
        long deadline = System.nanoTime() + Math.max(1L, timeoutMs) * 1000000L;
        try {
            if (!safeUrl(url) || (referer != null && !referer.isEmpty() && !safeUrl(referer)))
                return new TextResponse(0, null, "Unsafe URL/Referer");
            for (int redirects = 0; ; ++redirects) {
                conn = (HttpURLConnection)new URL(url).openConnection();
                conn.setConnectTimeout(remaining(deadline));
                conn.setReadTimeout(remaining(deadline));
                conn.setInstanceFollowRedirects(false);
                conn.setRequestProperty("User-Agent", "Mozilla/5.0 (Linux; Android 13) Chrome/120.0.0.0 Mobile Safari/537.36");
                conn.setRequestProperty("Accept", "*/*");
                conn.setRequestProperty("Accept-Language", "zh-CN,zh;q=0.9");
                if (referer != null && !referer.isEmpty()) conn.setRequestProperty("Referer", referer);
                if (prefix) conn.setRequestProperty("Range", "bytes=0-2047");
                status = conn.getResponseCode();
                if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) break;
                String location = conn.getHeaderField("Location");
                if (redirects >= 5 || location == null) return new TextResponse(status, null, "Invalid redirect");
                String next = new URL(new URL(url), location).toString();
                if (!safeUrl(next) || (url.regionMatches(true, 0, "https:", 0, 6) && !next.regionMatches(true, 0, "https:", 0, 6)))
                    return new TextResponse(status, null, "Unsafe redirect");
                conn.disconnect();
                conn = null;
                url = next;
            }
            if (status < 200 || status >= 300) return new TextResponse(status, null, "HTTP " + status);
            final long length = conn.getContentLengthLong();
            if (!prefix && length > cap) return new TextResponse(status, null, "Response exceeds byte limit");
            try (InputStream in = conn.getInputStream(); ByteArrayOutputStream out = new ByteArrayOutputStream(16384)) {
                byte[] buffer = new byte[16384];
                while (true) {
                    if (prefix && out.size() == cap) break;
                    conn.setReadTimeout(remaining(deadline));
                    int count = in.read(buffer, 0, Math.min(buffer.length, cap - out.size() + (prefix ? 0 : 1)));
                    if (count < 0) break;
                    if (count > cap - out.size()) return new TextResponse(status, null, "Response exceeds byte limit");
                    out.write(buffer, 0, count);
                }
                if (!prefix && length >= 0 && out.size() != length) return new TextResponse(status, null, "Truncated response");
                if (out.size() == 0) return new TextResponse(status, null, "Empty response");
                return new TextResponse(status, out.toByteArray(), "");
            }
        } catch (Exception error) {
            return new TextResponse(status, null, error.getClass().getSimpleName() + ": " + error.getMessage());
        } finally {
            if (conn != null) conn.disconnect();
        }
    }
    public static TextResponse getText(String url, int timeoutMs, String referer) {
        TextResponse result = download(url, timeoutMs, referer, 32 * 1024 * 1024, false);
        return result.body == null ? result : new TextResponse(result.status, decodeSmart(result.body).getBytes(StandardCharsets.UTF_8), "");
    }
    public static byte[] getBytes(String url) { return getBytes(url, 20000, null); }
    public static byte[] getBytes(String url, String referer) { return getBytes(url, 20000, referer); }
    public static byte[] getBytes(String url, int timeoutMs, String referer) {
        return download(url, timeoutMs, referer, 24 * 1024 * 1024, false).body;
    }
    public static byte[] getPrefix(String url, int timeoutMs, String referer) {
        return download(url, timeoutMs, referer, 4096, true).body;
    }
    public static int probe(String url) { return probe(url, 7000, null); }
    public static int probe(String url, String referer) { return probe(url, 7000, referer); }
    public static int probe(String url, int timeoutMs, String referer) {
        byte[] bytes = getPrefix(url, timeoutMs, referer);
        if (bytes == null) return 0;
        String head = new String(bytes, 0, Math.min(bytes.length, 512), StandardCharsets.ISO_8859_1);
        String low = head.toLowerCase(Locale.ROOT);
        if (head.contains("#EXTM3U") || low.contains("#extinf")) return 1;
        if (low.trim().startsWith("<") || low.contains("<head") || low.contains("<meta")) return 2;
        if ((head.length() >= 12 && head.substring(4, 8).equals("ftyp")) || head.startsWith("FLV") || bytes[0] == 0x47 ||
                (bytes.length >= 4 && bytes[0] == 0x1a && bytes[1] == 0x45 && (bytes[2] & 255) == 0xdf && (bytes[3] & 255) == 0xa3)) return 1;
        return 2;
    }
    public static boolean reachable(String url, String referer) { return reachable(url, 6000, referer); }
    public static boolean reachable(String url, int timeoutMs, String referer) { return getPrefix(url, timeoutMs, referer) != null; }
    public static int[] decodeImage(byte[] data, int maxWidth) {
        if (data == null || data.length == 0) return null;
        Bitmap bitmap = null;
        try {
            BitmapFactory.Options bounds = new BitmapFactory.Options();
            bounds.inJustDecodeBounds = true;
            BitmapFactory.decodeByteArray(data, 0, data.length, bounds);
            if (!safeDimensions(bounds.outWidth, bounds.outHeight)) return null;
            BitmapFactory.Options options = new BitmapFactory.Options();
            options.inSampleSize = 1;
            while (maxWidth > 0 && bounds.outWidth / (options.inSampleSize * 2) >= maxWidth) options.inSampleSize *= 2;
            options.inPreferredConfig = Bitmap.Config.ARGB_8888;
            bitmap = BitmapFactory.decodeByteArray(data, 0, data.length, options);
            if (bitmap == null || !safeDimensions(bitmap.getWidth(), bitmap.getHeight())) return null;
            final int w = bitmap.getWidth(), h = bitmap.getHeight();
            int[] result = new int[w * h + 2];
            result[0] = w;
            result[1] = h;
            bitmap.getPixels(result, 2, w, 0, 0, w, h);
            return result;
        } catch (Throwable error) { return null; }
        finally { if (bitmap != null) bitmap.recycle(); }
    }
    private static boolean safeDimensions(int w, int h) {
        return w > 0 && h > 0 && w <= 16384 && h <= 16384 && (long)w * h <= 32 * 1024 * 1024;
    }
    public static boolean openVideo(Context context, String url) {
        if (!safeUrl(url)) return false;
        try {
            Intent intent = new Intent(Intent.ACTION_VIEW);
            intent.setDataAndType(Uri.parse(url), "video/*");
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
            context.startActivity(intent);
            return true;
        } catch (Exception error) { return false; }
    }
    public static boolean openUrl(Context context, String url) {
        if (!safeUrl(url)) return false;
        try {
            Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            return true;
        } catch (Exception error) { return false; }
    }
    private static String decodeSmart(byte[] raw) {
        try {
            return StandardCharsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                    .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(raw)).toString();
        } catch (CharacterCodingException ignored) { return new String(raw, Charset.forName("GB18030")); }
    }
}
