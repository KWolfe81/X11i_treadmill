"""Build tm_core for this PC and test it, including a replay of the real captures.

Needs: pip install ziglang   (used only as a C compiler)
"""
import pathlib, subprocess, sys

here = pathlib.Path(__file__).resolve().parent
root = here.parents[1]
sys.path.insert(0, str(root))
from analyze import load

# capture, source label, wire, frames expected (cross-checked with analyze.py)
CAPTURES = [
    ("20261221-212156-wireA", "wireA", "w", 2398),
    ("20261222-080049-white-key", "white-key", "w", 392),
    ("20261221-213141-green", "green", "g", 1625),
    ("20261222-075947-green-key", "green-key", "g", 366),
    ("20261222-103022-start-button", "white", "w", 2995),
    ("20261222-103022-start-button", "green", "g", 2994),
]
out = here / "out"
out.mkdir(exist_ok=True)
exe = out / "test_core.exe"
subprocess.run([sys.executable, "-m", "ziglang", "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
                "-fsanitize=undefined", "-o", exe, here / "test_core.c", here.parent / "main" / "tm_core.c"], check=True)
args = []
for name, src, wire, frames in CAPTURES:
    chunks, _ = load(root / "captures" / f"{name}.jsonl")
    raw = out / f"{name}-{src}.bin"
    raw.write_bytes(b"".join(d for _, d in chunks[src]))
    args += [str(raw.relative_to(here)), wire, str(frames)]
sys.exit(subprocess.run([exe, *args], cwd=here).returncode)
