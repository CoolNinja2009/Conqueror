<#
.SYNOPSIS
  Makes a disposable Git repository for the tests and the captures of the Git timeline (see
  docs/plans/m14-git-timeline-strip.md, section 6).

.DESCRIPTION
  The history comes from one `git fast-import` stream, so 5,000 commits take seconds:
  - 4 authors. The first one (asha@example.com) is also the user.email of the repository.
  - Times over the last -Months months, up to 1 hour ago. Files under src/ with changes of 1 to 400 lines.
  - One side branch with 6 commits, and a merge commit. 3 tags (v0.1 and v1.0 light, v0.5 annotated).
  - An upstream: origin (a bare clone in <Root>\origin.git) has all commits but the last 4. The branch main
    follows origin/main, so 4 commits are not pushed.
  - Uncommitted changes: 3 modified files and 2 new files (git status --porcelain shows 5 lines).

  The script refuses a root outside %TEMP%. It deletes an old root only when the root has the marker file
  .conqueror-fixture (the script writes it). It prints the root path as its last line.

.EXAMPLE
  powershell -File tools\make_git_fixture.ps1 -Commits 300
#>
param(
    [string]$Root = (Join-Path ([IO.Path]::GetTempPath()) 'conq-git-fixture'),
    [ValidateRange(40, 50000)][int]$Commits = 300,
    [ValidateRange(1, 120)][int]$Months = 6,
    [int]$Seed = 7
)

$ErrorActionPreference = 'Stop'

