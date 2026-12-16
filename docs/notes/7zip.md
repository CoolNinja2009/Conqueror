# 7-Zip engine research note

Checked 2026-12-16 against 7-Zip 26.06 and its source package. Files not named with a full path are inside
`7z2606-src.tar.xz` (`CPP/...`, `C/...`, `DOC/...`). The source package from
<https://www.7-zip.org/download.html> is the authority for everything below; the download page links the release
files on GitHub.

## Version and source package

- Current stable version: **7-Zip 26.06 (2026-11-06)** for Windows, linked from
  <https://www.7-zip.org/download.html>. The same page links the Windows installers/MSI, `7z2606-extra.7z`,
  `7zr.exe`, and the source packages `7z2606-src.7z` and `7z2606-src.tar.xz`.
- Source package used here: `7z2606-src.tar.xz` from
  `https://github.com/ip7z/7zip/releases/download/26.06/7z2606-src.tar.xz`, SHA-256
  `a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4`. The same release has
  `7z2606-src.7z`; its contents are the same source tree.
- Source tree top level (`DOC/readme.txt`, "Description of 7-Zip sources package"): `Asm/`, `C/`, `CPP/`, `DOC/`.
  `DOC/` holds `readme.txt`, `src-history.txt`, `7zFormat.txt`, `7zC.txt`, `Methods.txt`, `lzma.txt`,
  `License.txt`, `copying.txt` (GNU LGPL 2.1) and `unRarLicense.txt`.
- `DOC/src-history.txt` lists the 26.06 changes (split-file improvements and fixes) and earlier security fixes.
  Pin the exact version and re-read `src-history.txt` before updating the vendor copy.

## Building 7z.dll with MSVC x64

### Build system

- 7-Zip uses `nmake` makefiles on Windows (`DOC/readme.txt`, "How to compile with makefile in Windows"). The
  documented sequence for all x64 binaries:

  ```
  cd SRC\CPP\7zip
  %comspec% /k "C:\Program Files\VS2022\VC\Auxiliary\Build\vcvars64.bat"
  nmake
  ```

  For one bundle, enter its directory under `CPP\7zip\Bundles\<bundle>` and run `nmake` (`DOC/readme.txt`
  uses `Bundles\Alone` for `7za.exe` as the example).
- `CPP/7zip/makefile` descends into `UI` and `Bundles`; `CPP/7zip/Bundles/makefile` and
  `CPP/7zip/SubBuild.mak` recurse into each bundle. The per-bundle `makefile` sets `PROG` and `DEF_FILE` and
  includes `../../7zip.mak`, which includes `CPP/Build.mak`.
- `CPP/Build.mak` keys the platform on `PLATFORM`:
  - `PLATFORM=x64` selects `O=x64`, `MY_ML = ml64 -WX` (MASM x64 for `Asm/`), and `/LARGEADDRESSAWARE`. Without
    `PLATFORM`, `O=o` and the x86 assembler path are used. Pass `PLATFORM=x64` to a single-bundle `nmake` so the
    build is unambiguously 64-bit.
  - Default runtime linking is static (`-MT`); `MY_DYNAMIC_LINK` switches to `-MD` (`msvcrt.dll`).
  - For a DLL (`DEF_FILE` defined), `LFLAGS` adds `-DLL -DEF:$(DEF_FILE)`; libraries are
    `oleaut32.lib ole32.lib user32.lib advapi32.lib shell32.lib` (`CPP/Build.mak`).
  - `PROGPATH = $O\$(PROG)`, so the 64-bit DLL is written to the bundle's `x64\` folder.
- MSVC uses the `.dsp` files only for development; final binaries come from the makefiles (`DOC/readme.txt`).

### Which bundle makes which DLL

| Bundle (`CPP/7zip/Bundles/...`) | `makefile` `PROG` | What it is |
| --- | --- | --- |
| `Format7zF` | `7z.dll` | Full engine: **all formats** plus compression, crypto and external-codec support (`-DZ7_EXTERNAL_CODECS`) |
| `Format7z` | `7za.dll` | Standalone **`.7z` support** (in/out), with only the codecs 7z needs; `-DZ7_DEFLATE_EXTRACT_ONLY -DZ7_BZIP2_EXTRACT_ONLY` |
| `Format7zExtract` | `7zxa.dll` | `.7z` support, **extracting only** (`-DZ7_EXTRACT_ONLY`) |
| `Format7zR` | `7zra.dll` | `.7z` support, reduced version with `-DZ7_NO_CRYPTO` |
| `Format7zExtractR` | `7zxr.dll` | reduced, extracting only, no crypto |

Citations: `DOC/readme.txt` "7-Zip consists of COM modules..." and the bundle list
(`Format7z            7za.dll:  .7z support`, `Format7zExtract     7zxa.dll: .7z support, extracting only`,
`Format7zF           7z.dll:   all formats`); the five `PROG`/`CFLAGS` lines in each bundle's `makefile`
(`Format7zF/makefile`, `Format7z/makefile`, `Format7zExtract/makefile`, `Format7zR/makefile`,
`Format7zExtractR/makefile`); `Format7zF/Arc.mak`; `CPP/7zip/Common/RegisterArc.h` (`IMP_CreateArcOut` emits
`CreateArcOut = NULL` under `Z7_EXTRACT_ONLY`, and `Format7zF/makefile` adds `ArchiveExports.obj`,
`DllExports2.obj` and `CodecExports.obj`).

Practical differences for Conqueror:

- **Use `Format7zF` (`7z.dll`)**. It is the only bundle with RAR 4/5 extraction and every other format the UI's
  capability table can expose. `7za.dll` only handles `.7z`; `7zxa.dll` cannot create or update anything because
  it has no `IOutArchive` (`RegisterArc.h`).
- `7z.dll` is a single DLL with no other 7-Zip DLL dependencies: the full handlers, codecs and crypto objects are
  linked in by `Arc.mak`. It is not the same as `7z.exe`/`7za.exe`/`7zG.exe`.
