import dev.sturdy.script.Host;
import dev.sturdy.script.Script;

import java.nio.charset.StandardCharsets;

/** The Java version of the script every language runs in ScriptLanguagesTest: the same functions, behaviour and failure modes. */
public class JavaTestScript implements Script {
    private Host host;
    private long ticks;
    private boolean armed;
    private String received = "";
    private String version = "v1";

    private static byte[] b(String s) { return s.getBytes(StandardCharsets.UTF_8); }
    private static String s(byte[] b) { return new String(b, StandardCharsets.UTF_8); }

    @Override public void start(Host host) {
        this.host = host;
        if (host.option("version") != null) version = host.option("version");
        host.log("info", "java script " + host.name() + " started");
    }

    @Override public void update(double dt, double elapsed, long tick) {
        ticks++;
        if (armed) throw new IllegalStateException("boom in update");
    }

    @Override public byte[] call(String function, byte[] args) throws Exception {
        switch (function) {
            case "count": return b(Long.toString(ticks));
            case "echo": return args;
            case "twice": return host.call("twice", args);
            case "fail": throw new RuntimeException("kaboom");
            case "arm": armed = true; return new byte[0];
            case "ping": host.send(s(args), "hello", b("world")); return new byte[0];
            case "last": return b(received);
            case "version": return b(version);
            default: throw new UnsupportedOperationException("no function '" + function + "'");
        }
    }

    @Override public void onMessage(String from, String topic, byte[] payload) { received = from + ":" + topic + "=" + s(payload); }
    @Override public byte[] saveState() { return b(Long.toString(ticks)); }
    @Override public boolean restoreState(byte[] state) { ticks = Long.parseLong(s(state)); return true; }
}
