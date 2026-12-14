package dev.sturdy.script;

/**
 * What a Java script can do to the engine: log, call host functions the application registered, and message other scripts. The methods are bound to the
 * engine when the JVM is created ({@code RegisterNatives}); a script never constructs this.
 */
public final class Host {
    private final long context;
    private final String name;
    private final java.util.Map<String, String> options;

    Host(long context, String name, java.util.Map<String, String> options) {
        this.context = context;
        this.name = name;
        this.options = options;
    }

    /** A load option the application gave this script ({@code ScriptSource::options}), or {@code null}. */
    public String option(String key) {
        return options.get(key);
    }

    /** The name this script was loaded under. */
    public String name() {
        return name;
    }

    /** Logs {@code text}; level is "trace", "debug", "info", "warn" or "error" (anything else is info). */
    public native void log(String level, String text);

    /** Calls a host function the application registered ({@code ScriptRegistry::add_function}) by name. Throws when it does not exist or fails. */
    public native byte[] call(String function, byte[] payload);

    /** Queues a message for the script {@code script}; false when it is not loaded. Delivered at the next update boundary. */
    public native boolean send(String script, String topic, byte[] payload);

    /** Queues a message for every script subscribed to {@code topic} except this one; returns how many will get it. */
    public native long publish(String topic, byte[] payload);

    public native boolean subscribe(String topic);

    public native boolean unsubscribe(String topic);
}