- `Format7zF/makefile` defines `Z7_EXTERNAL_CODECS`. The engine still includes all built-in codecs listed in
  `Arc.mak` (`COMPRESS_OBJS`, `CRYPTO_OBJS`, `C_OBJS`); the define also exposes `SetCodecs` so extra external
  codecs can be supplied. Conqueror does not need to call `SetCodecs` for the built-in formats.

### Formats and codecs in 7z.dll

`Format7zF/Arc.mak` lists the linked objects. The archive handlers included are:

- 7z, ZIP (and zip-family extensions in `ZipRegister.cpp`), TAR, GZip, BZip2, XZ, Z, Zstd, RAR (RAR 3 and RAR 5,
  inside `Rar/`), CAB, CHM, ISO, UDF, WIM, NTFS, FAT, EXT, APFS, AR, ARJ, CPIO, Cramfs, DMG, ELF, FLV, GPT, HFS,
  IHex, LZH, LZMA, MBR, Mslz, Mub, PE, PPMd, QCOW, RPM, Sparse, SquashFS, SWF, UEFI, VDI, VHD, VHDX, VMDK, XAR,
  Base64, COM, and the generic Split handler (`.001`).
- Compression codecs (`COMPRESS_OBJS`): LZMA/LZMA2, Deflate, Deflate64, BZip2, PPMd, XZ, Zstd, LZFSE decoder and
  others. Crypto objects (`CRYPTO_OBJS`): 7z AES (`7zAes`), WinZip AES (`WzAes`), ZipCrypto, ZipStrong, RAR AES
  and RAR5 AES.

Format registration metadata comes from `GetHandlerProperty2` (`NArchive::NHandlerPropID` in
`CPP/7zip/Archive/IArchive.h`): `kName`, `kClassID`, `kExtension`, `kAddExtension`, `kUpdate`, `kKeepName`,
`kSignature`, `kMultiSignature`, `kSignatureOffset`, `kAltStreams`, `kNtSecure`, `kFlags`, `kTimeFlags`.
`kUpdate` is whether the format has an out-archive (`ArchiveExports.cpp`, `GetHandlerProperty2`).

## Hosting the DLL

### Loading and exports

7-Zip does not use standard COM registration or `CoCreateInstance`. The host calls `LoadLibraryW("7z.dll")` and
`GetProcAddress` (`DOC/readme.txt`, "7-Zip consists of COM modules..."; the example client is
`CPP/7zip/UI/Client7z/Client7z.cpp`). The DLL exports (`CPP/7zip/Archive/Archive2.def`):

- `CreateObject`, `CreateArchiver`
- `GetNumberOfFormats`, `GetHandlerProperty`, `GetHandlerProperty2`, `GetIsArc`
- `GetNumberOfMethods`, `GetMethodProperty`, `CreateDecoder`, `CreateEncoder`, `GetHashers`
- `SetCodecs`, `SetLargePageMode`, `SetLargePageMode2`, `SetCaseSensitive`, `GetModuleProp`.

Only `CreateObject`, `GetNumberOfFormats` and `GetHandlerProperty2` are required for archive work.

- `GetNumberOfFormats(UInt32 *n)` returns the format count (`ArchiveExports.cpp`).
- `GetHandlerProperty2(formatIndex, propID, PROPVARIANT *value)` returns a property
  (`kName` VT_BSTR, `kClassID` binary GUID in VT_BSTR, `kExtension` VT_BSTR, `kAddExtension` VT_BSTR,
  `kUpdate` VT_BOOL, ...). `GetHandlerProperty` uses the default (`7z`) format.
- The class ID for a format is `CLSID_CArchiveHandler` with `Data4[5]` replaced by the format's `Id`
  (`ArchiveExports.cpp`: `FindFormatCalssId`, `CreateArchiver`). `CLSID_CArchiveHandler` is
  `{23170F69-40C1-278A-1000-000110010000}` with `Data4[5]` the format id; `GetHandlerProperty2(kClassID)` returns
  the exact GUID. Known format ids (`CPP/7zip/Guid.txt`, `Client7z.cpp`, handler registrations):
  zip = 1, 7z = 7, RAR 4 = 3, RAR5 = 0xCC, tar = 0xEE, gzip = 0xEF, Split = 0xEA, bzip2 = 2, xz = 0xC.
- `CreateObject(const GUID *clsid, const GUID *iid, void **outObject)` (`DllExports2.cpp`) dispatches to coders,
  hashers or `CreateArchiver`. For archives it accepts `IID_IInArchive` (read) or `IID_IOutArchive` (write) and
  returns `CLASS_E_CLASSNOTAVAILABLE` when the format has no out-archive; other IIDs return `E_NOINTERFACE`.
  `CreateArchiver` allocates the handler (`ArchiveExports.cpp`).

The interface GUIDs are generated by `Z7_IFACE_CONSTR_ARCHIVE` (`IArchive.h`, using `IDecl.h`):
`k_7zip_GUID_Data1 = 0x23170F69`, `Data2 = 0x40C1`, `Data3 = 0x278A`, with group/sub ids in the last bytes.
For example `IInArchive` is `0x60` and `IOutArchive` is `0xA0`. Include `IArchive.h`, `IDecl.h` and `PropID.h`
from the pinned source package (matching headers are part of the "matching native interface headers" requirement
in `PRODUCT_SPEC.md`).

### Core interfaces

