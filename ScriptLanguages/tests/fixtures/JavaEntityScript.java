import dev.sturdy.script.Script;

import java.nio.charset.StandardCharsets;

/** A behaviour: one script, many entities. `log` returns what it saw. */
public class JavaEntityScript implements Script {
    private final StringBuilder events = new StringBuilder();

    @Override public void attach(long entity, byte[] args) {
        String text = new String(args, StandardCharsets.UTF_8);
        if (text.equals("refuse")) throw new IllegalArgumentException("java refuses");
        events.append("attach ").append(Long.toUnsignedString(entity)).append(' ').append(text).append(';');
    }

    @Override public void detach(long entity) { events.append("detach ").append(Long.toUnsignedString(entity)).append(';'); }

    @Override public void updateEntity(long entity, double dt, double elapsed, long tick) {
        events.append("update ").append(Long.toUnsignedString(entity)).append(' ').append(tick).append(';');
    }

    @Override public byte[] call(String function, byte[] args) {
        return events.toString().getBytes(StandardCharsets.UTF_8);
    }
}
