#!/usr/bin/env python3
"""Builds the engine in "module mode" from the same sources that build in header mode.

A source file is three sections, and the code in the middle is the only part that is ever authored:

    // @pre      includes, defines, feature checks: everything before the first declaration
    ...
    // @code     the code
    ...
    // @post     optional trailer (cleanup); empty for almost every file

Header mode compiles the file as it is. Module mode (CMake option STURDY_MODULES) compiles a stitched copy: the @pre section is rewritten so the
engine packages that have a module are `import`ed instead of `#include`d, and `#line` directives keep diagnostics, debuggers and stack traces
pointing at the real file. Nothing is copied by hand, so there is one version of every file.

A file without markers still works: its @pre section is the leading run of comments, blank lines and preprocessor directives, up to the first
line of code. `migrate` writes the markers into files explicitly.

Sub-commands:
    wrapper   Generate a package's module interface (Sturdy.<Package>) and its manifest from the package's headers.
    stitch    Write the module-mode copy of one source file.
    migrate   Insert the section markers into source files (idempotent).

The generated interface is `export extern "C++" { #include <Package/...hpp> }`, which keeps every entity attached to the global module: symbol
names are unchanged, so module-mode and header-mode objects link together and a file may `import` a package or `#include` it.
"""
import argparse
import json
import os
import re
import shutil
import sys

INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')
DIRECTIVE = re.compile(r'^\s*#')
IF_OPEN = re.compile(r'^\s*#\s*if(def|ndef)?\b')
IF_CLOSE = re.compile(r'^\s*#\s*endif\b')
DEFINE = re.compile(r'^\s*#\s*define\s+([A-Za-z_]\w*)')
IFNDEF = re.compile(r'^\s*#\s*ifndef\s+([A-Za-z_]\w*)')
IMPLEMENTATION_GUARD = re.compile(r"^\s*#\s*if(?:def)?\s*\(?\s*(?:defined\s*\(?\s*)?([A-Z0-9_]*_IMPLEMENTATION)\b", re.M)
MARK_PRE, MARK_CODE, MARK_POST = "// @pre", "// @code", "// @post"

# The C headers that carry the standard library's macros (assert, errno, INT_MAX, NULL, M_PI, ...). A module exports no macros, so these are
# included textually, ahead of the imports, by every module unit and every stitched source; libc++'s wrappers for them include nothing but
# <__config>, so they cost next to nothing. The <c...> spellings are then covered by the std module like any other standard header.
C_PRELUDE = ["assert.h", "errno.h", "float.h", "inttypes.h", "limits.h", "math.h", "signal.h", "stdarg.h", "stddef.h", "stdint.h", "stdio.h",
             "stdlib.h", "string.h", "time.h", "wchar.h"]
# Standard headers that stay textual because the std module cannot stand in for them.
TEXTUAL_STD = {"version", "ciso646", "stdatomic.h"}
# Headers the C wrappers above include by name (libc++'s <math.h> uses std::numeric_limits), so they cannot be stubbed; they are small.
UNSTUBBED_STD = {"limits"}


def read_lines(path):
    with open(path, "rb") as handle:
        data = handle.read()
    text = data.decode("utf-8-sig")
    eol = "\r\n" if text.count("\r\n") > text.count("\n") / 2 else "\n"
    return text.splitlines(keepends=True), eol


def marker_index(lines, marker):
    for index, line in enumerate(lines):
        if line.strip() == marker:
            return index
    return None