# --- The root must be inside %TEMP% ---
$full = [IO.Path]::GetFullPath($Root).TrimEnd('\')
$temps = @([IO.Path]::GetTempPath(), $env:TEMP) | Where-Object { $_ } |
    ForEach-Object { [IO.Path]::GetFullPath($_).TrimEnd('\') } | Select-Object -Unique
$inside = $false
foreach ($t in $temps) {
    if ($full.Length -gt $t.Length + 1 -and $full.StartsWith($t + '\', [StringComparison]::OrdinalIgnoreCase)) { $inside = $true }
}
if (-not $inside) { throw "The root '$full' is not inside %TEMP%. The script makes fixtures there only." }
$Root = $full

$marker = Join-Path $Root '.conqueror-fixture'
if (Test-Path -LiteralPath $Root) {
    $items = @(Get-ChildItem -LiteralPath $Root -Force)
    if ($items.Count -gt 0) {
        if (-not (Test-Path -LiteralPath $marker)) {
            throw "The folder '$Root' exists and has no .conqueror-fixture marker. The script does not delete it."
        }
        Remove-Item -LiteralPath $Root -Recurse -Force
    }
}
New-Item -ItemType Directory -Force -Path $Root | Out-Null
Set-Content -LiteralPath $marker -Value 'Made by tools/make_git_fixture.ps1. The script can delete this folder.' -Encoding ASCII

$git = (Get-Command git.exe -ErrorAction Stop).Source
function Invoke-Git {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$GitArgs)
    $ErrorActionPreference = 'Continue'   # git writes progress text to stderr
    $out = & $git -c core.autocrlf=false -C $Root @GitArgs 2>&1
    if ($LASTEXITCODE -ne 0) { throw "git $($GitArgs -join ' ') failed: $out" }
    return $out
}
function Import-Stream([string]$path) {
    $cmd = '"' + $git + '" -c core.autocrlf=false -C "' + $Root + '" fast-import --quiet < "' + $path + '"'
    $ErrorActionPreference = 'Continue'
    $o = & cmd.exe /c $cmd 2>&1
    if ($LASTEXITCODE -ne 0) { throw "git fast-import failed: $o" }
}

# --- The generator of the history (C# for speed) ---
$src = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class ConqFixtureGen
{
    static Random rnd;
    static MemoryStream ms;
    static readonly string[] Names = { "Asha Rao", "Ben Lee", "Chen Wei", "Dana Okafor" };
    static readonly string[] Mails = { "asha@example.com", "ben@example.com", "chen@example.com", "dana@example.com" };
    static readonly double[] Weights = { 0.40, 0.30, 0.20, 0.10 };
    static readonly string[] Verbs = { "Add", "Fix", "Change", "Remove", "Tidy", "Speed up", "Rename", "Move", "Check", "Split" };
    static readonly string[] Areas = { "Sidebar", "Tabs", "Search", "Archive", "Preview", "Address bar", "Transfers", "Settings", "Git column", "Palette", "Player" };
    static readonly string[] Things = { "the Recent section", "a crash on close", "the sort of names", "the scroll position", "the drag marks", "a test for empty folders", "the help text", "the colour of the focus ring", "the cache size", "an off by one error", "the toast text", "the path check" };

    static void W(string s) { byte[] b = Encoding.UTF8.GetBytes(s); ms.Write(b, 0, b.Length); }
    static void Data(string s)
    {
        byte[] b = Encoding.UTF8.GetBytes(s);
        W("data " + b.Length + "\n");
        ms.Write(b, 0, b.Length);
        W("\n");
    }
    static double Normal()
    {
        double u1 = 1.0 - rnd.NextDouble(), u2 = rnd.NextDouble();
        return Math.Sqrt(-2.0 * Math.Log(u1)) * Math.Cos(2.0 * Math.PI * u2);
    }
    static int Pick()
    {
        double r = rnd.NextDouble(), acc = 0;
        for (int i = 0; i < Weights.Length; i++) { acc += Weights[i]; if (r < acc) return i; }
        return 0;
    }
    static int Size()
    {
        int l = (int)Math.Round(Math.Exp(2.0 + 1.2 * Normal()));
        return Math.Max(1, Math.Min(400, l));
    }
    static string Line(int rev)
    {
        return "    x" + rev + " = f" + rnd.Next(1000) + "(a" + rnd.Next(100) + ", b" + rnd.Next(100) + ");";
    }
    static void Change(List<string> lines, int l, int rev)
    {
        int inplace = Math.Min(lines.Count, (int)(l * rnd.NextDouble() * 0.6));
        if (inplace > 0)
        {
            int start = rnd.Next(0, lines.Count - inplace + 1);
            for (int i = 0; i < inplace; i++) lines[start + i] = Line(rev);
        }
        if (rnd.NextDouble() < 0.25 && lines.Count > 8)
        {
            int del = Math.Min(lines.Count / 2, l / 2);
            if (del > 0) lines.RemoveRange(lines.Count - del, del);
        }
        for (int i = 0; i < l - inplace; i++) lines.Add(Line(rev));
    }
    static string Join(List<string> lines) { return string.Join("\n", lines.ToArray()) + "\n"; }

    // Makes two streams: the history without the last 4 commits (A), and the last 4 commits (B).
    public static void Generate(string pathA, string pathB, int commits, int months, int seed, long now)
    {
        rnd = new Random(seed);
        long end = now - 3600;
        long start = end - (long)months * 30 * 86400 - 6 * 86400;
        long[] times = new long[commits];
        for (int i = 0; i < commits; i++)
        {
            while (true)
            {
                long t = start + (long)(rnd.NextDouble() * (end - start));
                long day = t / 86400;
                int dow = (int)((day + 4) % 7);          // 0 is Sunday
                int hour = (int)((t % 86400) / 3600);
                if ((dow == 0 || dow == 6) && rnd.NextDouble() > 0.25) continue;
                if ((hour < 8 || hour > 19) && rnd.NextDouble() > 0.2) continue;
                times[i] = t;
                break;
            }
        }
        Array.Sort(times);
        times[commits - 1] = end;

        int f = commits / 2;
        HashSet<int> side = new HashSet<int>(new int[] { f + 1, f + 2, f + 3, f + 5, f + 6, f + 7 });
        int mergeAt = f + 9;
        int[] tagAt = { commits * 15 / 100, commits * 45 / 100, commits * 80 / 100 };
        string[] tagName = { "v0.1", "v0.5", "v1.0" };

        Dictionary<string, List<string>> files = new Dictionary<string, List<string>>();
        List<string> names = new List<string>();
        for (int i = 0; i < 40; i++) names.Add("src/m" + i.ToString("00") + ".c");
        int existing = 0;
        List<string> sideLines = new List<string>();
        int sideTipMark = 0, forkMark = 0;
        MemoryStream a = new MemoryStream(), b = new MemoryStream();

        for (int i = 0; i < commits; i++)
        {
            bool inB = i >= commits - 4;
            ms = inB ? b : a;
            int mark = i + 1;
            int au = Pick();
            string who = Names[au] + " <" + Mails[au] + "> " + times[i] + " +0000";
            string msg = Verbs[rnd.Next(Verbs.Length)] + " " + Areas[rnd.Next(Areas.Length)].ToLowerInvariant() + ": " + Things[rnd.Next(Things.Length)];
            if (rnd.NextDouble() < 0.12) msg += "\n\nThe change has a longer text.\nIt has two lines.";
            bool isSide = side.Contains(i), isMerge = i == mergeAt;

            if (isSide)
            {
                if (i == f + 1) { W("# fork\n"); }
                W("commit refs/heads/side\nmark :" + mark + "\n");
                W("author " + who + "\ncommitter " + who + "\n");
                Data("Side: " + msg.Replace("\n", " "));
                if (i == f + 1) W("from :" + forkMark + "\n");
                Change(sideLines, Size(), i);
                W("M 100644 inline side/feature.txt\n");
                Data(Join(sideLines));
                W("\n");
                sideTipMark = mark;
                continue;
            }

            W("commit refs/heads/main\nmark :" + mark + "\n");
            W("author " + who + "\ncommitter " + who + "\n");
            if (isMerge) Data("Merge branch 'side'"); else Data(msg);
            if (i == commits - 4) W("from refs/heads/main^0\n");
            if (isMerge)
            {
                W("merge :" + sideTipMark + "\n");
                W("M 100644 inline side/feature.txt\n");
                Data(Join(sideLines));
            }
            else
            {
                int n = i == 0 ? 12 : (rnd.NextDouble() < 0.2 ? 2 : 1);
                List<string> chosen = new List<string>();
                if (i == 0) { for (int k = 0; k < 12; k++) chosen.Add(names[k]); existing = 12; }
                else
                {
                    if (existing < names.Count && rnd.NextDouble() < 0.03) { chosen.Add(names[existing]); existing++; n = 1; }
                    while (chosen.Count < n)
                    {
                        string p = names[rnd.Next(existing)];
                        if (!chosen.Contains(p)) chosen.Add(p);
                    }
                }
                foreach (string p in chosen)
                {
                    List<string> lines;
                    if (!files.TryGetValue(p, out lines)) { lines = new List<string>(); files[p] = lines; }
                    Change(lines, i == 0 ? 20 : Size(), i);
                    W("M 100644 inline " + p + "\n");
                    Data(Join(lines));
                }
            }
            W("\n");
            if (i == f) forkMark = mark;
            for (int t = 0; t < 3; t++)
            {
                if (tagAt[t] != i) continue;
                if (t == 1)
                {
                    W("tag " + tagName[t] + "\nfrom :" + mark + "\ntagger " + who + "\n");
                    Data("Release " + tagName[t] + "\n\nAn annotated tag.");
                }
                else
                {
                    W("reset refs/tags/" + tagName[t] + "\nfrom :" + mark + "\n\n");
                }
            }
        }
        File.WriteAllBytes(pathA, a.ToArray());
        File.WriteAllBytes(pathB, b.ToArray());
    }
}
'@
Add-Type -TypeDefinition $src -Language CSharp

$streamA = [IO.Path]::GetTempFileName()
$streamB = [IO.Path]::GetTempFileName()
try {
    $now = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    [ConqFixtureGen]::Generate($streamA, $streamB, $Commits, $Months, $Seed, $now)

    Invoke-Git init --quiet --initial-branch=main | Out-Null
    Invoke-Git config user.name 'Asha Rao' | Out-Null
    Invoke-Git config user.email 'asha@example.com' | Out-Null
    Invoke-Git config core.autocrlf false | Out-Null
    Invoke-Git config commit.gpgsign false | Out-Null
    # The marker and the origin are not part of the repository.
    Add-Content -LiteralPath (Join-Path $Root '.git\info\exclude') -Value @('.conqueror-fixture', 'origin.git/') -Encoding ASCII

    # All commits but the last 4, then the upstream.
    Import-Stream $streamA
    $origin = Join-Path $Root 'origin.git'
    $ErrorActionPreference = 'Continue'
    $o = & $git clone --bare --quiet $Root $origin 2>&1
    $ErrorActionPreference = 'Stop'
    if ($LASTEXITCODE -ne 0) { throw "git clone --bare failed: $o" }
    Invoke-Git remote add origin $origin | Out-Null
    Invoke-Git fetch --quiet origin | Out-Null
    Invoke-Git branch --set-upstream-to=origin/main main | Out-Null

    # The last 4 commits are not pushed.
    Import-Stream $streamB

    # The work tree (the fixture only), then the changes that are not committed.
    Invoke-Git checkout -f main 2>&1 | Out-Null
    if (@(Invoke-Git status --porcelain).Count -ne 0) { Invoke-Git reset --hard --quiet | Out-Null }
    foreach ($n in 'm00', 'm01', 'm02') {
        Add-Content -LiteralPath (Join-Path $Root "src\$n.c") -Value '    // a change that is not committed' -Encoding ASCII
    }
    Set-Content -LiteralPath (Join-Path $Root 'notes.txt') -Value 'A new file.' -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $Root 'src\scratch.c') -Value 'int scratch(void) { return 0; }' -Encoding ASCII
}
finally {
    Remove-Item -LiteralPath $streamA, $streamB -Force -ErrorAction SilentlyContinue
}

$count = @(Invoke-Git rev-list --count HEAD)[0]
$unp = @(Invoke-Git rev-list 'HEAD' '^@{upstream}').Count
$st = @(Invoke-Git status --porcelain).Count
Write-Host "commits: $count, not pushed: $unp, status lines: $st"
Write-Output $Root
