import gzip
import hashlib
import io
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent
HTML_PATH = ROOT / "web_ui.html"
OUT_PATH = ROOT.parent / "web_ui.h"


def minify_html(src: str) -> str:
    # Collapse leading whitespace and empty lines while keeping JS/CSS intact
    lines = [line.strip() for line in src.splitlines() if line.strip()]
    out = "\n".join(lines)
    # Remove HTML comments
    out = re.sub(r"<!--.*?-->", "", out, flags=re.DOTALL)
    return out


def main() -> None:
    raw = HTML_PATH.read_text(encoding="utf-8")
    minified = minify_html(raw).encode("utf-8")
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", compresslevel=9, mtime=0) as gz_file:
        gz_file.write(minified)
    gz = buf.getvalue()
    etag = hashlib.sha1(gz).hexdigest()[:12]

    rows = []
    for i in range(0, len(gz), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in gz[i : i + 16])
        rows.append(f"  {chunk}")

    header = (
        "#pragma once\n"
        "#include <Arduino.h>\n\n"
        f'// Generated from ui/web_ui.html (raw={len(raw)}B, min={len(minified)}B, gzip={len(gz)}B)\n'
        f'static const char UI_ETAG[] PROGMEM = "\\"{etag}\\"";\n'
        f"static const size_t INDEX_HTML_GZ_LEN = {len(gz)};\n"
        "static const uint8_t INDEX_HTML_GZ[] PROGMEM = {\n"
        + ",\n".join(rows)
        + "\n};\n"
    )
    OUT_PATH.write_text(header, encoding="utf-8")
    print(f"Generated {OUT_PATH.name}: raw={len(raw)}B -> min={len(minified)}B -> gzip={len(gz)}B (ETag={etag})")


if __name__ == "__main__":
    main()
