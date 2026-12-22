# Linux port: the log

The plan is `docs/plans/m21-linux-port.md`. This file has the state of the work, each decision, the gates, the gaps and
the points for the owner. A session that continues the work reads this file first.

## State

- Last finished step: the shared path code of phase 1 builds and passes on Windows.
- Next step: `src/plat/posix/` and `src/plat/linux/` (phase 2), and phase 0 in the VM after its package setup ends.

## Work folders

| Folder | Branch | Use |
|---|---|---|
| `Conqueror-linux` | `linux-port`, from `m15-18` at `d6d3e64` | The code |
| `Bare-linux` | `linux`, from `main` at `0c22c74` | The framework |
| `Conqueror-linux/build-win` | not in Git | The Windows build of this branch |
| VM `~/conqueror.git`, `~/bare.git` | bare repositories | The target of `git push vm` |

## Decisions

1. `master` does not have the macOS commits, so the base is `m15-18`, as the plan says.
2. `PLAT_SEP` (wide character), `PLAT_SEPC` (narrow character), `PLAT_SEPW` and `PLAT_SEPS` (literals) and `PLAT_ROOT_LEN`
   are in `plat_base.h`. `plat_is_sep` accepts `/` and `\` on Windows and only `/` on Linux, because `\` is a normal
   character of a Linux file name.
3. Paths and names compare with `plat_path_cmp`, `plat_path_ncmp` and `plat_path_equal`: the case is ignored on Windows and
   counts on Linux. Path keys in the database use `plat_path_fold`. Extensions, search text and sort order ignore the case
   on both systems.
4. A drive is a root path and not a letter. `plat_drive_roots` gives all roots, and `plat_drive_root` gives the root of a
   path with no disk access. `Drive.root` holds a full path, because a Linux mount point can be long.
5. The code for the `\\?\` prefix, for the registry and for pipe names stays in the shared files. It has no effect on Linux.
6. The Microsoft C functions come from `src/plat/plat_compat.h`, which the build includes before each file. The wide printf
   is Conqueror's own code. glibc refuses a wide text with U+DC80 to U+DCFF, and musl has other rules for `%s`.
7. A search in the history ignores the case on Linux too. Only the locations keep it.

## Gates

### Phase 1, on Windows (22 December 2026)

- Build: no error and no new warning.
- `ctest -j 8`: 62 of 65 tests passed at the first run. `vis`, `quick` and `gitedit` failed under full load. Each passed
  alone (`gitedit` needs 53 seconds). `vis` passed 4 of 4 times on this branch and on `m15-18`: its pause test has a time
  race.

## Gaps

None yet.

## For the owner

None yet.