def split_sections(lines):
    """Returns (pre, code, post, code_start) where code_start is the 0-based line the code section begins at."""
    code_at = marker_index(lines, MARK_CODE)
    if code_at is not None:
        post_at = marker_index(lines, MARK_POST)
        pre_start = 1 if marker_index(lines, MARK_PRE) == 0 else 0
        end = post_at if post_at is not None else len(lines)
        return lines[pre_start:code_at], lines[code_at + 1:end], (lines[post_at + 1:] if post_at is not None else []), code_at + 1
    # No markers: the pre section runs to the first line of code. Preprocessor conditionals are not treated as code, so an `#if` that wraps the
    # whole file (a platform guard) leaves the includes inside it in the pre section; the comments that document the first declaration are not.
    pre_end = 0
    index = 0
    in_block_comment = False
    while index < len(lines):
        stripped = lines[index].strip()
        if in_block_comment:
            in_block_comment = "*/" not in stripped
        elif not stripped or stripped.startswith("//"):
            pass
        elif stripped.startswith("/*"):
            in_block_comment = "*/" not in stripped
        elif DIRECTIVE.match(lines[index]):
            while index < len(lines) and lines[index].rstrip().endswith("\\"):
                index += 1
            pre_end = index + 1
        else:
            break
        index += 1
    return lines[:pre_end], lines[pre_end:], [], pre_end


def write_file(path, text):
    """Always rewrites the file. Skipping an unchanged output would be kinder to the build, but Ninja 1.13.2 aborts ("outputs_ready()"
    assertion in RefreshDyndepDependents) on an incremental build when a restat-style output a dyndep scan depends on is left untouched."""
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", newline="") as handle:
        handle.write(text)


def package_headers(src_dir, package, exclude_dirs):
    root = os.path.join(src_dir, package)
    found = []
    for base, dirs, files in os.walk(root):
        dirs[:] = sorted(d for d in dirs if d not in exclude_dirs)
        for name in sorted(files):
            if name.endswith((".hpp", ".h", ".hh", ".hxx")):
                relative = os.path.relpath(os.path.join(base, name), src_dir).replace(os.sep, "/")
                found.append(relative)
    return found


def scan_header(path, package):
    """Returns (top-level external includes, whether the header defines a macro other than its include guard)."""
    lines, _ = read_lines(path)
    externals, defines_macro = [], False
    depth, cont, guard = 0, False, None
    for line in lines:
        if cont:
            cont = line.rstrip().endswith("\\")
            continue
        cont = line.rstrip().endswith("\\") and DIRECTIVE.match(line) is not None
        if IF_OPEN.match(line):
            ifndef = IFNDEF.match(line)
            if depth == 0 and ifndef and guard is None:
                guard = ifndef.group(1)
            depth += 1
        elif IF_CLOSE.match(line):
            depth -= 1
        define = DEFINE.match(line)
        if define and define.group(1) != guard:
            defines_macro = True
        include = INCLUDE.match(line)
        if include and include.group(1) == "<" and depth == 0 and not include.group(2).startswith(package + "/"):
            if include.group(2) not in externals:
                externals.append(include.group(2))
    return externals, defines_macro


def is_std_module_header(name):
    """True for a standard-library header that `import std.compat;` replaces (so its include can be made a no-op)."""
    return "." not in name and "/" not in name and name not in TEXTUAL_STD


def std_header_names(modules_json):
    """The standard headers the std module covers: libc++'s std.cppm pulls one std/<header>.inc per header, next to the module source."""
    with open(modules_json) as handle:
        data = json.load(handle)
    for module in data.get("modules", []):
        if module.get("logical-name") == "std":
            inc_dir = os.path.join(os.path.dirname(os.path.abspath(modules_json)), os.path.dirname(module["source-path"]), "std")
            headers_dir = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(modules_json)), "..", "include", "c++", "v1"))
            # Only headers that exist: the module also lists some the library does not ship for this target (<stdfloat>), and a stub
            # that forwards to a header that is not there would break every scan.
            return sorted(n[:-4] for n in os.listdir(inc_dir)
                          if n.endswith(".inc") and is_std_module_header(n[:-4]) and n[:-4] not in UNSTUBBED_STD
                          and os.path.exists(os.path.join(headers_dir, n[:-4])))
    return []


DIRECTIVE_WORD = re.compile(r'^\s*#\s*(\w+)')
MACRO_DIRECTIVES = {"if", "ifdef", "ifndef", "elif", "elifdef", "elifndef", "else", "endif", "define", "undef"}


