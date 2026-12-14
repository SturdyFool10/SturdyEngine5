using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text;

namespace Sturdy.Script
{
    /// <summary>The table of engine functions the host layer hands over once (see DotNet.cpp: <c>HostTable</c>).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct HostTable
    {
        public delegate* unmanaged<IntPtr, byte*, nuint, byte*, nuint, void> Log;
        public delegate* unmanaged<IntPtr, byte*, nuint, byte*, nuint, int> HostCall;
        public delegate* unmanaged<IntPtr, byte*, nuint, byte*, nuint, byte*, nuint, int> Send;
        public delegate* unmanaged<IntPtr, byte*, nuint, byte*, nuint, long> Publish;
        public delegate* unmanaged<IntPtr, byte*, nuint, int> Subscribe;
        public delegate* unmanaged<IntPtr, byte*, nuint, int> Unsubscribe;
        public delegate* unmanaged<byte*, nuint, void> SetResult;
        public delegate* unmanaged<byte*, nuint, void> SetError;
        public delegate* unmanaged<nuint> ResultSize;
        public delegate* unmanaged<byte*, void> ResultCopy;
    }

    internal static unsafe class Natives
    {
        public static HostTable Table;

        public static byte[] TakeResult()
        {
            nuint size = Table.ResultSize();
            var bytes = new byte[(int)size];
            fixed (byte* p = bytes) if (size > 0) Table.ResultCopy(p);
            return bytes;
        }

        public static string TakeError() => Encoding.UTF8.GetString(TakeResult());

        public static void Result(byte[] bytes)
        {
            bytes ??= Array.Empty<byte>();
            fixed (byte* p = bytes) Table.SetResult(p, (nuint)bytes.Length);
        }

        public static void Error(string text)
        {
            var bytes = Encoding.UTF8.GetBytes(text ?? "");
            fixed (byte* p = bytes) Table.SetError(p, (nuint)bytes.Length);
        }
    }

    /// <summary>One loaded script: its context, instance and host.</summary>
    internal sealed class Runner
    {
        public IScript Script;
        public Host Host;
        public AssemblyLoadContext Context;
        public bool SupportsEntities;
    }

    /// <summary>A context for one script's assembly: collectible (a reload drops the old one) and resolving this assembly from the default context.</summary>
    internal sealed class ScriptContext : AssemblyLoadContext
    {
        private readonly AssemblyDependencyResolver _resolver;

        public ScriptContext(string path) : base(isCollectible: true) => _resolver = new AssemblyDependencyResolver(path);

        protected override Assembly Load(AssemblyName name)
        {
            if (name.Name == typeof(IScript).Assembly.GetName().Name) return typeof(IScript).Assembly; // one IScript for everybody
            var path = _resolver.ResolveAssemblyToPath(name);
            return path != null ? LoadFromAssemblyPath(path) : null;
        }
    }

    /// <summary>The functions the engine's hosting layer calls through hostfxr. Each returns 0 on success and sets the error through the host table; nothing throws.</summary>
    public static unsafe class Entry
    {
        private static string Text(byte* p, nuint n) => Encoding.UTF8.GetString(p, (int)n);
        private static byte[] Bytes(byte* p, nuint n)
        {
            var bytes = new byte[(int)n];
            if (n > 0) Marshal.Copy((IntPtr)p, bytes, 0, (int)n);
            return bytes;
        }

        private static Runner Get(IntPtr handle) => (Runner)GCHandle.FromIntPtr(handle).Target;

        private static string Describe(Exception e) => (e is TargetInvocationException t && t.InnerException != null ? t.InnerException : e).ToString();

        private static int Guard(Action action)
        {
            try { action(); return 0; }
            catch (Exception e) { Natives.Error(Describe(e)); return 1; }
        }

        [UnmanagedCallersOnly]
        public static int Init(HostTable* table)
        {
            Natives.Table = *table;
            return 0;
        }

