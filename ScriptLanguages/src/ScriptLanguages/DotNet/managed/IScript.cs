using System;

namespace Sturdy.Script
{
    /// <summary>
    /// A game script written in .NET: the object the engine's script host drives. Implement what you need; everything has a default.
    /// Load it with the script language "dotnet": the <c>assembly</c> option is the path of the assembly and <c>class</c> the full name of the implementing
    /// class (public, with a public parameterless constructor). Every load gets its own collectible load context, so a hot reload loads the new assembly.
    /// Every method runs with the engine's script lock held, one at a time, on the thread that drives the engine's updates. An exception thrown from
    /// <see cref="Start"/> or <see cref="Call"/> is reported to the caller with its stack; one thrown from <see cref="Update"/> marks the script unhealthy.
    /// </summary>
    public interface IScript
    {
        /// <summary>The script is starting; keep <paramref name="host"/>. Throw to abort the load.</summary>
        void Start(Host host) { }
        /// <summary>Once per engine update, in module start order.</summary>
        void Update(double deltaSeconds, double elapsedSeconds, ulong tick) { }
        /// <summary>The script is being unloaded or replaced (after <see cref="SaveState"/>).</summary>
        void Stop() { }
        /// <summary>A function the script exposes, called by name. Throw to report failure.</summary>
        byte[] Call(string function, byte[] args) => throw new NotSupportedException($"no function '{function}'");
        /// <summary>A message sent to this script or published on a topic it subscribed to.</summary>
        void OnMessage(string from, string topic, byte[] payload) { }
        /// <summary>Hot reload: what to hand to the replacement, or null for none.</summary>
        byte[] SaveState() => null;
        /// <summary>Hot reload: the previous version's state, before <see cref="Start"/>. Return false to refuse it.</summary>
        bool RestoreState(byte[] state) => true;
        /// <summary>An entity was attached (<c>entity</c> is <c>index | generation &lt;&lt; 32</c>). Throw to refuse it. Override this or <see cref="UpdateEntity"/> to support entities.</summary>
        void Attach(ulong entity, byte[] args) { }
        /// <summary>The entity is no longer attached (it may already be dead).</summary>
        void Detach(ulong entity) { }
        /// <summary>Once per update for every attached entity, after <see cref="Update"/>.</summary>
        void UpdateEntity(ulong entity, double deltaSeconds, double elapsedSeconds, ulong tick) { }
    }
}