- **`IInArchive`** (`CPP/7zip/Archive/IArchive.h`):
  `Open(IInStream *stream, const UInt64 *maxCheckStartPosition, IArchiveOpenCallback *openCallback)`,
  `Close()`, `GetNumberOfItems(UInt32 *)`, `GetProperty(UInt32 index, PROPID, PROPVARIANT *)`,
  `Extract(const UInt32 *indices, UInt32 numItems, Int32 testMode, IArchiveExtractCallback *)`,
  `GetArchiveProperty(PROPID, PROPVARIANT *)`, `GetNumberOfProperties`, `GetPropertyInfo`,
  `GetNumberOfArchiveProperties`, `GetArchivePropertyInfo`.
  `Extract` takes `numItems = (UInt32)(Int32)-1` (0xFFFFFFFF) with `indices = NULL` for all items; explicit
  indices **must be sorted** (`IArchive.h` comment before `IInArchive`). `testMode != 0` tests without writing.
  `maxCheckStartPosition` limits how far `Open` searches for an archive signature; `Client7z.cpp` passes 8 MiB
  (`1 << 23`).
- **`IOutArchive`**: `UpdateItems(ISequentialOutStream *outStream, UInt32 numItems,
  IArchiveUpdateCallback *updateCallback)` and `GetFileTimeType(UInt32 *type)`.
- **`IArchiveOpenCallback`**: `SetTotal(const UInt64 *files, const UInt64 *bytes)` and
  `SetCompleted(const UInt64 *files, const UInt64 *bytes)`. Used for open progress and to cancel.
- **`IArchiveOpenVolumeCallback`** (query on the open callback): `GetProperty(PROPID propID, PROPVARIANT *value)`
  and `GetStream(const wchar_t *name, IInStream **inStream)`. Split handlers ask for volume names/sizes through
  this interface (`IArchive.h`; `SplitHandler.cpp` queries `IArchiveOpenVolumeCallback`, gets `kpidName` then asks
  for each following volume with `GetStream`). Return `S_FALSE` from `GetStream` when a volume is missing.
  `OpenArchive.cpp` (`CArchiveOpenCallback_Offset`) shows how the 7-Zip UI supplies it. Its `GetStream` refuses
  unsafe volume names with `IsSafePath` and wildcard characters (`ArchiveOpenCallback.cpp`); Conqueror's host
  should do the same so an archive cannot make the volume callback open paths outside the archive's folder.
- **`IArchiveExtractCallback`** (inherits `IProgress`): `SetTotal(UInt64)`,
  `SetCompleted(const UInt64 *completeValue)`,
  `GetStream(UInt32 index, ISequentialOutStream **outStream, Int32 askExtractMode)`,
  `PrepareOperation(Int32 askExtractMode)`, `SetOperationResult(Int32 opRes)`.
  Ask modes (`NArchive::NExtract::NAskMode`): `kExtract = 0`, `kTest = 1`, `kSkip = 2`, `kReadExternal = 3`.
  Operation results (`NArchive::NExtract::NOperationResult`, `IArchive.h`): `kOK`, `kUnsupportedMethod`,
  `kDataError`, `kCRCError`, `kUnavailable`, `kUnexpectedEnd`, `kDataAfterEnd`, `kIsNotArc`, `kHeadersError`,
  `kWrongPassword`.
  Header comments in `IArchive.h` specify: `GetStream` returns `*outStream == NULL` for directories and for
  links that were created, and a non-NULL stream for files; `S_FALSE` means a decoder data error. `SetOperationResult`
  is called at the end of extracting that item so the host can close the file and set attributes/times. 7-Zip
  does not call `GetStream`, `PrepareOperation`, `SetOperationResult` for one archive from multiple threads;
  progress methods may be called from another thread (`IArchive.h` comment above `IArchiveExtractCallback`).
- **`IArchiveUpdateCallback`** (inherits `IProgress`):
  `GetUpdateItemInfo(UInt32 index, Int32 *newData, Int32 *newProps, UInt32 *indexInArchive)`,
  `GetProperty(UInt32 index, PROPID, PROPVARIANT *)`,
  `GetStream(UInt32 index, ISequentialInStream **inStream)`, `SetOperationResult(Int32 operationResult)`.
  `newData=0, newProps=0` copies data and properties from the existing archive item at `indexInArchive`;
  `newData=0, newProps=1` copies existing data and asks for new properties (rename);
  `newData=1, newProps=1` asks for new data and properties (add or replace); `newData=1, newProps=0` is unused.
  `indexInArchive = (UInt32)(Int32)-1` means no item in the archive (`IArchive.h` comments).
  For hard links, 7-Zip calls `GetStream` first and then `GetProperty(kpidHardLink)`
  (`IArchive.h`, "The order of calling for hard links"). Returning `S_FALSE` from `GetStream` skips that file.
- **`IArchiveUpdateCallback2`** (inherits `IArchiveUpdateCallback`): `GetVolumeSize(UInt32 index, UInt64 *size)`
  and `GetVolumeStream(UInt32 index, ISequentialOutStream **volumeStream)`. Query this when writing split
  volumes; `Client7z.cpp` creates `.001`, `.002`, ... output streams in `GetVolumeStream`.
- **`ISequentialInStream` / `IInStream`** (`IStream.h`): `Read(void *data, UInt32 size, UInt32 *processedSize)`
  (loop until done; partial reads allowed), and for `IInStream` `Seek(Int64 offset, UInt32 seekOrigin,
  UInt64 *newPosition)`. The archive file and split-volume inputs are `IInStream`; the data source for
  `IArchiveUpdateCallback::GetStream` is `ISequentialInStream`.
- **`ISequentialOutStream` / `IOutStream`**: `Write(const void *data, UInt32 size, UInt32 *processedSize)`;
  output files use an `IOutStream` (seekable; `Seek` plus `SetSize`). `IOutArchive::UpdateItems` takes an
  `ISequentialOutStream` but the header comment says the output stream must handle a non-zero seek position, so
  pass a seekable file stream (as `Client7z.cpp` does with `COutFileStream`). Extraction output streams are
  `ISequentialOutStream`.
- **`ICryptoGetTextPassword`**: `CryptoGetTextPassword(BSTR *password)` (`IPassword.h`). Queried as an optional
  interface on the open callback (encrypted 7z headers and RAR encrypted headers/listings:
  `7zHandler.cpp`, `RarHandler.cpp`, `Rar5Handler.cpp`) and on the extract callback (encrypted file contents:
  `7zExtract.cpp`, `ZipHandler.cpp`, RAR handlers).
