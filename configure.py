from pathlib import Path
import re
p=Path("examples/pico_w/wifi/access_point/picow_access_point.c")
s=p.read_text()
s,n=re.subn(r'(const char\s*\*\s*ap_name\s*=\s*)"[^"]*"',r'\1"NovaKaiHEN"',s)
s,m=re.subn(r'(const char\s*\*\s*password\s*=\s*)"[^"]*"',r'\1"Nova2026"',s)
if not n or not m:
    raise RuntimeError("Upstream AP configuration changed; inspect source")
p.write_text(s)