def resolve_include(line_match, name):
    """The include name (as an angle include would spell it) of an #include in the header called `name`."""
    kind, target = line_match.groups()
    if kind == '"':
        return os.path.normpath(os.path.join(os.path.dirname(name), target)).replace(os.sep, "/")
    return target


def macro_view(path, name, known=frozenset()):
    """What an import cannot carry from a header: its preprocessor directives (conditionals, #define, #undef) and nothing else. Includes of
    `known` headers stay (as angle includes), so the macros a header builds on come from the same views; every other include is dropped."""
    lines, eol = read_lines(path)
    # Comments go first: a directive-looking line inside one is not a directive, and a comment that starts on a kept directive's line may run on.
    text = re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", " ", "".join(lines), flags=re.DOTALL))
    lines = text.splitlines(keepends=True)
    out, keeping, continued = [], False, False
    for line in lines:
        if continued:
            continued = line.rstrip().endswith("\\")
            if keeping:
                out.append(line)
            continue
        word = DIRECTIVE_WORD.match(line)
        if word is None:
            continue
        continued = line.rstrip().endswith("\\")
        keeping = word.group(1) in MACRO_DIRECTIVES or (word.group(1) == "pragma" and re.match(r"^\s*#\s*pragma\s+once\b", line) is not None)
        if word.group(1) == "include":
            include = INCLUDE.match(line)
            if include and "<version>" in line:
                keeping = True
            elif include and resolve_include(include, name) in known:
                out.append(f"#include <{resolve_include(include, name)}>\n")
                continued = False
                continue
        if keeping:
            out.append(line)
    return "".join(l if l.endswith("\n") else l + "\n" for l in out)


def write_stubs(directory, stubs):
    """Replacement headers, name -> text. Once a file has imported its modules (STURDY_MODULE_STD_IMPORTED) a header a module provides is
    empty (including the real one again would only re-parse it) and one that defines macros is reduced to its macro view; before that, in a
    global module fragment or ahead of the imports, the real header is included."""
    shutil.rmtree(directory, ignore_errors=True)  # a name that stopped being provided must not keep shadowing the real header
    os.makedirs(directory, exist_ok=True)
    write_file(os.path.join(directory, ".stamp"), "")  # the build's declared output of this directory
    for name, text in sorted(stubs.items()):
        write_file(os.path.join(directory, name), f"#ifdef STURDY_MODULE_STD_IMPORTED\n{text}#else\n#include_next <{name}>\n#endif\n")


EMPTY_STUB = ""
STD_IMPORTED = "STURDY_MODULE_STD_IMPORTED 1"


def std_stub(name):
    return EMPTY_STUB


def external_stub(name, include_dirs, known):
    """A third-party header the ext module carries: its macro view (SPDLOG_API, FMT_* ...), found on the dependencies' include path."""
    for directory in include_dirs:
        candidate = os.path.join(directory, name)
        if os.path.isfile(candidate):
            return macro_view(candidate, name, known)
    return EMPTY_STUB


def package_stubs(manifest, known):
    """Stubs for one package's headers: what their preprocessor directives define, and their includes of other package headers (an umbrella
    header supplies the macros of the headers it includes)."""
    return {header: macro_view(os.path.join(manifest["src_dir"], header), header, known) for header in manifest["headers"]}


def compile_flags(compile_commands, unit, ignore_dirs):
    """(compiler, flags, include directories) of the build's compile command for `unit`: the real flags, so the preprocessing done here sees
    the same conditionals and include paths the compiler will."""
    import shlex
    with open(compile_commands) as handle:
        entries = json.load(handle)
    unit = os.path.abspath(unit)
    for entry in entries:
        if os.path.abspath(entry["file"]) != unit:
            continue
        tokens = shlex.split(entry["command"])
        flags, dirs, index = [], [], 1
        while index < len(tokens):
            token = tokens[index]
            directory, spelled = None, None
            if token in ("-I", "-isystem", "-iquote") and index + 1 < len(tokens):
                directory, spelled = tokens[index + 1], [token, tokens[index + 1]]
                index += 1
            elif token.startswith("-I") and len(token) > 2:
                directory, spelled = token[2:], [token]
            if directory is not None:
                if not any(os.path.abspath(directory).startswith(os.path.abspath(d)) for d in ignore_dirs):
                    flags += spelled
                    dirs.append(directory)
            elif token.startswith(("-D", "-std=", "-nostdinc", "-U", "-f", "-m")) and not token.startswith("-fmodule"):
                flags.append(token)
            index += 1
        return tokens[0], flags, dirs
    raise SystemExit(f"modstitch: {unit} has no entry in {compile_commands}; configure the build first")


