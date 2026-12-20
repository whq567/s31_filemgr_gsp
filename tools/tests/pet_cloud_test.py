from pathlib import Path
import subprocess
import tempfile
import sys

root = Path(__file__).resolve().parents[2]
cj = root / "managed_components/espressif__cjson/cJSON"
with tempfile.TemporaryDirectory(dir=root / "build") as temp:
    work = Path(temp)
    (work / "mbedtls").mkdir()
    for header in ["esp_http_client", "esp_timer", "esp_heap_caps", "esp_crt_bundle", "esp_log", "mbedtls/ssl"]:
        (work / (header + ".h")).touch()
    exe = work / "mock.exe"
    subprocess.run([sys.argv[1] if len(sys.argv)>1 else "gcc", "-std=c11",
                    "-I", work, "-I", root/"main", "-I", cj, Path(__file__).with_suffix(".c"),
                    root/"main/pet_stream.c", cj/"cJSON.c", "-o", exe], check=True)
    subprocess.run([exe], cwd=work, check=True)
