#!/usr/bin/env python3
"""Execute production OTA handlers/workers with bounded host I/O, ASan/UBSan.

No serial, network, device Flash or photos are accessed. IDF's image verifier
and Flash APIs are substituted with fault-injection stubs; cross-build and
on-device OTA must additionally verify the real bootloader/hash integration.
"""
from pathlib import Path
import os
import platform
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
cjson = root / "managed_components/espressif__cjson/cJSON"
if not (cjson / "cJSON.c").is_file():
    raise SystemExit("Resolve ESP-IDF dependencies first (cJSON is required)")
with tempfile.TemporaryDirectory(prefix="focus-ota-test-") as temporary:
    binary = Path(temporary) / "ota-test"
    subprocess.run(["clang", "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", "-Wno-unused-variable", "-Wno-deprecated-declarations", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(cjson), str(root / "tools/test_ota.c"),
                    str(cjson / "cJSON.c"), "-lm", "-o", str(binary)], check=True)
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=" + ("0" if platform.system() == "Darwin" else "1"))
    subprocess.run([str(binary)], check=True, env=env)
