package dev.sturdy.script;

import java.io.File;
import java.net.URL;
import java.net.URLClassLoader;
import java.util.ArrayList;
import java.util.List;

/**
 * The engine's end of a Java script: loads the class in a class loader of its own, creates the instance, and gives the C++ side one flat set of methods to call.
 * Not for scripts to use.
 */
public final class Runner {
    private final Script script;
    private final Host host;
    private final URLClassLoader loader;

    private Runner(Script script, Host host, URLClassLoader loader) {
        this.script = script;
        this.host = host;
        this.loader = loader;
    }

    /** Called from native code: builds a runner for {@code className} found on {@code classpath}. */
    public static Runner create(String className, String classpath, long context, String name, String[] options) throws Exception {
        List<URL> urls = new ArrayList<>();
        if (classpath != null && !classpath.isEmpty()) {
            for (String entry : classpath.split(File.pathSeparator)) {
                if (!entry.isEmpty()) urls.add(new File(entry).toURI().toURL());
            }
        }
        URLClassLoader loader = new URLClassLoader(urls.toArray(new URL[0]), Runner.class.getClassLoader());
        Class<?> type = Class.forName(className, true, loader);
        if (!Script.class.isAssignableFrom(type)) {
            throw new IllegalArgumentException(className + " does not implement dev.sturdy.script.Script");
        }
        Script instance = (Script) type.getDeclaredConstructor().newInstance();
        java.util.Map<String, String> map = new java.util.LinkedHashMap<>();
        for (int i = 0; options != null && i + 1 < options.length; i += 2) map.put(options[i], options[i + 1]);
        return new Runner(instance, new Host(context, name, map), loader);
    }

    public void start() throws Exception { script.start(host); }
    public void update(double dt, double elapsed, long tick) throws Exception { script.update(dt, elapsed, tick); }
    public void stop() { script.stop(); }
    public byte[] call(String function, byte[] args) throws Exception { return script.call(function, args); }
    public void onMessage(String from, String topic, byte[] payload) throws Exception { script.onMessage(from, topic, payload); }
    public byte[] saveState() throws Exception { return script.saveState(); }
    public boolean restoreState(byte[] state) throws Exception { return script.restoreState(state); }
    public void attach(long entity, byte[] args) throws Exception { script.attach(entity, args); }
    public void detach(long entity) { script.detach(entity); }
    public void updateEntity(long entity, double dt, double elapsed, long tick) throws Exception { script.updateEntity(entity, dt, elapsed, tick); }

    /** Whether the script overrides {@code attach} or {@code updateEntity} (so it supports entities). */
    public boolean supportsEntities() {
        for (String method : new String[] {"attach", "updateEntity"}) {
            for (java.lang.reflect.Method m : script.getClass().getMethods()) {
                if (m.getName().equals(method) && m.getDeclaringClass() != Script.class) return true;
            }
        }
        return false;
    }

    /** For native code: a throwable as text, with its stack. */
    public static String describe(Throwable t) {
        java.io.StringWriter text = new java.io.StringWriter();
        t.printStackTrace(new java.io.PrintWriter(text));
        return text.toString().stripTrailing();
    }

    /** Releases the class loader (the classes become collectable). */
    public void close() {
        try { loader.close(); } catch (java.io.IOException ignored) { }
    }
}
