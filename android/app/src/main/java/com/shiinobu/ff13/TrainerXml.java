package com.shiinobu.ff13;

import java.io.IOException;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * A small XML reader for cheat tables. The parsers of the platform follow entities and document types, which untrusted
 * files can abuse; this one knows neither. It also forgives the small errors that hand edited tables have.
 */
final class TrainerXml {
    private static final Charset UTF8 = Charset.forName("UTF-8");
    private static final Charset LATIN1 = Charset.forName("ISO-8859-1");
    private static final int MAX_DEPTH = 64;
    private static final int MAX_NODES = 200000;
    private static final int MAX_TEXT = 1 << 20;

    static final class Node {
        final String name;
        /** Most elements have neither, and a large table has a hundred thousand of them. */
        Map<String, String> attributes = Collections.emptyMap();
        List<Node> children = Collections.emptyList();
        String text = "";

        Node(String name) {
            this.name = name;
        }

        Node child(String wanted) {
            for (Node n : children) if (n.name.equalsIgnoreCase(wanted)) return n;
            return null;
        }

        private void add(Node n) {
            if (children.isEmpty()) children = new ArrayList<>(4);
            children.add(n);
        }

        private void put(String key, String value) {
            if (attributes.isEmpty()) attributes = new HashMap<>();
            if (attributes.size() < 32) attributes.put(key, value);
        }

        /** Trimmed text of a child, "" when there is none. */
        String get(String wanted) {
            Node n = child(wanted);
            return n == null ? "" : n.text.trim();
        }
    }

    private final byte[] b;
    private final Charset charset;
    private int p;
    private int nodes;

    private TrainerXml(byte[] b, int start) {
        this.b = b;
        this.p = start;
        this.charset = validUtf8(b) ? UTF8 : LATIN1;
    }

    static boolean looksLikeXml(byte[] in) {
        byte[] b = in.length > 2 && (wide(in) != null) ? narrow(in) : in;
        int i = b.length > 2 && (b[0] & 255) == 0xEF && (b[1] & 255) == 0xBB ? 3 : 0;
        while (i < b.length && b[i] <= ' ' && b[i] >= 0) i++;
        String s = new String(b, i, Math.min(11, b.length - i), LATIN1).toLowerCase(Locale.ROOT);
        return s.startsWith("<?xml") || s.startsWith("<cheattable") || s.startsWith("<!--") || s.startsWith("<cheatentr");
    }

    private static Charset wide(byte[] b) {
        if ((b[0] & 255) == 0xFF && (b[1] & 255) == 0xFE) return Charset.forName("UTF-16LE");
        if ((b[0] & 255) == 0xFE && (b[1] & 255) == 0xFF) return Charset.forName("UTF-16BE");
        return null;
    }

    private static byte[] narrow(byte[] b) {
        return new String(b, 2, b.length - 2, wide(b)).getBytes(UTF8);
    }

    private static boolean validUtf8(byte[] b) {
        int more = 0;
        for (byte x : b) {
            int c = x & 255;
            if (more > 0) {
                if ((c & 0xC0) != 0x80) return false;
                more--;
            } else if (c >= 0x80) {
                if ((c & 0xE0) == 0xC0) more = 1;
                else if ((c & 0xF0) == 0xE0) more = 2;
                else if ((c & 0xF8) == 0xF0) more = 3;
                else return false;
            }
        }
        return true;
    }

    /** Reads the document. Elements named in "skip" (lower case) are passed over, their contents cost no memory. */
    static Node parse(byte[] in, Set<String> skip) throws IOException {
        byte[] b = in.length > 2 && wide(in) != null ? narrow(in) : in;
        TrainerXml x = new TrainerXml(b, 0);
        Node root = new Node("");
        x.content(root, skip);
        return root;
    }

