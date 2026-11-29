from pathlib import Path
import re

source = Path("pico_w/wifi/access_point/picow_access_point.c")
if not source.is_file():
    raise FileNotFoundError(f"Expected upstream Pico example at {source}")

text = source.read_text(encoding="utf-8")
text, ssid_count = re.subn(
    r'(const char\s*\*\s*ap_name\s*=\s*)"[^"]*"',
    r'\1"NovaKaiHEN"',
    text,
)
text, password_count = re.subn(
    r'(const char\s*\*\s*password\s*=\s*)"[^"]*"',
    r'\1"Nova2026"',
    text,
)

if ssid_count != 1 or password_count != 1:
    raise RuntimeError(
        "Upstream access-point source changed: expected one SSID and one password declaration; "
        f"found {ssid_count} and {password_count}. Inspect the source before building."
    )

source.write_text(text, encoding="utf-8")
