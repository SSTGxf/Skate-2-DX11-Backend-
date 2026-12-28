#!/usr/bin/env python3
"""Compiles the HLSL shaders of the Direct3D 11 backend, including those of the presenter and the
FSR reference for the tests.

Usage: compile.py [name...]   (all of them by default)

FXC is the command to run fxc with, or anything taking the same options. It must use
Microsoft's d3dcompiler_47.dll, others don't generate the same code. By default, the newest one
of the Windows SDK.
"""
import glob
import os
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), *[".."] * 4))
GRAPHICS = "src/graphics/shaders/d3d11"
UI = "src/ui/shaders/d3d11"
FSR_SAMPLE = "thirdparty/FidelityFX-FSR/sample"


def resolve_direct():
    for scaled in (0, 1):
        for source in ("8_8_8_8", "2_10_10_10", "UINT2", "UINT1", "D24S8"):
            for multisampled in (0, 1):
                for fast in (0, 1):
                    if source == "D24S8" and not fast:
                        continue
                    defines = ["SHADING_LANGUAGE_HLSL_XE=1", f"SOURCE_{source}=1",
                               f"SOURCE_MS={multisampled}", f"FAST={fast}"]
                    if scaled:
                        defines.append("XE_RESOLVE_RESOLUTION_SCALED=1")
                    name = "resolve_direct_{}_{}_{}{}_cs".format(
                        "fast" if fast else "full", source.lower(),
                        "ms" if multisampled else "1x", "_scaled" if scaled else "")
                    yield name, "cs_5_0", "main", "resolve_direct.cs.hlsl", defines


def fsr():
    for name in ("fullscreen_vs", "easu_ps", "rcas_ps", "copy_ps"):
        yield "fsr_" + name, name[-2:] + "_5_0", name, "fsr.hlsl", []
    for size in (8, 16):
        yield f"fsr_easu_{size}x{size}_cs", "cs_5_0", "easu_cs", "fsr.hlsl", [f"GROUP_SIZE={size}"]


def fsr_reference():
    for stage in ("easu", "rcas"):
        yield (f"fsr_reference_{stage}_cs", "cs_5_0", "mainCS", "FSR_Pass.hlsl",
               ["SAMPLE_SLOW_FALLBACK=1", f"SAMPLE_{stage.upper()}=1", "WIDTH=64", "HEIGHT=1",
                "DEPTH=1"])


# Directory of the sources, header to generate.
SHADERS = {
    resolve_direct: (GRAPHICS, "src/graphics/shaders/bytecode/d3d11_5_0/resolve_direct_cs.h"),
    fsr: (UI, "src/ui/shaders/bytecode/d3d11_5_0/fsr.h"),
    fsr_reference: (FSR_SAMPLE, "tests/gpu/fsr_reference_cs.h"),
}


def main():
    fxc = shlex.split(os.environ.get("FXC", ""))
    if not fxc:
        found = glob.glob(r"C:\Program Files (x86)\Windows Kits\10\bin\10.*\x64\fxc.exe")
        if not found:
            sys.exit("fxc not found, set FXC")
        fxc = [max(found, key=lambda p: [int(n) for n in re.findall(r"\d+", p)])]
    for shaders, (directory, output) in SHADERS.items():
        if sys.argv[1:] and shaders.__name__ not in sys.argv[1:]:
            continue
        text = (f"// Generated from {directory} with {GRAPHICS}/compile.py, using Microsoft's\n"
                "// d3dcompiler_47.\n")
        for variable, profile, entry, source, defines in shaders():
            with tempfile.TemporaryDirectory() as temporary:
                header = os.path.join(temporary, "out.h")
                command = fxc + ["/nologo", "/T", profile, "/E", entry, "/O3", "/Qstrip_reflect",
                                 "/I", os.path.join(ROOT, "thirdparty/FidelityFX-FSR/ffx-fsr")]
                for define in defines:
                    command += ["/D", define]
                command += ["/Vn", variable, "/Fh", header, source]
                result = subprocess.run(command, cwd=os.path.join(ROOT, directory), capture_output=True, text=True)
                if result.returncode:
                    sys.exit(f"{variable}: {result.stdout}{result.stderr}")
                with open(header) as file:
                    compiled = file.read()
            assembly = compiled[compiled.index(profile):compiled.index("#endif")]
            instructions = sum(not line.lstrip().startswith("dcl_") for line in assembly.splitlines()[1:]
                               if line.strip())
            code = compiled[compiled.index("const BYTE"):].replace("\r", "")
            values = re.findall(r"\d+", code[code.index("{"):])
            lines = [", ".join(values[i:i + 24]) for i in range(0, len(values), 24)]
            text += "\n// {} instructions\nconst BYTE {}[] = {{\n    {}}};\n".format(
                instructions, variable, ",\n    ".join(lines))
            print(variable, instructions, len(values), "bytes")
        with open(os.path.join(ROOT, output), "w", newline="\n") as file:
            file.write(text)


if __name__ == "__main__":
    main()
