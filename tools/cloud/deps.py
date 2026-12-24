"""Downloads the pinned archives of the Linux build into a folder. The name of each file is its hash (tools/cloud/deps.cmake).

    python tools/cloud/deps.py <folder> [path of Bare]

The branch cloud-deps has these files. Run this script after a change of a URL or a hash, and commit the new files there.
"""
import hashlib, pathlib, re, sys, urllib.request
from concurrent.futures import ThreadPoolExecutor

root = pathlib.Path(__file__).resolve().parents[2]
out = pathlib.Path(sys.argv[1])
bare = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else root.parent / "Bare"
WINDOWS_ONLY = re.compile(r"win-x64|windows|win64")


def pins():
    for f in [root / "CMakeLists.txt", bare / "CMakeLists.txt", *sorted((root / "cmake").glob("*.cmake"))]:
        text = f.read_text(encoding="utf-8")
        for url, kind, value in re.findall(r"URL\s+(https://\S+)\s+URL_HASH\s+(SHA\w+)=([^\s)]+)", text):
            if "${pdf_name}" in url:        # cmake/linux_tools.cmake: PDFium has one archive for each system
                url = url.replace("${pdf_name}", "linux-x64")
                value = re.search(r"set\(pdf_name linux-x64\)\s+set\(pdf_hash (\w+)\)", text)[1]
            yield url, kind, value
        for url, value in re.findall(r"\|(https://[^|]+)\|([0-9a-f]{64})\"", text):     # the table of cmake/editor.cmake
            yield url, "SHA256", value


def fetch(pin):
    url, kind, value = pin
    target = out / value.lower()
    if target.exists():
        return f"have  {url}"
    data = urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "deps"}), timeout=120).read()
    found = hashlib.new(kind.lower(), data).hexdigest()
    if found != value.lower():
        raise SystemExit(f"{url} has the wrong {kind}: {found}")
    target.write_bytes(data)
    return f"{len(data) / 1e6:5.1f} MB  {url}"


out.mkdir(parents=True, exist_ok=True)
wanted = sorted({p for p in pins() if not WINDOWS_ONLY.search(p[0])})
with ThreadPoolExecutor(6) as pool:
    for line in pool.map(fetch, wanted):
        print(line)
for f in out.iterdir():
    if f.is_file() and re.fullmatch(r"[0-9a-f]{64}", f.name) and f.name not in {p[2].lower() for p in wanted}:
        print("not used now:", f.name)