- **`ICryptoGetTextPassword2`**: `CryptoGetTextPassword2(Int32 *passwordIsDefined, BSTR *password)`
  (`IPassword.h`). Queried on the update callback when writing encrypted archives (`ZipHandlerOut.cpp`,
  `7zHandlerOut.cpp`). `*passwordIsDefined = 1` means a password is supplied; if 0, encryption is not requested.
  Both password methods allocate the `BSTR` with `SysAllocString` semantics; the host frees it with
  `SysFreeString`. 7-Zip's own handlers wipe password buffers where they control them; Conqueror must keep the
  password out of command lines and logs per the spec.
- Optional update property interface: **`ISetProperties::SetProperties(const wchar_t * const *names,
  const PROPVARIANT *values, UInt32 numProps)`** (`IArchive.h`). Queried from the `IOutArchive` object; used for
  compression level/method, solid mode, threads, dictionary, encryption and header encryption. Unknown names
  return `E_INVALIDARG`.

All these are COM-style interfaces (`IUnknown`: `QueryInterface`, `AddRef`, `Release`). The host implements the
callback interfaces as C++ classes (or COM objects) and passes pointers; 7-Zip calls `QueryInterface` to find
`IArchiveOpenVolumeCallback`, `ICryptoGetTextPassword`, `ICryptoGetTextPassword2` and
`IArchiveUpdateCallback2` on the callbacks it receives.

### Call order and behavior

**Opening and listing**

1. `CreateObject(&formatClsid, &IID_IInArchive, &arc)`, or hand the wanted archive to the matching handler.
   To pick a format: enumerate `GetNumberOfFormats`/`GetHandlerProperty2` and match extension/signature, or try
   handlers in the order 7-Zip's `OpenArchive.cpp` does. For a `.001` split archive the matching handler is
   `Split`; see "Split volumes" below.
2. Open the archive on disk as an `IInStream` (with `IStreamGetSize` if helpful) and call
   `IInArchive::Open(stream, &maxCheckStartPosition, openCallback)`.
   - During `Open`, `IArchiveOpenCallback::SetTotal`/`SetCompleted` may be called.
   - For an encrypted 7z header, `7zHandler.cpp` queries `ICryptoGetTextPassword` on the open callback and calls
     it while reading the header. Returning `S_OK` with a `BSTR` supplies the password; returning an error such
     as `E_ABORT` aborts `Open`. The host prompts before or on demand and can call `Open` again with another
     password. An encrypted header that cannot be decoded makes `ReadDatabase` fail (`7zIn.cpp` returns
     `S_FALSE` after marking a header error); `Open` then fails with a non-`S_OK` result.
   - For split/volume archives, `IArchiveOpenVolumeCallback` is queried and `GetStream(name, &inStream)` opens
     sibling volumes. Missing volumes return `S_FALSE`/failure from `Open` or from extract.
   - `Open` returns `S_OK` on success; callers treat failure as not an archive or a damaged/encrypted archive.
     `DOC/readme.txt` and `Client7z.cpp` (lines around `archive->Open`) show the basic flow.