def include_name(path, include_dirs):
    """How an #include would spell `path`: relative to the longest include directory containing it."""
    best = None
    for directory in list(include_dirs) + ["/usr/include", "/usr/local/include"]:
        directory = os.path.normpath(directory)
        if path.startswith(directory + os.sep) and (best is None or len(directory) > len(best)):
            best = directory
    return os.path.relpath(path, best).replace(os.sep, "/") if best else None


def run_preprocessor(cxx, cxx_args, include_dirs, source_text, flags):
    import subprocess, tempfile
    with tempfile.TemporaryDirectory() as tmp:
        probe = os.path.join(tmp, "probe.cpp")
        with open(probe, "w") as handle:
            handle.write(source_text)
        command = [cxx, *flags, "-x", "c++", *cxx_args, probe]
        result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise SystemExit(f"modstitch: could not preprocess the package headers ({' '.join(command[:3])} ...)")
    return result


def discover_direct_includes(headers, package_root, include_dirs, cxx, cxx_args):
    """The third-party / system headers the package's headers include directly (conditionals honored: what the build really reads),
    in the order they are first seen."""
    text = "".join(f"#include <{name}>\n" for name in headers)
    result = run_preprocessor(cxx, cxx_args, include_dirs, text, ["-E", "-H", "-o", os.devnull])
    package_root = os.path.normpath(package_root)
    stack, found = [], []
    for line in result.stderr.splitlines():
        depth = len(line) - len(line.lstrip("."))
        if depth == 0 or not line[depth:].startswith(" "):
            continue
        path = os.path.normpath(line[depth + 1:].strip())
        del stack[depth - 1:]
        stack.append(path)
        if depth >= 2 and stack[depth - 2].startswith(package_root + os.sep) and not path.startswith(package_root + os.sep):
            if "/c++/v1/" in path:
                continue  # the standard library
            if "/lib/clang/" in path:
                # the compiler's own headers (<immintrin.h>): textual, in the global fragment, like any C system header
                name = path.split("/include/", 1)[1] if "/include/" in path else os.path.basename(path)
                if name.endswith("intrin.h") and name not in found:
                    found.append(name)
                continue
            name = include_name(path, include_dirs)
            if name and name not in found:
                found.append(name)
    return found


def discover_closure(roots, include_dirs, cxx, cxx_args, prefixes):
    """Every header under a third-party prefix the preprocessor reaches from `roots` with the real flags (conditionals honored)."""
    if not roots:
        return []
    result = run_preprocessor(cxx, cxx_args, include_dirs, "".join(f"#include <{name}>\n" for name in roots), ["-M"])
    found = []
    for path in result.stdout.replace("\\\n", " ").split()[2:]:
        path = os.path.normpath(path)
        name = include_name(path, include_dirs)
        if name and name.startswith(prefixes) and name not in found:
            found.append(name)
    return found


def load_closure(paths):
    """The dependency manifests (and everything they depend on), nearest first."""
    found, queue = {}, list(paths)
    while queue:
        path = queue.pop(0)
        with open(path) as handle:
            manifest = json.load(handle)
        if manifest["package"] in found:
            continue
        found[manifest["package"]] = manifest
        queue += manifest.get("dep_manifests", [])
    return list(found.values())


