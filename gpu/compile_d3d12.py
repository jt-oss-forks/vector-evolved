"""Compiles gpu/shaders/ into gpu/shaders_d3d12.h, on Windows: python gpu/compile_d3d12.py [path of fxc.exe]
With --check, on any system, it only looks whether that file was made from the shaders as they are now."""
import hashlib
import re
import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).parent
sources = hashlib.sha256()
for file in [Path(__file__), *sorted((here / "shaders").iterdir(), key=lambda f: f.name)]:
    sources.update(file.name.encode() + file.read_bytes().replace(b"\r\n", b"\n"))
mark = f"// Sources: {sources.hexdigest()}"
if sys.argv[1:] == ["--check"]:
    fresh = mark in (here / "shaders_d3d12.h").read_text(encoding="utf-8").splitlines()
    sys.exit(0 if fresh else "gpu/shaders_d3d12.h is old: run gpu/compile_d3d12.py on Windows")

kits = Path("C:/Program Files (x86)/Windows Kits/10/bin")
compiler = sys.argv[1] if len(sys.argv) > 1 else str(max(kits.glob("10.*/x64/fxc.exe")))
# The vertex shaders with their number of attributes.
VERTEX = {"PASS": 2, "SPRITE": 3, "BENT_SPRITE": 3, "LINE": 2, "BENT_LINE": 2, "GRID": 2, "GLOW": 2, "BACKDROP": 2, "POINT": 2}
PIXEL = ["DARKEN", "COPY", "TINT", "TINT_SQUARED", "LINE", "LINE_FADING", "LINE_BRIGHT", "POINT", "GLOW", "BACKDROP",
         "SHRINK", "BLUR_X", "BLUR_Y", "MIX_2", "MIX_5", "MIX_6"]


def translate(file):
    text = (here / "shaders" / file).read_text(encoding="utf-8")
    for pattern, new in [
        (r"^#(version|extension|include|define IN).*$", ""),
        (r"^layout\(location = \d\) (in|out) vec4 v[01];$", ""),
        (r"^layout\(location = 0\) out vec4 o;$", "static vec4 o;"),
        (r"^layout\(constant_id = 0\) const bool kHdr = false;", "static const bool kHdr = HDR;"),
        (r"^layout\(binding = (\d)\) uniform sampler2D (\w+);", r"Texture2D \2 : register(t\1); SamplerState \2_s : register(s\1);"),
        (r"\btexture\((\w+),", r"\1.Sample(\1_s,"),
        (r"\btextureLod\((\w+),", r"\1.SampleLevel(\1_s,"),
        (r"\bvec([234])\(([^(),]+)\)", r"((float\1)(\2))"),  # one number for all
        (r"gl_Position = (.+) \* m;", r"gl_Position = mul(m, \1);"),
        (r"^void main\(\)", "void Shader()"),
    ]:
        text = re.sub(pattern, new, text, flags=re.M)
    left = re.search(r"\b(layout|sampler2D|uniform)\b.*", re.sub(r"//.*", "", text))
    if left:
        sys.exit(f"{file}: not translated: {left.group(0)}")
    return (here / "shaders" / "direct3d12.hlsl").read_text(encoding="utf-8") + text


def vertex(attributes):
    inputs = "".join(f"float4 a{i} : A{i}, " for i in range(attributes))
    sets = " ".join(f"Set{i}(a{i});" for i in range(attributes))
    # Direct3D's clip space has y up.
    return (f"\nBetween main({inputs}uint id : SV_VertexID) {{ {sets} gl_VertexIndex = id; Shader(); "
            "Between b; b.position = gl_Position * float4(1, -1, 1, 1); b.v0 = v0; b.v1 = v1; return b; }\n")


PIXEL_MAIN = "\nfloat4 main(Between b) : SV_Target { v0 = b.v0; v1 = b.v1; Shader(); return o; }\n"
VERTEX_HEAD = ("#define IN(n, type, name) static type name; void Set##n(float4 v) { name = (type)v; }\n"
               "static float4 gl_Position; static uint gl_VertexIndex;\n")

shaders = [("vertex_" + m.lower(), "vs_5_1", [m], VERTEX_HEAD + translate("vertex.glsl") + vertex(n)) for m, n in VERTEX.items()]
shaders += [("pixel_" + m.lower(), "ps_5_1", [m], translate("pixel.glsl") + PIXEL_MAIN) for m in PIXEL]
shaders += [(name, "ps_5_1", [f"HDR={hdr}"], translate("composite.glsl") + PIXEL_MAIN) for name, hdr in [("composite", "false"), ("composite_hdr", "true")]]
shaders += [("resolve", "cs_5_1", [], (here / "shaders" / "resolve.hlsl").read_text(encoding="utf-8"))]
out = ["// Made by gpu/compile_d3d12.py from gpu/shaders/. Do not edit.", mark, "#pragma once", "#include <cstdint>", "",
       "namespace gw2::shaders_d3d12 {"]
with tempfile.TemporaryDirectory() as folder:
    for name, profile, macros, text in shaders:
        source, result = Path(folder) / f"{name}.hlsl", Path(folder) / "out.cso"
        source.write_text(text, encoding="utf-8")
        run = subprocess.run([compiler, "/nologo", "/T", profile, "/E", "main", "/O3", "/Qstrip_debug", "/Qstrip_reflect", "/Fo", str(result)]
                             + [f"/D{m}" if "=" in m else f"/D{m}=1" for m in macros] + [str(source)], capture_output=True, text=True)
        if run.returncode:
            sys.exit(f"{name}:\n{run.stdout}{run.stderr}")
        warnings = [l for l in run.stderr.splitlines() if "warning" in l]
        if warnings:
            print(name, *warnings, sep="\n  ")
        data = result.read_bytes()
        words = [f"0x{int.from_bytes(data[i:i + 4], 'little'):08x}" for i in range(0, len(data), 4)]
        out.append(f"inline constexpr uint32_t {name}[] = {{")
        out += ["    " + ", ".join(words[i:i + 10]) + "," for i in range(0, len(words), 10)]
        out.append("};")
out += ["}  // namespace gw2::shaders_d3d12", ""]
(here / "shaders_d3d12.h").write_text("\n".join(out), encoding="utf-8", newline="\n")
print("shaders_d3d12.h:", len(shaders), "shaders")