3. `GetNumberOfItems(&n)`. For each `index`:
   - `GetProperty(index, kpidPath, &prop)`: entry path (VT_BSTR). This is the **raw archive path**; it is
     not sanitized by the handler (see "What 7-Zip does about paths and links").
   - `GetProperty(index, kpidSize, &prop)`: unpacked size (VT_UI8).
   - `GetProperty(index, kpidPackSize, &prop)`: packed size where the format knows it (VT_UI8).
   - `GetProperty(index, kpidIsDir, &prop)`: directory flag (VT_BOOL). When `VT_EMPTY`, fall back to
     `kpidAttrib & FILE_ATTRIBUTE_DIRECTORY`.
   - `GetProperty(index, kpidAttrib, &prop)`: Windows file attributes (VT_UI4). Formats without Windows
     attributes convert from POSIX mode (`TarHandler.cpp`); TAR also exposes `kpidPosixAttrib`.
   - Times: `kpidMTime`, `kpidCTime`, `kpidATime` (VT_FILETIME). The `PROPVARIANT`'s `wReserved1` carries
     precision metadata (`PropID.h` comment); treat the `FILETIME` as the value and ignore/document the reserved
     precision fields.
   - `GetProperty(index, kpidEncrypted, &prop)` (VT_BOOL): whether the item's data is encrypted. For RAR5 the
     archive property `kpidEncrypted` says whether names are encrypted (`Rar5Handler.cpp`); for 7z encrypted
     headers, `Open` itself fails without the password.
   - `GetProperty(index, kpidSymLink, &prop)` and `kpidHardLink`: link target strings (VT_BSTR) for handlers
     that support them (TAR: `TarHandler.cpp`; RAR5: `Rar5Handler.cpp`; not present in 7z or ZIP handlers).
     RAR5 returns absolute symbolic link targets with a `\??\` prefix; the handler comment in
     `ArchiveExtractCallback.cpp` strips/normalises it. The host must treat any link entry as special and must
     not follow or create it outside the destination root.
   - `kpidIsAnti`, `kpidIsAltStream`, `kpidCRC`, `kpidComment`, `kpidMethod`, `kpidBlock`, `kpidPosition` are
     also available from appropriate handlers; check the handler's `kProps` table (`7zHandler.cpp`,
     `ZipHandler.cpp`, `TarHandler.cpp`, `Rar5Handler.cpp`).
   - `GetNumberOfProperties`/`GetPropertyInfo` enumerate supported properties and their types; use it for
     diagnostics rather than guessing which property IDs a format has.
   - Every `PROPVARIANT` must be initialised to `VT_EMPTY` before the call and freed (`VariantClear` /
     `PropVariantClear`); `BSTR`s with `SysFreeString` (`IArchive.h` header comment "How the function in 7-Zip
     returns object for output parameter").
4. Archive-level metadata: `GetArchiveProperty(kpidPhySize)`, `kpidHeadersSize`, `kpidNumVolumes`,
   `kpidErrorFlags`, `kpidWarningFlags`, `kpidIsNotArcType`, etc. `PropID.h` defines the `kpv_ErrorFlags_*` bits
   (`IsNotArc`, `HeadersError`, `EncryptedHeadersError`, `UnavailableStart`, `UnconfirmedStart`, `UnexpectedEnd`,
   `DataAfterEnd`, `UnsupportedMethod`, `UnsupportedFeature`, `DataError`, `CrcError`). Check both per-item
   `kpidError`/`kpidErrorFlags` and archive flags for truncated/unsupported/corrupt results.
5. `Close()` when done; release the interface. `IInArchive` methods must not be called from multiple threads on
   the same object (`IArchive.h` notes before `IInArchive`, lines 282-295).

**Extracting and testing**

1. Prepare an `IArchiveExtractCallback` with `IProgress` and optionally `ICryptoGetTextPassword`. Call
   `arc->Extract(indices, numItems, testMode, extractCallback)`. For all files pass `indices = NULL`,
   `numItems = (UInt32)(Int32)-1`; for selected files pass a sorted `UInt32` array (`IArchive.h`).
2. Callback order per item (see `IArchiveExtractCallback` comments and `Client7z.cpp` implementation):
   - `SetTotal(totalBytes)` (or similar total) at the start of a stream/block.
   - `PrepareOperation(askMode)`: snapshot the current item and ask mode.
   - `GetStream(index, &outStream, askMode)`: host looks up the item path, enforces path safety and containment,
     handles conflicts, creates the output file (if extracting) and returns an `ISequentialOutStream`; returns
     `*outStream = NULL` with `S_OK` for directories and skipped entries. For testing (`askMode = kTest`) no
     output is written; returning a null stream is normal.
   - 7-Zip writes file data to the stream via `ISequentialOutStream::Write` and calls `SetCompleted` as it goes.
   - `SetOperationResult(opRes)` at the end of the item: close the file, set timestamps/attributes, map
     `kWrongPassword` to a password retry or error, and record partial results.
3. `Extract` returns `S_OK` when the loop completed; per-item failures arrive through `SetOperationResult`
   operation results and (for newer 7-Zip) `IArchiveExtractCallbackMessage2::ReportExtractResult(indexType, index,
   opRes)`, which the host can query from the extract callback (`IArchive.h` lines 244-260).
4. Cancellation: return `E_ABORT` from any callback (`IProgress::SetCompleted`, `GetStream`,
   `PrepareOperation`, `SetOperationResult`, or the open/update callbacks). 7-Zip propagates `E_ABORT` out of
   `Open`/`Extract`/`UpdateItems`; `IArchive.h` documents `NRequestMemoryAnswerFlags::k_Stop` using `E_ABORT`.
   The host's progress callbacks should check its cancel flag and return `E_ABORT` promptly. (7-Zip's own CLI
   propagates `E_ABORT`; `CWrappers.cpp` maps `SZ_ERROR_PROGRESS` to `E_ABORT`.)
5. Wrong password: for ZIP entries, `ZipHandler.cpp` reports `NExtract::NOperationResult::kWrongPassword` (and
   AES authentication failures too). For encrypted 7z file data a wrong password fails decoding and surfaces as
   `kDataError`/CRC failure via `SetOperationResult`/`FlushCorrupted` (`7zExtract.cpp`), not `kWrongPassword`;
   for encrypted 7z headers `Open` fails. The host should present a wrong-password message when the archive has
   encrypted items and extraction fails, and let the user try another password. Tested with the 26.06 CLI:
   `7za t -pwrong` exits 2 for both 7z and AES ZIP; a truncated 7z cut to 100 bytes also exits 2. The same code
   paths run in `7z.dll`.

**Creating and updating**

1. For a new archive, get an `IOutArchive` with `CreateObject(&formatClsid, &IID_IOutArchive, &out)` (or use
   `GetHandlerProperty2` `kUpdate` to hide unsupported formats). Query `ISetProperties` for compression
   properties and call `SetProperties` before `UpdateItems`.
2. For updating an existing archive, obtain the handler as `IInArchive`, call `Open` on the existing archive
   (with the archive's password if encrypted), then `QueryInterface(IID_IOutArchive, &out)` **on that same
   opened handler object** (`Update.cpp`: `archive2.QueryInterface(IID_IOutArchive, &outArchive)`). The 7-Zip
   handlers keep the open archive state (`m_Archive`) on the same `CHandler` object; the `IOutArchive` created
   fresh with `CreateObject` has no open archive state and would create an empty/new archive. Hosts that only
   call `CreateObject` for `IID_IOutArchive` on an existing file will not preserve the old items.
3. Open the output as a seekable stream (`IOutStream`, `Create_NEW`/temporary sibling file). To create split
   volumes, implement `IArchiveUpdateCallback2` (`GetVolumeSize`, `GetVolumeStream`) instead of a single output
   stream, or write the volume files sequentially and join them. With `-v5m` the 26.06 CLI produces
   `archive.7z.001`, `.002`, ...; `Client7z.cpp` shows the callback using `.001`+ naming.
4. Call `out->UpdateItems(outStream, numItems, updateCallback)`.
   - The callback's `GetUpdateItemInfo` is called for each of the `numItems` **output** items, in output order.
     To add a file: `newData=1, newProps=1, indexInArchive=(UInt32)-1`. To rename or change properties of an
     existing item: `newData=0, newProps=1, indexInArchive=oldIndex` (the handler copies the old data and asks
     the callback for new properties, including `kpidPath`). To leave an item unchanged: `newData=0, newProps=0,
     indexInArchive=oldIndex`. To delete an item: omit it from the output list. If a file cannot be read,
     `GetStream` may return `S_FALSE` to skip it (`IArchive.h` comments; `Client7z.cpp` uses `S_FALSE` on open
     failure).
   - For `newProps=1`, 7-Zip calls `GetProperty` for the format's properties: `kpidPath` (VT_BSTR),
     `kpidIsDir` (VT_BOOL), `kpidSize` (VT_UI8), `kpidMTime`/`kpidCTime`/`kpidATime` (VT_FILETIME),
     `kpidAttrib` (VT_UI4), `kpidPosixAttrib` for TAR, `kpidComment`, etc. (`ZipHandlerOut.cpp`,
     `TarHandlerOut.cpp`, `7zHandlerOut.cpp`). For `newData=1` it calls `GetStream` to get an
     `ISequentialInStream` for the source file (null stream for a directory) and reads it. TAR reads link
     properties from `GetProperty(kpidSymLink/kpidHardLink)` after `GetStream` for hard links
     (`TarUpdate.cpp`).
   - 7-Zip calls `SetTotal`/`SetCompleted` for progress and may return `E_ABORT` from `UpdateItems` when a
     callback aborts. `SetOperationResult` reports per-item results (`NUpdate::NOperationResult::kOK`).
   - Encryption on create/update: 7-Zip queries `ICryptoGetTextPassword2` on the update callback
     (`ZipHandlerOut.cpp`, `7zHandlerOut.cpp`) and uses the password; for `SetProperties` the option names are
     format-specific (below). For updating an encrypted archive, handlers may also query
     `ICryptoGetTextPassword` to read old encrypted data (`7zUpdate.cpp`).
5. A new/updated archive is written to the output stream; the caller must write to a sibling temporary file,
   verify it, and replace the original only on success (spec requirement). For updating an existing archive,
   7-Zip's handlers copy unchanged items and recompress what the update settings require; the output is a full
   new archive, not an in-place patch. See `ZipHandlerOut.cpp` (`Update`), `TarHandlerOut.cpp` (`UpdateArchive`),
   `7zHandlerOut.cpp` (`Update` / `7zUpdate.cpp`).

### Update operations by format (ZIP, 7z, TAR)

7-Zip's update model expresses add, rename and delete as one `UpdateItems` call:

- **Add**: output item with `newData=1, newProps=1, indexInArchive=(UInt32)-1`.
- **Rename**: existing item with `newData=0, newProps=1, indexInArchive=oldIndex`, with the new `kpidPath`.
- **Delete**: leave the existing item out of the output list.
- **Replace/update contents**: `newData=1, newProps=1, indexInArchive=oldIndex`.

| Format | Create | Add | Rename | Delete | Notes |
| --- | --- | --- | --- | --- | --- |
| 7z | yes | yes | yes | yes | `7zHandlerOut.cpp`, `7zUpdate.cpp`; solid archives may recompress affected solid blocks. AES and header encryption supported. |
| ZIP | yes | yes | yes | yes | `ZipHandlerOut.cpp`, `ZipUpdate.cpp`; `CanUpdate()` refuses damaged, multi-volume, SFX-with-stub, APK, unsorted central directory and offset/tail cases (`ZipIn.h`). AES/WinZip and ZipCrypto. |
| TAR | yes | yes | yes | yes | `TarHandlerOut.cpp`, `TarUpdate.cpp`; `UpdateItems` returns `E_NOTIMPL` if the opened tar has errors/warnings or is a sequential stream. Not compressed by itself. |
| TAR.GZ | create by TAR then GZIP | no direct item edit | no | no | 7-Zip treats it as GZip (single stream) wrapping a TAR; create/extract as separate steps (or nested-archive handling in the UI). |
| RAR 4/5 | no | no | no | no | `RarHandler.cpp` and `Rar5Handler.cpp` use `REGISTER_ARC_I` (input only); extraction and listing only. |
| GZip/BZip2/XZ/Zstd (single stream) | compress one file | n/a | n/a | n/a | `GzHandler.cpp` etc. register I/O handlers for single-stream compression, not multi-item editing. |

I confirmed the ZIP/7z/TAR add/rename/delete operations with the official 26.06 `7za.exe` from
`7z2606-extra.7z` (`7za rn`, `7za d`, `7za a` all exit 0 and produce the expected entries for `.7z`, `.zip` and
`.tar`). The same handlers are in `7z.dll` (`Format7zF/Arc.mak`). RAR has no output handler, so the UI's
capability table should explain that RAR is read-only.

## Encryption

- **7z AES-256**: `7zAes.h` fixes `kKeySize = 32` (AES-256), `kSaltSizeMax = 16`, `kIvSizeMax = 16`; key
  derivation is the SHA-256-based scheme in `CPP/7zip/Crypto/7zAes.cpp` (`CKeyInfo::CalcKey`, `NumCyclesPower`).
  `7zHandlerOut.cpp` gets the password through `ICryptoGetTextPassword2` and encrypts data when
  `PasswordIsDefined`. The property `"he"` (`SetProperties`, `7zHandlerOut.cpp` around line 1019) controls
  header encryption: `-mhe=on` in the CLI, or `EncryptHeaders` in the UI (`UpdateGUI.cpp` adds prop `"he"`).
  With header encryption the file names and header are encrypted too; otherwise names and sizes are visible even
  with encrypted file data (`7zHandlerOut.cpp` sets `compressMainHeader` and `headerMethod`; `7zFormat.txt`
  describes the encoded header). On open, encrypted headers make `Open` ask the open callback's
  `ICryptoGetTextPassword` (`7zHandler.cpp`).
- **ZIP AES-256**: WinZip AES (`ZipHandler.cpp`: method name `AES`, `ZipItem.h`
  `kAES128=0x660E`, `kAES192=0x660F`, `kAES256=0x6610`; `ZipUpdate.cpp` writes method `kWzAES` and AES extra
  data). `ZipHandlerOut.cpp` `SetProperties` accepts property `"em"`: `AES`, `AES128`, `AES192` or `AES256`
  (`-mem=AES256` on the CLI); `ZipCrypto` selects the legacy mode. Importantly, when `-p` is given **without**
  `-mem=AES256`, a newly created ZIP defaults to legacy ZipCrypto unless an existing AES item forces AES mode
  (`ZipHandlerOut.cpp`: `if (!m_ForceAesMode) options.IsAesMode = thereAreAesUpdates;`). I verified with the
  26.06 CLI: `7za a -tzip -pfixture-pass zc.zip ...` lists `Method = ZipCrypto Store`, while
  `7za a -tzip -pfixture-pass -mem=AES256 za.zip ...` lists `Method = AES-256 Store`. Encryption is per entry
  (`kpidEncrypted`), and ZIP file names are never encrypted (there is no ZIP header encryption).
- **RAR**: RAR3/RAR5 AES decryption supported in `Rar*` handlers (crypto objects `RarAes`, `Rar5Aes`); no
  creation.
- **GZip/TAR/etc.**: no encryption in 7-Zip's handlers; encrypted single streams are not offered by 7-Zip's
  TAR/GZIP writers.
- Password entry in `7z.dll`: `ICryptoGetTextPassword` for reading (open and extract callbacks) and
  `ICryptoGetTextPassword2` for writing (update callback). The engine prompts only by calling those callbacks;
  the host decides how to prompt, retries after failure, and wipes the buffers. The CLI's own prompt code is in
  `CPP/7zip/UI/Console` (`UserInputUtils`); `Client7z.cpp` shows callback implementations returning
  `E_ABORT` when no password is defined.
- The UI's encrypted-ZIP compatibility note should say: AES-256 ZIP needs a tool with WinZip AES support (7-Zip
  can open it; Windows' stock zip support does not open AES-encrypted ZIP in all versions — verify on target
  Windows 11 before wording it as a fact). Legacy ZipCrypto is weaker; prefer AES-256 or 7z.

## What 7-Zip itself does about `..`, absolute paths and links when extracting

Two layers matter:

1. **The archive handler (`IInArchive`, in `7z.dll`) only parses and decodes.** `GetProperty(kpidPath)` returns
   the raw path stored in the archive; `GetProperty(kpidSymLink/kpidHardLink)` returns the raw link target.
   `IInArchive::Extract` ultimately writes file **data** to the `ISequentialOutStream` that the host's
   `GetStream` callback returns. The handler does not create files or directories and does not sanitize paths.
   A host that uses `7z.dll` directly must do all destination validation itself (`src/arcpath.*` in Conqueror).
2. **7-Zip's own UI/CLI extraction layer** (`CPP/7zip/UI/Common`) does clean paths before writing. This is what
   `7z.exe`/`7zG.exe` do, and it is the behavior users see from stock 7-Zip:
   - `ArchiveExtractCallback.cpp` (`CorrectPathParts`, `Correct_FsPath`) calls `ExtractingFilePath.cpp`.
     `Correct_FsPath` splits the entry path, drops `.` and `..` components (they become empty and are deleted),
     strips leading empty components/drive prefixes unless absolute-path mode is enabled, replaces invalid
     Windows characters (`\ / : * ? " < > |` and controls) with `_`, replaces trailing dots/spaces with `_` on
     Windows, prefixes reserved device names (`CON`, `PRN`, `AUX`, `NUL`, `COM1-9`, `LPT1-9`) with `_`
     (`CorrectUnsupportedName`), and replaces an empty final name with `_`.
     So in normal (relative) mode `..\evil.txt` becomes `evil.txt` under the destination, `a/../../evil.txt`
     becomes `a\evil.txt`, `/evil.txt` becomes `evil.txt`, and `C:\evil.txt` becomes `C_\evil.txt`. These are
     contained, not rejected.
   - `ExtractingFilePath.h` states that `Get_Correct_FsFile_Name` replaces unsupported characters and `.`/`..`/
     empty names; the implementation is in `ExtractingFilePath.cpp`.
   - Full-path extraction is opt-in through the CLI switch `-spf` (`ArchiveCommandLine.cpp` sets
     `kAbsPaths`; `-spf2` uses `kFullPaths`). With `kAbsPaths`, `Correct_FsPath` preserves the drive/UNC path
     and converts `c:name` to `c:\name`, allowing entries to be written outside the extraction folder.
     `Extract.cpp` has a comment that `GetCorrectFullFsPath` does not accept `..` (`-spf` must be used only
     deliberately).
   - **Links**: 7-Zip's UI creates symbolic links/hard links only if `kpidSymLink`/`kpidHardLink` says so and
     the OS permits it (needs symlink privilege or Developer Mode for symlinks on Windows; hard links need
     write access). Before creating a link, `ArchiveExtractCallback.cpp` (`SetLink2`,
     `C_link_LevelsInfo::Parse`, `IsSafePath`, `CheckLinkPath_in_FS`) checks that the target is relative (unless
     hard link/absolute link rules), that no prefix of the path goes above the extraction root, that the final
     level is positive, and that a link created by an earlier entry does not redirect it outside. Dangerous
     links are skipped with messages "Dangerous link path was ignored" or "Dangerous link via another link was
     ignored". Default `SymLinks_DangerousLevel` is 5 (`ArchiveExtractCallback.h`); the CLI `-snld` switch can
     raise/lower it (`ArchiveCommandLine.cpp`; `DOC/src-history.txt` 25.01 documents `-snld20` bypassing the
     default security checks after CVE-2025-55188). Volume names requested through
     `IArchiveOpenVolumeCallback::GetStream` are checked with `IsSafePath` and wildcard rejection in
     `ArchiveOpenCallback.cpp`.
   - Even in UI extraction, temporary files extracted and then replaced/renamed by 7-Zip require care; for
     Conqueror the spec requires checking destination containment **before and during** writes. A prefix check
     on the string is not enough when an earlier entry created a junction/symlink, so `arc_path_inside` (open
     deepest existing parent handle, compare final path by handle) is needed. `7z.dll` does not do this for the
     host.

