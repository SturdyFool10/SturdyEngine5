// Checks SturdyValue.cs against the vector list every language's Value codec shares (value_vectors.txt): decode to the canonical text, re-encode to the
// same bytes, refuse the bad ones. Usage: CsValueCheck <value_vectors.txt>
using System;
using System.IO;
using System.Linq;
using Sturdy;

public static class CsValueCheck
{
    private static byte[] FromHex(string hex) => Enumerable.Range(0, hex.Length / 2).Select(i => Convert.ToByte(hex.Substring(2 * i, 2), 16)).ToArray();

    public static int Main(string[] args)
    {
        int ok = 0, bad = 0, failures = 0;
        foreach (var line in File.ReadLines(args[0]))
        {
            if (line.Length == 0 || line[0] == '#') continue;
            var parts = line.Split(' ');
            var bytes = FromHex(parts[2]);
            if (parts[0] == "ok")
            {
                try
                {
                    var value = SturdyValue.Decode(bytes);
                    var text = SturdyValue.Canonical(value);
                    if (text != parts[3]) { Console.WriteLine($"{parts[1]}: canonical text {text}, want {parts[3]}"); failures++; }
                    if (!SturdyValue.Encode(value).AsSpan().SequenceEqual(bytes)) { Console.WriteLine($"{parts[1]}: re-encoded to different bytes"); failures++; }
                }
                catch (SturdyValueException e) { Console.WriteLine($"{parts[1]}: should decode: {e.Message}"); failures++; }
                ok++;
            }
            else
            {
                try { SturdyValue.Decode(bytes); Console.WriteLine($"{parts[1]}: should be refused"); failures++; }
                catch (SturdyValueException) { }
                bad++;
            }
        }
        if (ok < 20 || bad < 20) { Console.WriteLine($"the vector file has too few cases ({ok} ok, {bad} bad)"); failures++; }

        var map = new SturdyMap().With("name", "enemy.7").With("hp", 120L).With("pos", new System.Collections.Generic.List<object> { 1.5, -2.0, 0L });
        var round = (SturdyMap)SturdyValue.Decode(SturdyValue.Encode(map));
        if (!round.TryGet("hp", out var hp) || (long)hp != 120L) { Console.WriteLine("lookup after a round trip failed"); failures++; }
        if (round.TryGet("missing", out _)) { Console.WriteLine("a missing key was found"); failures++; }
        if (SturdyValue.LooksEncoded(new byte[] { (byte)'h' })) { Console.WriteLine("plain text looks encoded"); failures++; }
        Console.WriteLine($"csharp value codec: {ok} ok vectors, {bad} bad vectors, {failures} failures");
        return failures == 0 ? 0 : 1;
    }
}
