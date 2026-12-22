"""test_source.py <test file> <copy>: a copy of a test with Linux paths in its texts (cmake/linux_tests.cmake).

"C:\\Folder\\a.txt" becomes "/C/Folder/a.txt". These parts stay as they are:
  - a file with "test-text: as it is" in its first 20 lines,
  - the lines between "test-text: off" and "test-text: on",
  - a line with a regular expression ("regex", "re:"), and a text with a terminal sequence.
"""
import os
import re
import sys

LITERAL = re.compile(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'", re.S)


def literal(s):
    if "\\\\" not in s or r"\x1b" in s:
        return s
    quote = re.search(r'(?<!\\)(?:\\\\)*\\"', s[1:-1])     # \" in the text, and not a \\ at its end
    if (quote and "\\\\\\\\" in s) or re.search(r'[\w: ]\\{4}\w', s):      # JSON or YAML in C: four backslashes are one
        s = s.replace("\\\\\\\\", "/")
    elif quote:                                     # JSON escapes (\\n, \\u, \\") stay
        s = re.sub(r'\\(?:\\(?!\\"|n|t|u[0-9a-fA-F]{4})|.)', lambda m: "/" if m.group(0) == "\\\\" and
                   not re.match(r'\\"|n|t|u[0-9a-fA-F]{4}', s[m.end():]) else m.group(0), s)
    else:
        s = re.sub(r'\\\\(?!u[0-9a-fA-F]{4})', "/", s)
    return re.sub(r"(?:(?<=\\[nt])|(?<![A-Za-z0-9/]))([A-Za-z]):/(?!/)", r"/\1/", s)


def convert(text):
    if "test-text: as it is" in "\n".join(text.split("\n")[:20]):
        return text
    keep, off = {}, False
    for i, l in enumerate(text.split("\n")):
        off = (off or "test-text: off" in l) and "test-text: on" not in l
        if off or re.search(r"regex|\bre:", l, re.I):
            keep[i] = l
    out = LITERAL.sub(lambda m: m.group(0) if m.group(0)[0] == "/" else literal(m.group(0)), text).split("\n")
    for i, l in keep.items():
        out[i] = l
    pair = lambda m: "\\U%08X" % (0x10000 + ((int(m.group(1), 16) - 0xD800) << 10) + int(m.group(2), 16) - 0xDC00)
    return re.sub(r"\\x([Dd][89ABab][0-9A-Fa-f]{2})\\x([Dd][C-Fc-f][0-9A-Fa-f]{2})", pair, "\n".join(out))


src, dst = sys.argv[1:3]
text = '#line 1 "%s"\n%s' % (src, convert(open(src, encoding="utf-8").read()))
os.makedirs(os.path.dirname(dst), exist_ok=True)
if not os.path.exists(dst) or open(dst, encoding="utf-8").read() != text:
    open(dst, "w", encoding="utf-8").write(text)
