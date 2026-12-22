# list_text.ps1
#
# This script prints each C string literal that contains words for the user.
# A person reads the list to review the text of the app.
# See docs/plans/m20-production-text.md, section 5, Part A.
#
# The default input is src/ui_*.c, src/play/ui.c, src/clean.c, src/sizes.c
# and cmake/NSIS.template.in. The parameter -Path replaces this list.
# A relative path starts at the current folder or at the repository root.
#
# The output has one line for each entry: path:line<TAB>text
# The script joins literals that the compiler joins.
# It shows UTF-8 byte escapes (\xE2\x80\xA6) as real characters.
#
#   -Match <regex>  keeps only the entries whose text matches (no case).
#   -All            lists every string literal. The word filter is off.
#                   The script still skips comments and #include lines.
#   -Count          prints the number of entries for each file and the total.
#
# Examples:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/list_text.ps1 -Count
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/list_text.ps1 -Path src/ui_home.c -Match "good"

param(
    [string[]]$Path,
    [string]$Match,
    [switch]$Count,
    [switch]$All
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)

# A character loop in PowerShell is slow, so the scanner is in C#.
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;

public class TextEntry {
    public int Line;
    public string Text;
    public TextEntry(int line, string text) { Line = line; Text = text; }
}

public static class TextScanner {
    public static List<TextEntry> ScanC(string s) {
        List<TextEntry> list = new List<TextEntry>();
        StringBuilder cur = null;      // the open group of adjacent literals
        int curLine = 0, line = 1, i = 0, n = s.Length;
        bool lineStart = true;         // only white space so far on this line
        while (i < n) {
            char c = s[i];
            char d = i + 1 < n ? s[i + 1] : '\0';
            if (c == '\n') { line++; i++; lineStart = true; continue; }
            if (char.IsWhiteSpace(c)) { i++; continue; }
            if (c == '\\' && (d == '\n' || d == '\r')) { i++; continue; }
            if (c == '/' && d == '/') {
                while (i < n && s[i] != '\n') i++;
                continue;
            }
            if (c == '/' && d == '*') {
                i += 2;
                while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) {
                    if (s[i] == '\n') line++;
                    i++;
                }
                i += 2;
                continue;
            }
            if (c == '#' && lineStart) {
                int j = i + 1;
                while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
                if (string.CompareOrdinal(s, j, "include", 0, 7) == 0) {
                    Flush(list, ref cur, curLine);
                    while (i < n && s[i] != '\n') i++;
                    continue;
                }
            }
            lineStart = false;
            if (c == '"') {
                if (cur == null) { cur = new StringBuilder(); curLine = line; }
                int start = ++i;
                while (i < n && s[i] != '"' && s[i] != '\n') {
                    if (s[i] == '\\' && i + 1 < n) {
                        if (s[i + 1] == '\n') line++;
                        i++;
                    }
                    i++;
                }
                cur.Append(Decode(s.Substring(start, Math.Min(i, n) - start)));
                if (i < n && s[i] == '"') i++;
                continue;
            }
            // A prefix (L, u, U, u8) does not break a group of literals.
            if (c == 'L' || c == 'u' || c == 'U') {
                bool wordBefore = i > 0 && (char.IsLetterOrDigit(s[i - 1]) || s[i - 1] == '_');
                int j = i + 1;
                if (c == 'u' && d == '8') j++;
                if (!wordBefore && j < n && s[j] == '"') { i = j; continue; }
            }
            Flush(list, ref cur, curLine);
            if (c == '\'') {
                i++;
                while (i < n && s[i] != '\'' && s[i] != '\n') {
                    if (s[i] == '\\') i++;
                    i++;
                }
                if (i < n && s[i] == '\'') i++;
                continue;
            }
            i++;
        }
        Flush(list, ref cur, curLine);
        return list;
    }

    static void Flush(List<TextEntry> list, ref StringBuilder cur, int line) {
        if (cur == null) return;
        list.Add(new TextEntry(line, cur.ToString()));
        cur = null;
    }

    static int Hex(string s, int at, int len) {
        if (at + len > s.Length) return -1;
        int v;
        return int.TryParse(s.Substring(at, len), NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture, out v) ? v : -1;
    }

    // Decode \xNN (UTF-8 bytes), \uNNNN, \" and \'. Keep other escapes as written.
    static string Decode(string s) {
        if (s.IndexOf('\\') < 0) return s;
        StringBuilder o = new StringBuilder();
        List<byte> bytes = new List<byte>();
        int i = 0;
        while (i < s.Length) {
            if (s[i] == '\\' && i + 1 < s.Length) {
                char e = s[i + 1];
                if (e == 'x') {
                    int v = Hex(s, i + 2, 2);
                    if (v >= 0x20) { bytes.Add((byte)v); i += 4; continue; }
                }
                Utf8(o, bytes);
                if (e == 'u') {
                    int v = Hex(s, i + 2, 4);
                    if (v >= 0x20) { o.Append((char)v); i += 6; continue; }
                }
                if (e == '"' || e == '\'') o.Append(e);
                else if (e != '\r' && e != '\n') o.Append('\\').Append(e);
                i += 2;
                continue;
            }
            Utf8(o, bytes);
            o.Append(s[i++]);
        }
        Utf8(o, bytes);
        return o.ToString();
    }

    static void Utf8(StringBuilder o, List<byte> bytes) {
        if (bytes.Count == 0) return;
        o.Append(Encoding.UTF8.GetString(bytes.ToArray()));
        bytes.Clear();
    }

    // NSIS: the double-quoted text of the lines that show text to the user.
    public static List<TextEntry> ScanNsis(string s) {
        List<TextEntry> list = new List<TextEntry>();
        Regex key = new Regex(@"MUI_|LangString|MessageBox|DetailPrint|Caption|BrandingText");
        Regex quoted = new Regex("\"((?:\\$\\\\.|[^\"])*)\"");
        string[] lines = s.Split('\n');
        for (int i = 0; i < lines.Length; i++) {
            int first = i;
            string t = lines[i].Trim();
            if (t.StartsWith(";") || t.StartsWith("#")) continue;
            while (t.EndsWith(" \\") && i + 1 < lines.Length)
                t = t.Substring(0, t.Length - 1) + lines[++i].Trim();
            if (!key.IsMatch(t)) continue;
            foreach (Match m in quoted.Matches(t))
                list.Add(new TextEntry(first + 1, m.Groups[1].Value));
        }
        return list;
    }

    static readonly Regex Breaks = new Regex(@"(\$\\|\\)[ntr]");
    static readonly Regex Formats = new Regex(@"%[-+ #0]*[\d*]*(\.[\d*]+)?(hh|h|ll|l|z|I64)?[diouxXeEfgGcsSp]|\$\{\w+\}|\$\w+");
    static readonly Regex Letters = new Regex(@"\p{L}{2,}");
    static readonly Regex Capital = new Regex(@"(?<!\p{L})\p{Lu}\p{L}+");
    static readonly Regex Shortcut = new Regex(@"^(Ctrl|Alt|Shift|Win)\+\S+$");
    static readonly Regex Registry = new Regex(@"^(Software|SOFTWARE|SYSTEM|HKEY_\w+)\\");
    static readonly Regex Sql = new Regex(@"^(SELECT|INSERT|UPDATE|DELETE|CREATE|DROP|ALTER|PRAGMA) ");
    static readonly Regex OneWord = new Regex(@"^\(?\p{L}{2,}[).,:;?!\u2026]*$");
    static readonly char[] Spaces = new char[] { ' ', '\t', '\r', '\n' };

    public static bool HasWords(string text) {
        string t = Formats.Replace(Breaks.Replace(text, " "), " ").Trim();
        if (Registry.IsMatch(t) || Shortcut.IsMatch(t) || Sql.IsMatch(t)) return false;
        if (t.IndexOf('\uFFFD') >= 0) return false;       // binary data
        // A format, a space and one word, such as "%d items", is a label.
        if (Formats.IsMatch(text) && text.IndexOf(' ') >= 0 && OneWord.IsMatch(t)) return true;
        if (t.IndexOfAny(Spaces) < 0) {
            // One token: drop identifiers, paths and IDs. A final period or colon is permitted.
            string w = t.TrimEnd('.', ':', '?', '!');
            if (w.StartsWith("-")) return false;          // a program option
            if (w.IndexOfAny(new char[] { '_', '/', '\\', '.' }) >= 0) return false;
            return Capital.IsMatch(w);
        }
        int words = 0;
        foreach (string token in t.Split(Spaces, StringSplitOptions.RemoveEmptyEntries))
            if (Letters.IsMatch(token)) words++;
        return words >= 2 || Capital.IsMatch(t);
    }
}
'@

