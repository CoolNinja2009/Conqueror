//! Which shell commands are read-only. The round-trip report uses this list. The list is short on purpose:
//! a command that is not on it counts as a command that can change something.

/// Programs (and two-word git commands) that only read. Compared without case, without a path and without `.exe`.
pub const READ_ONLY_PROGRAMS: &[&str] = &[
    "ls", "dir", "cat", "type", "head", "tail", "wc", "grep", "rg", "find", "stat", "file", "pwd", "which",
    "git status", "git log", "git diff", "git show", "git branch", "git ls-files",
    "get-content", "get-childitem", "select-string", "test-path",
];

/// Text in a command that makes it not read-only: a second command, a redirection, a substitution.
const FORBIDDEN: &[&str] = &[";", "&&", "||", ">", "`", "$(", "\n", "\r"];

/// Options of `find` that change files or start programs.
const FIND_WRITES: &[&str] = &["-delete", "-exec", "-execdir", "-ok", "-fprint"];

fn program_of(segment: &str) -> Option<(String, Vec<&str>)> {
    let mut toks = segment.split_whitespace();
    let first = toks.next()?;
    let base = first.rsplit(['/', '\\']).next().unwrap_or(first).to_lowercase();
    let base = base.strip_suffix(".exe").unwrap_or(&base).to_string();
    let mut rest: Vec<&str> = toks.collect();
    if base == "git" {
        // Skip options before the git command, for example `git -C dir status`.
        while rest.first().is_some_and(|t| t.starts_with('-')) {
            let takes_value = matches!(rest[0], "-C" | "-c");
            rest.remove(0);
            if takes_value && !rest.is_empty() {
                rest.remove(0);
            }
        }
        let sub = rest.first()?.to_lowercase();
        rest.remove(0);
        return Some((format!("git {sub}"), rest));
    }
    Some((base, rest))
}

fn segment_is_read_only(segment: &str) -> bool {
    let Some((prog, args)) = program_of(segment.trim()) else { return false };
    if !READ_ONLY_PROGRAMS.contains(&prog.as_str()) {
        return false;
    }
    match prog.as_str() {
        "find" => !args.iter().any(|a| FIND_WRITES.contains(a)),
        // `git branch` with a name makes a branch. With `-d`, `-m` or `-c` it changes branches.
        "git branch" => args.iter().all(|a| {
            a.starts_with('-') && !matches!(a.trim_start_matches('-'), "d" | "D" | "m" | "M" | "c" | "C" | "delete" | "move" | "copy" | "force" | "f")
        }),
        _ => true,
    }
}

/// True when the command only reads: every program of its pipe is on the list, and it has no
/// redirection, no second command and no substitution. A leading `rtk ` is removed first.
pub fn is_read_only(command: &str) -> bool {
    let mut c = command.trim();
    while let Some(rest) = c.strip_prefix("rtk ") {
        c = rest.trim_start();
    }
    if c.is_empty() || FORBIDDEN.iter().any(|f| c.contains(f)) {
        return false;
    }
    c.split('|').all(segment_is_read_only)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn read_only_commands() {
        for c in ["ls -la", "rtk git status", "git log --oneline | head -20", "rg foo src | wc -l", "Get-ChildItem -Recurse", "C:\\bin\\grep.exe x y", "git -C repo diff", "git branch -a", "find . -name x"] {
            assert!(is_read_only(c), "{c}");
        }
    }

    #[test]
    fn other_commands() {
        for c in ["rm -rf x", "ls > out.txt", "ls; rm x", "ls && rm x", "ls || true", "cat a | sort", "git commit -m x", "git branch newname", "git branch -D x", "find . -delete", "echo $(ls)", "", "rtk ", "ls\nrm x"] {
            assert!(!is_read_only(c), "{c}");
        }
    }
}
