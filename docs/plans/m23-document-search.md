# M23: text search in documents

Content search finds text in PDF, Office (docx, xlsx, pptx and their macro and template forms) and OpenDocument
(odt, ods, odp) files. This plan has the design and its decisions.

## 1. The state before this change

- Content search runs one `rg.exe` over the folder. `rg` reads the bytes of a document. It finds nothing in a ZIP
  package or in the compressed streams of a PDF.
- `ConquerorDoc.exe` has the isolation that this feature needs: one job object, two private pipes and no window. It
  gives one picture of a PDF page, or an excerpt of 2 KB. It has no full text, no page numbers and no limits for memory.
- Thus this change adds a second mode to `ConquerorDoc.exe` and keeps the preview mode as it is.

## 2. The parts

| Part | File | Job |
|---|---|---|
| Text mode of the helper | `src/doc_text.c`, `src/doc_text.h` | Reads one document after another and sends the text |
| PDF text | `src/plat/win/apps/doc_pdf.c` | The text of each page, through PDFium |
| Documents of a search | `src/docsearch.c`, `src/docsearch.h` | Helpers, limits, one `rg` on a pipe, results |
| Text cache | `src/doccache.c`, `src/doccache.h` | `doctext.db` in the state folder |
| Reader of `rg --json` | `src/rgline.c`, `src/rgline.h` | Moved out of `src/fs.c`, because two callers use it now |
| Content search | `src/fs.c` | The walk finds the documents and adds the results to one list |

### 2.1 The flow of one search

1. The walk of the content search finds the documents by extension. It reads names, sizes and dates only.
2. The `rg` for text files gets one ignore line for each document extension, so no file has two results.
3. A maximum of four threads take the documents. Each thread asks the cache first. On a miss, it sends the path to its own
   `ConquerorDoc.exe`. A search that finds all text in the cache starts no helper.
4. The text goes to the standard input of one `rg`. Thus the words, the capital letters and the regular expressions
   have the same rules for documents and for text files, and no text goes into a temporary file.
5. After each document, Conqueror writes a mark line. `rg` also searches for the mark, so its output tells when a
   document is complete. The result then goes into the list, while the search continues.

### 2.2 The text format

The text is UTF-8 lines. A line that starts with the byte 0x01 is a mark: `P<number>` is a page, `S<number>` is a slide
and `T<name>` is a sheet. Conqueror removes all other control characters from the reply of the helper, so a document can
not make a mark. One line is one paragraph, one row of a sheet, or some sentences of a PDF page.

- A PDF keeps the lines of the paper. Conqueror joins them, so a phrase that continues on the next line is found.
- A no-break space becomes a space, a soft hyphen is removed, and curly quotes become straight quotes in the text and
  in the words that you search. Thus "don't" finds the text that Word writes.

## 3. The limits

| Limit | Value | Where | Effect |
|---|---|---|---|
| Time for one document, soft | 8 s | Helper, between pages and parts | The search uses the text up to there |
| Time for one document, hard | 15 s (60 s for an online-only file) | Conqueror | The helper ends, and a new one continues with the next file |
| Memory of a helper | 512 MB | Job object (Windows), `RLIMIT_DATA` (Linux) | The helper ends, and a new one continues |
| Text of one document | 8 MB | Helper, and again in Conqueror | The search uses the first 8 MB |
| Unpacked XML of one document | 256 MB | Helper | The search uses the text up to there. A ZIP bomb stops here |
| Items in one package | 65,535 | Helper | The document counts as not read |
| Child processes of a helper | 0 | Job object (Windows) | A helper can not start a program |

The unpacker works in blocks of 64 KB and keeps no unpacked file in memory. The one exception is the table of shared
strings of a workbook, with a limit of 64 MB.

The status line tells how many documents could not be read completely. This count has damaged, encrypted and too
large documents, and documents that stopped a helper. A PDF without text (a scan) is not in this count and gives no result.

"Stop" is the end of the search: Esc, a new search or a closed tab. Conqueror then ends the helpers and `rg` at once.

## 4. The cache

- **Place.** `doctext.db` in the state folder (`%LOCALAPPDATA%\Conqueror`, the portable data folder, or the cache folder
  of Linux). It is not in `state.db`, so the text has no copy in a backup of the state, and it can be removed alone.
- **Contents.** The full path, the size, the date and the text of each document that a search read. A different size or
  date makes the text invalid. A result without text (damaged, encrypted) is also kept. A document that needed too much
  time gets a new try after one day.
- **Privacy.** The text is not encrypted. The folder has the permissions of the user profile, as the documents have.
  A different user of this PC can not read it, but an administrator can. Conqueror does not send it to the network.
- **What it does not keep.** Files that Windows encrypts (EFS) and files on removable drives. Their text must not stay
  on this PC in a readable form.
- **Size.** 256 MB. At the limit, Conqueror removes the texts with the oldest use until 80% stays. Text that a search used today
  stays, and then new text does not go in. Text without use for 90 days is also removed.
- **Removed documents.** A complete search of a folder removes the text of documents that are not in the folder now.
- **Clear.** "Clear document text" in the Clear history sheet deletes the file. When a second window has the file open,
  Conqueror removes the text from it, and SQLite overwrites the removed text with zeros (`secure_delete`).
- **Off.** Settings > Search has a switch. When you turn it off, Conqueror deletes the file.

## 5. Decisions

1. Text search in documents is on by default. A person who searches in files expects the documents, and the work starts
   only with a content search.
2. The cache is on by default. Without it, each search reads all documents again. The switch and the clear row are the
   control for private documents.
3. `rg` searches the text, and not PCRE2 in the process. One set of rules for all files is more important than one
   process less.
4. A DOCX or ODT result shows no page, because the format does not store pages. A program must calculate the layout to know them.
5. A cell gives its stored value, with one exception. A date is a number in the file, and the number format of the cell
   style says that it is a date. The text then has the date as the sheet shows it. The names of months and days are
   English, and the built-in format 14 is the short date of the user. An ODS file already stores the text of each date.
6. Old formats (doc, xls, ppt) and RTF are not part of this change.
7. When `ConquerorDoc.exe` is missing (Windows on ARM), `rg` searches the documents as before, and the switch in
   Settings has no function and tells this.
8. The switch for online-only files of the content search also decides for documents.

## 6. Tests

`tests/test_docsearch.c` makes its files under %TEMP%: each format, the place of a match, a damaged file, an encrypted
PDF, an encrypted Office file, a ZIP bomb, a limit of time, a stop, the cache (second search, changed file, removed file,
clear, off, size) and a helper that ends.
`tools/make_documents_fixture.py` makes about 1,000 documents for the measurement, and `test_docsearch --bench <folder>
<text>` measures the first and the second search.

## 7. Measured

One PC with Windows 11 and an SSD, Release build, 1,000 made documents (22 MB: 400 PDF, 250 DOCX, 100 XLSX, 100 PPTX,
150 OpenDocument), a phrase with 100 results, three runs, files in the disk cache of Windows:

| Search | First result | All results |
|---|---|---|
| First, fills the cache | 227 to 235 ms | 1.66 to 1.70 s |
| Second, from the cache | 129 to 133 ms | 0.13 s |
| Without a cache | 210 to 232 ms | 1.6 s (3.1 s in the first run) |

The cache file has 27.8 MB. On the same PC under load from other builds, the first search took 2.7 s and the second 0.3 s.
A search for one letter that is in all documents takes 3 to 4 s from the cache, because `rg` reports each match.
