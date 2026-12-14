package dev.sturdy.script;

/**
 * A game script written in Java: the object the engine's script host drives. Implement what you need; everything has a default.
 *
 * <p>Load it with the script language {@code "java"}: the {@code class} option names the implementing class (a public class with a public no-argument
 * constructor) and the {@code classpath} option (or the script's path) says where its classes are (a directory or a jar; several entries separated by the
 * platform's path separator). Every load gets its own class loader, so a hot reload really loads the new classes.
 *
 * <p>Threading: every method runs with the engine's script lock held, one at a time, on the thread that drives the engine's updates (the JVM attaches that
 * thread for you). Payloads are byte arrays; an encoded {@code Value} (see {@code dev.sturdy.Value}) is the usual shape. An exception thrown from {@code start}
 * or from a call is reported to the caller with its stack; one thrown from {@code update} marks the script unhealthy (it stops being ticked until reloaded).
 */
public interface Script {
    /** The script is starting. Keep {@code host}: it is how the script reaches the engine and other scripts. Throw to abort the load. */
    default void start(Host host) throws Exception {}

    /** Once per engine update, in module start order. */
    default void update(double deltaSeconds, double elapsedSeconds, long tick) throws Exception {}

    /** The script is being unloaded or replaced (after {@link #saveState()}). */
    default void stop() {}

    /** A function the script exposes, called by name from the host or another script. Throw to report failure. */
    default byte[] call(String function, byte[] args) throws Exception {
        throw new UnsupportedOperationException("no function '" + function + "'");
    }

    /** A message sent to this script or published on a topic it subscribed to. */
    default void onMessage(String from, String topic, byte[] payload) throws Exception {}

    /** Hot reload: what to hand to the replacement, or {@code null} for none. */
    default byte[] saveState() throws Exception {
        return null;
    }

    /** Hot reload: the previous version's state, before {@link #start}. Return {@code false} to refuse it. */
    default boolean restoreState(byte[] state) throws Exception {
        return true;
    }

    /**
     * An entity was attached ({@code ScriptHost::attach}). {@code entity} is {@code index | generation << 32}. Throw to refuse it. A script that overrides neither
     * this nor {@link #updateEntity} does not support entities.
     */
    default void attach(long entity, byte[] args) throws Exception {}

    /** The entity is no longer attached (it may already be dead). */
    default void detach(long entity) {}

    /** Once per update for every attached entity, after {@link #update}. */
    default void updateEntity(long entity, double deltaSeconds, double elapsedSeconds, long tick) throws Exception {}
}