$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).ProviderPath.TrimEnd('\')

if ($Path) {
    # With -File, "a,b" arrives as one string.
    $patterns = @($Path | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
} else {
    $patterns = @('src/ui_*.c', 'src/play/ui.c', 'src/clean.c', 'src/sizes.c', 'cmake/NSIS.template.in')
}

$files = @{}
foreach ($pattern in $patterns) {
    $found = @(Get-ChildItem -Path $pattern -File -ErrorAction SilentlyContinue)
    if ($found.Count -eq 0 -and -not [IO.Path]::IsPathRooted($pattern)) {
        $found = @(Get-ChildItem -Path (Join-Path $root $pattern) -File -ErrorAction SilentlyContinue)
    }
    if ($found.Count -eq 0) { Write-Warning "No file matches: $pattern" }
    foreach ($file in $found) {
        $name = $file.FullName
        if ($name.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
            $name = $name.Substring($root.Length + 1)
        }
        $files[$name.Replace('\', '/')] = $file.FullName
    }
}

$names = [string[]]@($files.Keys)
[Array]::Sort($names, [StringComparer]::Ordinal)

$total = 0
$table = @()
foreach ($name in $names) {
    $source = [IO.File]::ReadAllText($files[$name], [Text.Encoding]::UTF8)
    if ($name -match '(\.ns[ih]|\.nsis|NSIS[^/]*\.in)$') {
        $entries = [TextScanner]::ScanNsis($source)
    } else {
        $entries = [TextScanner]::ScanC($source)
    }
    $kept = 0
    foreach ($entry in $entries) {
        if (-not $All -and -not [TextScanner]::HasWords($entry.Text)) { continue }
        if ($Match -and $entry.Text -notmatch $Match) { continue }
        $kept++
        if (-not $Count) { "{0}:{1}`t{2}" -f $name, $entry.Line, $entry.Text }
    }
    $total += $kept
    $table += "{0,6}  {1}" -f $kept, $name
}

if ($Count) {
    $table
    "{0,6}  total" -f $total
}

exit 0