## License and notices

- `DOC/License.txt` (source package) and the site's <https://www.7-zip.org/license.txt> (both define 7-Zip's
  distribution terms; the site text names `7z.dll` explicitly) list:
  - **GNU LGPL 2.1 or later** for most of 7-Zip, including most of `7z.dll`. Full license text is
    `DOC/copying.txt`.
  - **GNU LGPL with the unRAR license restriction** for `CPP/7zip/Compress/Rar*` files (the RAR decompression
    engine). `DOC/License.txt` and `DOC/unRarLicense.txt` reproduce the restriction: the unRAR sources may be
    used in any software to handle RAR archives free of charge, but may not be used to recreate the proprietary
    RAR compression algorithm or develop a RAR-compatible archiver. Distribution of modified unRAR sources
    requires that statement in the documentation and source comments.
  - **BSD 3-clause** for `CPP/7zip/Compress/LzfseDecoder.cpp` (LZFSE, Apple) and `C/ZstdDec.c` (Zstd reference
    code, Facebook) and **BSD 2-clause** for `C/Xxh64.c` (XXH64, Yann Collet); copyright notices and license text
    are in `DOC/License.txt`. Binary redistribution must reproduce that copyright/license information.
  - Some files are public domain where their source says so; LZMA SDK files are public domain per
    `DOC/readme.txt` ("LZMA SDK").
