import dev.sturdy.Value;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Checks dev.sturdy.Value against the vector list every language's Value codec shares. Usage: ValueCheck value_vectors.txt */
public final class ValueCheck {
    private static byte[] fromHex(String hex) {
        byte[] out = new byte[hex.length() / 2];
        for (int i = 0; i < out.length; i++) out[i] = (byte) Integer.parseInt(hex.substring(2 * i, 2 * i + 2), 16);
        return out;
    }

    public static void main(String[] args) throws Exception {
        int ok = 0, bad = 0, failures = 0;
        for (String line : Files.readAllLines(Path.of(args[0]))) {
            if (line.isEmpty() || line.charAt(0) == '#') continue;
            String[] parts = line.split(" ", -1);
            byte[] bytes = fromHex(parts[2]);
            if (parts[0].equals("ok")) {
                try {
                    Object value = Value.decode(bytes);
                    String text = Value.canonical(value);
                    if (!text.equals(parts[3])) { System.out.println(parts[1] + ": canonical text " + text + ", want " + parts[3]); failures++; }
                    if (!Arrays.equals(Value.encode(value), bytes)) { System.out.println(parts[1] + ": re-encoded to different bytes"); failures++; }
                } catch (Value.FormatException e) {
                    System.out.println(parts[1] + ": should decode: " + e.getMessage()); failures++;
                }
                ok++;
            } else {
                try { Value.decode(bytes); System.out.println(parts[1] + ": should be refused"); failures++; }
                catch (Value.FormatException expected) { }
                bad++;
            }
        }
        if (ok < 20 || bad < 20) { System.out.println("the vector file has too few cases (" + ok + " ok, " + bad + " bad)"); failures++; }

        Map<String, Object> map = new LinkedHashMap<>();
        map.put("name", "enemy.7");
        map.put("hp", 120);
        List<Object> pos = new ArrayList<>(List.of(1.5, -2.0, 0));
        map.put("pos", pos);
        @SuppressWarnings("unchecked") Map<String, Object> back = (Map<String, Object>) Value.decode(Value.encode(map));
        if (!Long.valueOf(120).equals(back.get("hp"))) { System.out.println("an Integer should read back as a Long"); failures++; }
        if (back.containsKey("missing")) { System.out.println("a missing key was found"); failures++; }
        if (Value.looksEncoded("hello".getBytes())) { System.out.println("plain text looks encoded"); failures++; }
        try { Value.encode("lone surrogate \ud800"); System.out.println("a lone surrogate should not encode"); failures++; } catch (Value.FormatException expected) { }
        System.out.println("java value codec: " + ok + " ok vectors, " + bad + " bad vectors, " + failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
