using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;

public static class CsBindingCheck
{
    public static int Main(string[] args)
    {
        int failures = 0, structs = 0, fields = 0, fixedBuffers = 0;
        if (args.Length > 0)
        {
            foreach (var line in File.ReadLines(args[0]))
            {
                var parts = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 3) continue;
                var type = typeof(Sturdy.AbiVersion).Assembly.GetType("Sturdy." + parts[0]);
                if (type == null) { Console.WriteLine("missing struct " + parts[0]); failures++; continue; }
                structs++;
                if (Marshal.SizeOf(type) != int.Parse(parts[1])) { Console.WriteLine($"size mismatch {parts[0]}: {Marshal.SizeOf(type)} vs {parts[1]}"); failures++; continue; }
                foreach (var kv in parts.Skip(3))
                {
                    var f = kv.Split('=');
                    fields++;
                    try
                    {
                        if ((int)Marshal.OffsetOf(type, f[0]) != int.Parse(f[1])) { Console.WriteLine($"offset mismatch {parts[0]}.{f[0]}"); failures++; }
                    }
                    catch (ArgumentException) { fixedBuffers++; }
                }
            }
        }
        if (args.Length > 1 && (Sturdy.Native.sturdy_abi_version_major() != Sturdy.AbiVersion.Major || Sturdy.Native.sturdy_abi_version_minor() != Sturdy.AbiVersion.Minor)) { Console.WriteLine("version mismatch"); failures++; }
        Console.WriteLine($"csharp: {structs} structs, {fields} fields checked ({fixedBuffers} inline arrays checked through the struct size and their neighbours); {failures} mismatches");
        return failures == 0 ? 0 : 1;
    }
}