- **Notice files to ship** with `7z.dll` in the installer: `DOC/License.txt` (rename/keep as the 7-Zip license
  notice), `DOC/copying.txt` (LGPL 2.1 text), `DOC/unRarLicense.txt` (because the full `Format7zF` build includes
  RAR code), and `DOC/readme.txt` (copyright and build/version notes). The site license says binary
  redistributions must reproduce the related license information from `License.txt`.
- **Source offer (LGPL 2.1)**: the LGPL requires providing the corresponding source of the LGPL-covered library
  (and any modifications) or a written offer, plus the materials needed to relink. For a pinned, unmodified
  `7z.dll` that means at least the pinned `7z2606` source package (and a way to reproduce the DLL: the makefile,
  toolchain requirements, any patch/script applied). This needs an explicit distribution arrangement and owner
  review; it is not legal advice and must be checked before shipping. Do not strip the license files from the
  installer.
- If a future build excludes RAR code (`DISABLE_RAR=1` in `DOC/readme.txt`; the docs mention it in the
  `makefile.gcc` section, not confirmed for the MSVC makefile), the unRAR restriction can be dropped, but then
  RAR extraction is gone and the capability table must say so. With `DISABLE_RAR_COMPRESS=1`, RAR archives can
  still be listed and uncompressed entries extracted but compressed RAR data cannot be decoded
  (`DOC/readme.txt`). The spec asks for RAR extraction, so the default full build (with `unRarLicense.txt`) is
  the practical choice.

