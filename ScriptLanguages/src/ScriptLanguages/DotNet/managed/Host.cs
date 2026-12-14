using System;
using System.Collections.Generic;
using System.Text;

namespace Sturdy.Script
{
    /// <summary>What a .NET script can do to the engine: log, call host functions the application registered, and message other scripts.</summary>
    public sealed unsafe class Host
    {
        private readonly IntPtr _context;
        private readonly Dictionary<string, string> _options;

        internal Host(IntPtr context, string name, Dictionary<string, string> options)
        {
            _context = context;
            Name = name;
            _options = options;
        }

        /// <summary>The name this script was loaded under.</summary>
        public string Name { get; }

        /// <summary>A load option the application gave this script (<c>ScriptSource::options</c>), or null.</summary>
        public string Option(string key) => _options.TryGetValue(key, out var value) ? value : null;

        private static byte[] Utf8(string text) => Encoding.UTF8.GetBytes(text ?? "");

        /// <summary>Logs <paramref name="text"/>; level is "trace", "debug", "info", "warn" or "error" (anything else is info).</summary>
        public void Log(string level, string text)
        {
            byte[] l = Utf8(level), t = Utf8(text);
            fixed (byte* lp = l) fixed (byte* tp = t) Natives.Table.Log(_context, lp, (nuint)l.Length, tp, (nuint)t.Length);
        }

        /// <summary>Calls a host function the application registered (<c>ScriptRegistry::add_function</c>) by name. Throws when it does not exist or fails.</summary>
        public byte[] Call(string function, byte[] payload)
        {
            byte[] f = Utf8(function), p = payload ?? Array.Empty<byte>();
            fixed (byte* fp = f) fixed (byte* pp = p)
            {
                if (Natives.Table.HostCall(_context, fp, (nuint)f.Length, pp, (nuint)p.Length) == 0) throw new InvalidOperationException(Natives.TakeError());
            }
            return Natives.TakeResult();
        }

        /// <summary>Queues a message for the script <paramref name="script"/>; false when it is not loaded. Delivered at the next update boundary.</summary>
        public bool Send(string script, string topic, byte[] payload)
        {
            byte[] s = Utf8(script), t = Utf8(topic), p = payload ?? Array.Empty<byte>();
            fixed (byte* sp = s) fixed (byte* tp = t) fixed (byte* pp = p) return Natives.Table.Send(_context, sp, (nuint)s.Length, tp, (nuint)t.Length, pp, (nuint)p.Length) != 0;
        }

        /// <summary>Queues a message for every script subscribed to <paramref name="topic"/> except this one; returns how many will get it.</summary>
        public long Publish(string topic, byte[] payload)
        {
            byte[] t = Utf8(topic), p = payload ?? Array.Empty<byte>();
            fixed (byte* tp = t) fixed (byte* pp = p) return Natives.Table.Publish(_context, tp, (nuint)t.Length, pp, (nuint)p.Length);
        }

        public bool Subscribe(string topic)
        {
            byte[] t = Utf8(topic);
            fixed (byte* tp = t) return Natives.Table.Subscribe(_context, tp, (nuint)t.Length) != 0;
        }

        public bool Unsubscribe(string topic)
        {
            byte[] t = Utf8(topic);
            fixed (byte* tp = t) return Natives.Table.Unsubscribe(_context, tp, (nuint)t.Length) != 0;
        }
    }
}