def command_wrapper(args):
    if args.exclude_file:
        with open(args.exclude_file) as handle:
            args.exclude_dir += [line.strip() for line in handle if line.strip()]
    headers = package_headers(args.src_dir, args.package, set(args.exclude_dir))
    shadow_dirs = [args.shadow_dir, args.shadow_ext_dir, args.shadow_own_dir]
    cxx, cxx_args, include_dirs = compile_flags(args.compile_commands, args.out, shadow_dirs)
    deps = load_closure(args.dep)
    provided = set()  # include names an import already supplies in this package's module units
    dep_stubs = {}
    known_headers = set(headers)
    for dep in deps:
        known_headers.update(dep["headers"])
    for dep in deps:
        dep_stubs.update(package_stubs(dep, known_headers))
        provided.update(h for h in dep["headers"] if h not in dep["macro_headers"])
        provided.update(dep["ext_closure"])
        known = set(dep["ext_closure"])
        dep_stubs.update({name: external_stub(name, include_dirs, known) for name in dep["ext_closure"]})
    implementation_macros = []  # single-header libraries (FOO_IMPLEMENTATION): the module's own object carries the implementation
    for header in headers:
        with open(os.path.join(args.src_dir, header), errors="replace") as handle:
            for macro in IMPLEMENTATION_GUARD.findall(handle.read()):
                if macro not in implementation_macros:
                    implementation_macros.append(macro)
    macro_headers = []
    for header in headers:
        _, defines = scan_header(os.path.join(args.src_dir, header), args.package)
        if defines:
            macro_headers.append(header)
    # What the headers really include (the preprocessor decides which conditional includes are live), not what a text scan finds.
    externals = discover_direct_includes(headers, os.path.join(args.src_dir, args.package), include_dirs, cxx, cxx_args)
    externals = [n for n in externals if not n.startswith(args.package + "/")]
    # The standard library's headers come back by name (libc++ <string>, ...) so the std module and the stubs can cover them.
    for header in headers:
        for line in read_lines(os.path.join(args.src_dir, header))[0]:
            include = INCLUDE.match(line)
            if include and include.group(1) == "<" and is_std_module_header(include.group(2)) and include.group(2) not in externals:
                externals.append(include.group(2))
    ext_prefixes = tuple(args.ext_prefix)
    # The third-party headers the package uses anywhere (its sources too: a file that includes one the module lacks would parse it a second time
    # next to the module's copy).
    ext_roots = [n for n in externals if n.startswith(ext_prefixes)]
    for base, dirs, files in os.walk(os.path.join(args.src_dir, args.package)):
        dirs[:] = sorted(d for d in dirs if d not in set(args.exclude_dir))
        for name in sorted(files):
            if name.endswith((".cpp", ".cc", ".cxx")):
                lines, _ = read_lines(os.path.join(base, name))
                for line in lines:
                    include = INCLUDE.match(line)
                    if include and include.group(1) == "<" and include.group(2).startswith(ext_prefixes) and include.group(2) not in ext_roots:
                        ext_roots.append(include.group(2))
    ext_headers = [n for n in ext_roots if n not in provided]
    ext_closure = discover_closure(ext_headers, include_dirs, cxx, cxx_args, ext_prefixes)
    ext_known = set(ext_closure)
    # What the module cannot carry (macros) or does not know (system and graphics SDK headers) stays textual: it is included in the
    # global fragment here, and re-included by every file that imports the package.
    textual = [n for n in externals if not is_std_module_header(n) and not n.startswith(ext_prefixes) and n not in provided]
    for dep in deps:
        textual += [n for n in dep["textual_externals"] if n not in textual]
    umbrella = f"{args.package}/{args.package}.hpp"
    ordered = ([umbrella] if umbrella in headers else []) + [h for h in headers if h != umbrella]
    module_name = f"Sturdy.{args.package}"
    ext_module = f"Sturdy.Ext.{args.package}"  # always generated (empty when the package has no third-party headers to carry)
    dep_modules = [d["module"] for d in deps]
    dep_ext_modules = [d["ext_module"] for d in deps]
    # The global fragment runs before the module can import std, so the standard headers are still the real ones there (the std stubs forward
    # to them until STURDY_MODULE_STD_IMPORTED is defined, which the module does right after importing std).
    global_fragment = ["module;"] + [f"#include <{name}>" for name in C_PRELUDE + [n for n in textual if n not in C_PRELUDE]]
    out = ["// Generated by tools/modstitch.py from the package's third-party includes. Do not edit."] + global_fragment
    out += [f"export module {ext_module};", "export import std.compat;", f"#define {STD_IMPORTED}", 'export extern "C++" {']
    out += [f"#include <{header}>" for header in ext_headers] + ["}", ""]
    write_file(args.ext_out, "\n".join(out))
    out = ["// Generated by tools/modstitch.py from the package's headers. Do not edit."] + global_fragment
    out += [f"export module {module_name};", "export import std.compat;", f"#define {STD_IMPORTED}"]
    out += [f"export import {name};" for name in [ext_module] + dep_modules + dep_ext_modules]
    out += [f"#define {macro}" for macro in implementation_macros]
    out += ['export extern "C++" {'] + [f"#include <{header}>" for header in ordered] + ["}", ""]
    write_file(args.out, "\n".join(out))
    manifest = {"package": args.package, "module": module_name, "ext_module": ext_module, "headers": headers, "macro_headers": macro_headers,
                "externals": externals, "textual_externals": textual, "ext_headers": ext_headers, "ext_closure": ext_closure, "src_dir": os.path.abspath(args.src_dir),
                "dep_manifests": [os.path.abspath(p) for p in args.dep]}
    write_file(args.manifest_out, json.dumps(manifest, indent=1))
    # Stubs. `shadow` is for every unit that imports the std module and the dependencies' modules; `shadow_ext` additionally for the units that
    # import this package's own third-party module (the package interface and its sources, but not that module itself).
    write_stubs(args.shadow_dir, {**{name: std_stub(name) for name in std_header_names(args.std_modules_json)}, **dep_stubs})
    write_stubs(args.shadow_ext_dir, {name: external_stub(name, include_dirs, ext_known) for name in ext_closure})
    write_stubs(args.shadow_own_dir, package_stubs(manifest, known_headers))
    return 0