## Split volumes

- **Reading `.001` split archives**: `SplitHandler.cpp` registers format `"Split"`, extension `"001"`, id `0xEA`,
  input only (`REGISTER_ARC_I_NO_SIG`). On `Open` it queries `IArchiveOpenVolumeCallback` for `kpidName`, parses
  the `.001`/`.002` sequence and requests each next volume with `GetStream(name, &inStream)`; it exposes one
  item whose path is the base archive name (for example `archive.7z`) and concatenates the volume streams.
  7-Zip's UI then opens the nested 7z/tar inside. The host must handle the nested archive step itself or open
  the `.001` and re-open the inner stream as its real format. Tested with the 26.06 CLI: `7za l s.7z.001`
  correctly lists the inner `rand.bin`, and removing `s.7z.002` makes `7za t s.7z.001` fail with
  `Open ERROR: Cannot open the file as [7z] archive` / `Unexpected end of archive` (exit 2). ZIP and RAR handlers
  also use `IArchiveOpenVolumeCallback` for their own split/volume formats (`ZipIn.cpp`, `RarHandler.cpp`,
  `Rar5Handler.cpp`); other handlers read a single stream.
- **Writing split volumes**: use `IArchiveUpdateCallback2` (`GetVolumeSize`, `GetVolumeStream`) for the output
  volume streams (see `Client7z.cpp` lines ~760-795; `Update.cpp` handles `VolumesSizes`). With `-v5m`, 26.06
  writes `archive.7z.001`, `.002`, ... (tested with the CLI: a 6 MB incompressible file made `.001`, `.002`
  and `.003` for `-v2m`). Old-style names can be requested with `-vn` (`src-history.txt`, 21.02-ish entry:
  "old style volume names scheme (-vn) and names *.001, *.002, ...").
- The host must stage all volumes together and verify before publishing (spec). Missing or truncated volumes cause
  `Open` or extraction errors; no partial output should be published.

## Things not confirmed here

- The download page did not publish a checksum for `7z2606-src.tar.xz`; the SHA-256 above is of the file fetched
  on 2026-12-16 from the GitHub release link. Verify against an independent source before pinning it in build
  scripts.
- I did not compile `7z.dll` in this research pass. The build commands and outputs above come from
  `DOC/readme.txt`, the bundle makefiles, `CPP/Build.mak` and `CPP/7zip/*.mak`; the exact MSVC warning/behavior of
  a fresh `Format7zF` build (`nmake PLATFORM=x64`) still needs to be recorded when the build is added to CMake.
- The exact behavior of `DISABLE_RAR`/`DISABLE_RAR_COMPRESS` under the MSVC `nmake` build is not documented in
  `DOC/readme.txt` (the flags are described under the GCC section); test it if the RAR-free build is considered.
- The 7z wrong-password result is not one uniform code across handlers: ZIP uses
  `NExtract::NOperationResult::kWrongPassword`, 7z data failures surface through decoder/CRC failure
  (`kDataError` path), and encrypted headers fail `Open`. The host needs one UI path for "password is wrong" that
  covers these cases and offers to try again.
- Legal compliance details (exact source-offer wording and where to place notices) are not legal advice and
  need owner/license review before shipping.