        /// <summary>options is key\0value\0key\0value\0 (a trailing double NUL ends it).</summary>
        [UnmanagedCallersOnly]
        public static int Create(byte* assemblyPath, nuint assemblyLength, byte* className, nuint classLength, IntPtr context, byte* name, nuint nameLength, byte* options, nuint optionsLength, IntPtr* handle)
        {
            try
            {
                string path = Text(assemblyPath, assemblyLength), type = Text(className, classLength);
                var map = new Dictionary<string, string>();
                var parts = Text(options, optionsLength).Split('\0');
                for (int i = 0; i + 1 < parts.Length; i += 2) if (parts[i].Length > 0) map[parts[i]] = parts[i + 1];
                var alc = new ScriptContext(path);
                var assembly = alc.LoadFromAssemblyPath(Path.GetFullPath(path));
                var t = assembly.GetType(type, throwOnError: true);
                if (!typeof(IScript).IsAssignableFrom(t)) throw new InvalidCastException($"{type} does not implement Sturdy.Script.IScript");
                var script = (IScript)Activator.CreateInstance(t);
                var runner = new Runner { Script = script, Context = alc, Host = new Host(context, Text(name, nameLength), map) };
                foreach (var m in t.GetMethods(BindingFlags.Public | BindingFlags.Instance | BindingFlags.DeclaredOnly))
                    if (m.Name == "Attach" || m.Name == "UpdateEntity" || m.Name.EndsWith(".Attach") || m.Name.EndsWith(".UpdateEntity")) runner.SupportsEntities = true;
                foreach (var m in t.GetMethods(BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.DeclaredOnly))
                    if (m.Name.EndsWith(".Attach") || m.Name.EndsWith(".UpdateEntity")) runner.SupportsEntities = true;
                *handle = GCHandle.ToIntPtr(GCHandle.Alloc(runner));
                return 0;
            }
            catch (Exception e) { Natives.Error(Describe(e)); return 1; }
        }

        [UnmanagedCallersOnly]
        public static void Release(IntPtr handle)
        {
            var gc = GCHandle.FromIntPtr(handle);
            var runner = (Runner)gc.Target;
            gc.Free();
            runner.Script = null;
            runner.Context.Unload();
        }

        [UnmanagedCallersOnly] public static int Start(IntPtr h) => Guard(() => { var r = Get(h); r.Script.Start(r.Host); });
        [UnmanagedCallersOnly] public static int Update(IntPtr h, double dt, double elapsed, ulong tick) => Guard(() => Get(h).Script.Update(dt, elapsed, tick));
        [UnmanagedCallersOnly] public static int Stop(IntPtr h) => Guard(() => Get(h).Script.Stop());

        [UnmanagedCallersOnly]
        public static int Call(IntPtr h, byte* function, nuint functionLength, byte* args, nuint argsLength) =>
            Guard(() => Natives.Result(Get(h).Script.Call(Text(function, functionLength), Bytes(args, argsLength))));

        [UnmanagedCallersOnly]
        public static int OnMessage(IntPtr h, byte* from, nuint fromLength, byte* topic, nuint topicLength, byte* payload, nuint payloadLength) =>
            Guard(() => Get(h).Script.OnMessage(Text(from, fromLength), Text(topic, topicLength), Bytes(payload, payloadLength)));

        /// <summary>1 with the state in the result slot, 0 for none, -1 for an error.</summary>
        [UnmanagedCallersOnly]
        public static int SaveState(IntPtr h)
        {
            try
            {
                var state = Get(h).Script.SaveState();
                if (state == null) return 0;
                Natives.Result(state);
                return 1;
            }
            catch (Exception e) { Natives.Error(Describe(e)); return -1; }
        }

        /// <summary>1 accepted, 0 refused, -1 error.</summary>
        [UnmanagedCallersOnly]
        public static int RestoreState(IntPtr h, byte* state, nuint length)
        {
            try { return Get(h).Script.RestoreState(Bytes(state, length)) ? 1 : 0; }
            catch (Exception e) { Natives.Error(Describe(e)); return -1; }
        }

        [UnmanagedCallersOnly] public static int SupportsEntities(IntPtr h) => Get(h).SupportsEntities ? 1 : 0;
        [UnmanagedCallersOnly] public static int Attach(IntPtr h, ulong entity, byte* args, nuint length) => Guard(() => Get(h).Script.Attach(entity, Bytes(args, length)));
        [UnmanagedCallersOnly] public static int Detach(IntPtr h, ulong entity) => Guard(() => Get(h).Script.Detach(entity));
        [UnmanagedCallersOnly] public static int UpdateEntity(IntPtr h, ulong entity, double dt, double elapsed, ulong tick) => Guard(() => Get(h).Script.UpdateEntity(entity, dt, elapsed, tick));
    }
}