    /** Fills a stack of open elements without recursion, so deep nesting cannot exhaust the thread's stack. */
    private void content(Node root, Set<String> skip) throws IOException {
        List<Node> open = new ArrayList<>();
        List<StringBuilder> texts = new ArrayList<>();
        open.add(root);
        texts.add(new StringBuilder());
        while (p < b.length && !open.isEmpty()) {
            int lt = p;
            while (lt < b.length && b[lt] != '<') lt++;
            StringBuilder text = texts.get(texts.size() - 1);
            if (lt > p && text.length() < MAX_TEXT) text.append(plain(p, Math.min(lt, p + MAX_TEXT)));
            p = lt;
            if (p >= b.length) break;
            if (at("<!--")) {
                p = after("-->", p + 4);
            } else if (at("<![CDATA[")) {
                int e = find("]]>", p + 9);
                if (text.length() < MAX_TEXT) text.append(new String(b, p + 9, Math.min(e - p - 9, MAX_TEXT), charset));
                p = Math.min(b.length, e + 3);
            } else if (at("<?")) {
                p = after("?>", p + 2);
            } else if (at("<!")) {
                p = after(">", p + 2);
            } else if (at("</")) {
                p += 2;
                String name = word();
                p = after(">", p);
                /* A missing end tag closes with the element around it. A stray one is ignored. */
                int k = open.size() - 1;
                while (k > 0 && !open.get(k).name.equals(name)) k--;
                while (k > 0 && open.size() > k) {
                    int last = open.size() - 1;
                    open.get(last).text = texts.get(last).toString();
                    open.remove(last);
                    texts.remove(last);
                }
            } else {
                p++;
                Node n = new Node(word());
                if (n.name.isEmpty()) continue;
                if (++nodes > MAX_NODES) throw new IOException("the table has too many entries");
                boolean closed = attributes(n);
                if (skip.contains(n.name.toLowerCase(Locale.ROOT))) {
                    if (!closed) p = after("</" + n.name + ">", p);
                    continue;
                }
                if (open.size() >= MAX_DEPTH) throw new IOException("the table is nested too deeply");
                open.get(open.size() - 1).add(n);
                if (!closed) {
                    open.add(n);
                    texts.add(new StringBuilder());
                }
            }
        }
        for (int i = 0; i < open.size(); i++) open.get(i).text = texts.get(i).toString();
    }

    private boolean at(String s) {
        if (p + s.length() > b.length) return false;
        for (int i = 0; i < s.length(); i++) if (b[p + i] != s.charAt(i)) return false;
        return true;
    }

    private int find(String s, int from) {
        int last = b.length - s.length();
        for (int i = from; i <= last; i++) {
            int k = 0;
            while (k < s.length() && b[i + k] == s.charAt(k)) k++;
            if (k == s.length()) return i;
        }
        return b.length;
    }

    private int after(String s, int from) {
        return Math.min(b.length, find(s, from) + s.length());
    }

    private String word() {
        int from = p;
        while (p < b.length && p - from < 128 && (Character.isLetterOrDigit(b[p] & 255) || b[p] == '_' || b[p] == '-'
                || b[p] == ':' || b[p] == '.')) p++;
        return new String(b, from, p - from, LATIN1);
    }

    private void blanks() {
        while (p < b.length && b[p] <= ' ' && b[p] >= 0) p++;
    }

    /** Returns true for an element that ends in itself. */
    private boolean attributes(Node n) {
        while (p < b.length) {
            blanks();
            if (p >= b.length) return true;
            if (b[p] == '>') {
                p++;
                return false;
            }
            if (at("/>")) {
                p += 2;
                return true;
            }
            String key = word();
            if (key.isEmpty()) {
                p++;
                continue;
            }
            blanks();
            if (p >= b.length || b[p] != '=') continue;
            p++;
            blanks();
            if (p >= b.length || b[p] != '"' && b[p] != '\'') continue;
            byte q = b[p++];
            int from = p;
            while (p < b.length && b[p] != q) p++;
            n.put(key, plain(from, Math.min(p, from + MAX_TEXT)));
            p++;
        }
        return true;
    }

    /** Text with the five entities XML has by itself and character numbers. Anything else stays as it is written. */
    private String plain(int from, int to) {
        String s = new String(b, from, to - from, charset);
        int amp = s.indexOf('&');
        if (amp < 0) return s;
        StringBuilder out = new StringBuilder(s.length());
        int i = 0;
        while (amp >= 0) {
            out.append(s, i, amp);
            int semi = s.indexOf(';', amp);
            String e = semi < 0 || semi - amp > 10 ? "" : s.substring(amp + 1, semi);
            int c = entity(e);
            if (c < 0) {
                out.append('&');
                i = amp + 1;
            } else {
                out.appendCodePoint(c);
                i = semi + 1;
            }
            amp = s.indexOf('&', i);
        }
        return out.append(s, i, s.length()).toString();
    }

    private static int entity(String e) {
        switch (e) {
            case "lt": return '<';
            case "gt": return '>';
            case "amp": return '&';
            case "quot": return '"';
            case "apos": return '\'';
            default: break;
        }
        if (e.length() < 2 || e.charAt(0) != '#') return -1;
        boolean hex = e.charAt(1) == 'x' || e.charAt(1) == 'X';
        try {
            int c = Integer.parseInt(e.substring(hex ? 2 : 1), hex ? 16 : 10);
            return Character.isValidCodePoint(c) ? c : -1;
        } catch (NumberFormatException x) {
            return -1;
        }
    }
}
