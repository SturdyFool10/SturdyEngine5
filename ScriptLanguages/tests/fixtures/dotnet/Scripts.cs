using System;
using System.Collections.Generic;
using System.Text;
using Sturdy;
using Sturdy.Script;

/// <summary>The .NET version of the script every language runs in ScriptLanguagesTest: the same functions, behaviour and failure modes.</summary>
public class DotNetTestScript : IScript
{
    private Host _host;
    private long _ticks;
    private bool _armed;
    private string _received = "";
    private string _version = "v1";

    private static byte[] B(string s) => Encoding.UTF8.GetBytes(s);
    private static string S(byte[] b) => Encoding.UTF8.GetString(b);

    public void Start(Host host)
    {
        _host = host;
        if (host.Option("version") != null) _version = host.Option("version");
        host.Log("info", "dotnet script " + host.Name + " started");
    }

    public void Update(double dt, double elapsed, ulong tick)
    {
        _ticks++;
        if (_armed) throw new InvalidOperationException("boom in update");
    }

    public byte[] Call(string function, byte[] args)
    {
        switch (function)
        {
            case "count": return B(_ticks.ToString());
            case "echo": return args;
            case "twice": return _host.Call("twice", args);
            case "fail": throw new Exception("kaboom");
            case "arm": _armed = true; return Array.Empty<byte>();
            case "ping": _host.Send(S(args), "hello", B("world")); return Array.Empty<byte>();
            case "last": return B(_received);
            case "version": return B(_version);
            default: throw new NotSupportedException("no function '" + function + "'");
        }
    }

    public void OnMessage(string from, string topic, byte[] payload) => _received = from + ":" + topic + "=" + S(payload);
    public byte[] SaveState() => B(_ticks.ToString());
    public bool RestoreState(byte[] state) { _ticks = long.Parse(S(state)); return true; }
}

/// <summary>A behaviour: one script, many entities. <c>log</c> returns what it saw.</summary>
public class DotNetEntityScript : IScript
{
    private readonly StringBuilder _events = new StringBuilder();

    public void Attach(ulong entity, byte[] args)
    {
        string text = Encoding.UTF8.GetString(args);
        if (text == "refuse") throw new ArgumentException("dotnet refuses");
        _events.Append("attach ").Append(entity).Append(' ').Append(text).Append(';');
    }

    public void Detach(ulong entity) => _events.Append("detach ").Append(entity).Append(';');
    public void UpdateEntity(ulong entity, double dt, double elapsed, ulong tick) => _events.Append("update ").Append(entity).Append(' ').Append(tick).Append(';');
    public byte[] Call(string function, byte[] args) => Encoding.UTF8.GetBytes(_events.ToString());
}

/// <summary>Typed payloads with SturdyValue: decodes the Value it is called with, adds fields, returns a Value.</summary>
public class DotNetTypedScript : IScript
{
    public byte[] Call(string function, byte[] args)
    {
        if (function == "bad")
        {
            try { SturdyValue.Decode(new byte[] { 1, 2, 3 }); return Encoding.UTF8.GetBytes("accepted"); }
            catch (SturdyValueException e) { return Encoding.UTF8.GetBytes(e.Message); }
        }
        var v = (SturdyMap)SturdyValue.Decode(args);
        v.With("seen_by", "dotnet");
        v.With("items", new List<object> { 1L, 2.5, "x" });
        v.With("empty", new List<object>());
        v.With("nothing", null);
        return SturdyValue.Encode(v);
    }
}
