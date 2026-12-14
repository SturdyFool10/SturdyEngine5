import dev.sturdy.Value;
import dev.sturdy.script.Script;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/** Typed payloads with dev.sturdy.Value (compiled from FFI/bindings/java): decodes the Value it is called with, adds fields, returns a Value. */
public class JavaTypedScript implements Script {
    @Override @SuppressWarnings("unchecked") public byte[] call(String function, byte[] args) {
        if (function.equals("bad")) {
            try { Value.decode(new byte[] {1, 2, 3}); return "accepted".getBytes(); } catch (Value.FormatException e) { return e.getMessage().getBytes(); }
        }
        Map<String, Object> v = (Map<String, Object>) Value.decode(args);
        v.put("seen_by", "java");
        List<Object> items = new ArrayList<>();
        items.add(1L);
        items.add(2.5);
        items.add("x");
        v.put("items", items);
        v.put("empty", new ArrayList<>());
        v.put("nothing", null);
        return Value.encode(v);
    }
}