def command_stitch(args):
    manifests = load_closure(args.manifest)
    roots = [(m["src_dir"], set(m["headers"])) for m in manifests]
    lines, eol = read_lines(args.input)
    pre, code, post, code_start = split_sections(lines)
    source_dir = os.path.dirname(os.path.abspath(args.input))
    rewritten = []
    for line in pre:
        include = INCLUDE.match(line)
        if include is None:
            rewritten.append(line)
            continue
        kind, target = include.groups()
        if kind == '"':
            resolved = os.path.normpath(os.path.join(source_dir, target)).replace(os.sep, "/")
            # A quoted include of an engine header is the same include as the angle form, which the stub directories then replace.
            relative = next((resolved[len(root) + 1:] for root, headers in roots
                             if resolved.startswith(root.replace(os.sep, "/") + "/") and resolved[len(root) + 1:] in headers), None)
            if relative:
                rewritten.append(f"#include <{relative}>{eol}")
            elif os.path.exists(resolved):
                rewritten.append(f'#include "{resolved}"{eol}')  # next to the original, which is not where the stitched copy lives
            else:
                rewritten.append(line)  # found through the include path, like any other
        else:
            rewritten.append(line)  # standard, third-party and engine headers alike: a stub directory replaces whatever a module provides
    # Every package module the file can reach is imported up front: a header that is still included textually (a macro header, a file-local
    # header) may name anything its own includes used to provide, and those includes are stubs now.
    imports = ["import std.compat;", f"#define {STD_IMPORTED}"] + [f"import {m['module']};" for m in manifests]
    # The macros of the third-party headers the packages' own headers include: a file used to get them by including a package header, which is
    # now a stub. The includes below resolve to those headers' macro views.
    for manifest in manifests:
        imports += [f"#include <{name}>" for name in manifest["ext_headers"] if f"#include <{name}>" not in imports]
    own_includes = {m.group(2) for m in map(INCLUDE.match, pre) if m and m.group(1) == "<"}
    textual = [f"#include <{name}>" for name in C_PRELUDE]
    for manifest in manifests:
        # (a header the file includes itself is not included ahead of it: single-header libraries compile their body on every inclusion)
        textual += [f"#include <{name}>" for name in manifest["textual_externals"]
                    if f"#include <{name}>" not in textual and name not in own_includes]
    original = os.path.abspath(args.input).replace("\\", "/")
    # The file's own object-like #defines come first: "#define FOO_IMPLEMENTATION / #include <foo.h>" must still reach foo.h before the
    # textual includes above would have read it. (Defined twice with the same text, which is allowed.)
    hoisted, depth = [], 0
    for line in pre:
        if IF_OPEN.match(line):
            depth += 1
        elif IF_CLOSE.match(line):
            depth -= 1
        elif depth == 0 and re.match(r"^\s*#\s*define\s+[A-Za-z_]\w*(\s+[^\\]*)?$", line.rstrip("\r\n")):
            hoisted.append(line.rstrip("\r\n"))
    out = [f"// Generated by tools/modstitch.py from {original}. Do not edit.{eol}"]
    out += [f"{line}{eol}" for line in hoisted]
    out += [f"{line}{eol}" for line in textual + imports]
    out += rewritten
    out.append(f'#line {code_start + 1} "{original}"{eol}')
    out += code
    if post:
        out.append(f'{eol}#line {len(lines) - len(post) + 1} "{original}"{eol}')
        out += post
    write_file(args.output, "".join(out))
    return 0


