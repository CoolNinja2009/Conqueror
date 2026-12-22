"""test_source.py <test file> <copy>: a copy of a test with "/" for the backslash in paths (cmake/linux_tests.cmake)."""
import os
import re
import sys

src, dst = sys.argv[1:3]
text = open(src, encoding="utf-8").read()
if "test-text: as it is" not in "\n".join(text.split("\n")[:20]):
    # In a string or a character \\ is one backslash. In a JSON text, which has \", \\\\ is one, and \\n is a new line that stays.
    def literal(m):
        return m.group(0).replace("\\\\" * (2 if '\\"' in m.group(0) else 1), "/")
    text = re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'",
                  lambda m: m.group(0) if m.group(0)[0] == "/" else literal(m), text, flags=re.S)
text = '#line 1 "%s"\n%s' % (src, text)
os.makedirs(os.path.dirname(dst), exist_ok=True)
if not os.path.exists(dst) or open(dst, encoding="utf-8").read() != text:
    open(dst, "w", encoding="utf-8").write(text)