def command_migrate(args):
    changed = 0
    for path in args.files:
        lines, eol = read_lines(path)
        if marker_index(lines, MARK_CODE) is not None:
            continue
        pre, code, post, _ = split_sections(lines)
        text = f"{MARK_PRE}{eol}" + "".join(pre) + f"{MARK_CODE}{eol}" + "".join(code)
        with open(path, "w", newline="") as handle:
            handle.write(text)
        changed += 1
    print(f"modstitch: marked {changed} of {len(args.files)} file(s)")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    wrapper = sub.add_parser("wrapper")
    wrapper.add_argument("--package", required=True)
    wrapper.add_argument("--src-dir", required=True, help="the package's include root, e.g. Foundation/src")
    wrapper.add_argument("--exclude-dir", action="append", default=[], help="directory names under the package to leave out (inactive platforms)")
    wrapper.add_argument("--exclude-file", help="a file with one such directory name per line")
    wrapper.add_argument("--out", required=True)
    wrapper.add_argument("--manifest-out", required=True)
    wrapper.add_argument("--ext-out", required=True, help="where the package's third-party module goes")
    wrapper.add_argument("--dep", action="append", default=[], help="manifest of a module package this one depends on")
    wrapper.add_argument("--ext-prefix", action="append", default=[], help="include prefix of a third-party library to carry in a module, e.g. fmt/")
    wrapper.add_argument("--compile-commands", required=True,
                         help="compile_commands.json; the interface unit's own entry supplies the flags used to preprocess the package's headers")
    wrapper.add_argument("--shadow-dir", required=True, help="stub headers for everything the std/dependency modules provide")
    wrapper.add_argument("--shadow-ext-dir", required=True, help="stub headers for this package's third-party module")
    wrapper.add_argument("--shadow-own-dir", required=True, help="stub headers for this package's own headers (its sources only)")
    wrapper.add_argument("--std-modules-json", required=True, help="libc++.modules.json of the standard library in use")
    wrapper.set_defaults(run=command_wrapper)
    stitch = sub.add_parser("stitch")
    stitch.add_argument("--input", required=True)
    stitch.add_argument("--output", required=True)
    stitch.add_argument("--manifest", action="append", default=[])
    stitch.set_defaults(run=command_stitch)
    migrate = sub.add_parser("migrate")
    migrate.add_argument("files", nargs="+")
    migrate.set_defaults(run=command_migrate)
    args = parser.parse_args()
    return args.run(args)


if __name__ == "__main__":
    sys.exit(main())
