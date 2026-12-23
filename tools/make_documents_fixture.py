"""Make a disposable folder of synthetic documents for full-text search tests.

Usage:
    python tools/make_documents_fixture.py <out_folder> [--count 1000] [--seed 1]

The script stops with exit code 1 if <out_folder> exists and is not empty.
The same count and seed give the same files.

Mix by count: 40% pdf, 25% docx, 10% xlsx, 10% pptx, 5% odt, 5% ods, 5% odp.
The files go into 20 subfolders. Some subfolders are two levels below a top folder.

Marker words for measurements. Each document has an index from 0 to count - 1.
The file name ends with this index.
  * Each document contains the token docmark<NNNN> (NNNN = the 4-digit index)
    exactly one time, near the middle of its text.
  * Each document with index % 10 == 0 also contains the phrase
    "quarterly lighthouse budget" exactly one time, in one sentence.
  * The token and the phrase are never split between XML runs.
    In a PDF, the phrase is on one line.
  * The word list does not contain "quarterly", "lighthouse" or "budget",
    so the phrase cannot occur by chance.
"""

import argparse
import math
import os
import random
import sys
import zipfile
import zlib

PHRASE = "quarterly lighthouse budget"

WORDS = """
able about above accept across act add admit afraid after again against age ago agree
ahead air allow almost alone along already also always among amount angle animal answer
appear apple area arm around arrive art ask attack aunt autumn avoid away baby back bad
bag ball band bank base basket bath beach bear beat beautiful because become bed before
begin behind believe bell below beside best better between big bird bite black blade
blanket block blood blow blue board boat body bone book border born borrow both bottle
bottom bowl box boy branch brave bread break breakfast breathe brick bridge brief bright
bring broad brother brown brush build burn bus business busy butter button buy cake call
calm camera camp can candle cap captain car card care careful carry case cat catch cause
center certain chain chair chalk chance change chart cheap check cheese chest chicken
chief child choice choose church circle city claim class clean clear clever climb clock
close cloth cloud coach coal coast coat coffee coin cold collect color come comfort
common company compare complete computer condition contain continue control cook cool
copper copy corn corner correct cost cotton count country course cover crack crash cream
credit crop cross crowd crown cruel crush cry cup cupboard curve custom cut cycle damage
dance danger dark date daughter day dead deal dear death debate decide deep deer degree
deliver demand depend describe desert design desk detail develop device diamond diary
differ dinner direct dirty discover dish distance divide doctor dog door double doubt
down draft drag draw dream dress drink drive drop dry duck during dust duty each eager
ear early earn earth east easy eat edge effect effort egg eight either elect electric
empty end enemy energy engine enjoy enough enter equal escape even evening event ever
every exact example except excite exercise expect expense expert explain extra eye face
fact fail fair fall false family famous fan far farm fashion fast fat father fault favor
fear feast feather feed feel fellow fence festival fever few field fight figure fill film
final find fine finger finish fire firm first fish fit five fix flag flame flat flavor
flight float flood floor flour flow flower fly fold follow food foot force forest forget
fork form forward found four frame free fresh friend frog from front fruit fuel full fun
future gain game garden gas gate gather general gentle gift girl give glad glass glove go
goat gold good govern grain grand grass gray great green greet ground group grow guard
guess guest guide habit hair half hall hammer hand handle hang happen happy harbor hard
harm hat hate have head health hear heart heat heavy height help here hide high hill hire
history hit hobby hold hole holiday hollow home honest honey hook hope horn horse
hospital hot hotel hour house how huge human humble hunt hurry hurt husband ice idea
""".split()

DIRECTORY_TOPS = 12
DIRECTORY_SECOND = 6
DIRECTORY_THIRD = 2

MIX = (("pdf", 40), ("docx", 25), ("xlsx", 10), ("pptx", 10),
       ("odt", 5), ("ods", 5), ("odp", 5))

XML_HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'


# Text

def log_uniform(rng, low, high):
    value = math.exp(rng.uniform(math.log(low), math.log(high)))
    return max(low, min(high, int(round(value))))


def sentence(rng, extras=()):
    """Return the words of one sentence. Each extra stays one item."""
    words = rng.choices(WORDS, k=rng.randint(6, 18) - sum(len(e.split()) for e in extras))
    for extra in extras:
        words.insert(rng.randint(1, len(words)), extra)
    words[0] = words[0][0].upper() + words[0][1:]
    words[-1] += "."
    return words


def paragraph(rng, extras=()):
    """Return the items of one paragraph. The extras go into one sentence."""
    count = rng.randint(2, 6)
    marked = rng.randrange(count)
    items = []
    for i in range(count):
        items.extend(sentence(rng, extras if i == marked else ()))
    return items


def title(rng):
    return " ".join(rng.choices(WORDS, k=rng.randint(2, 5))).capitalize()


def markers(index):
    found = ["docmark%04d" % index]
    if index % 10 == 0:
        found.append(PHRASE)
    return tuple(found)


def split_runs(rng, items):
    """Split a paragraph into 1 to 3 text runs, only between items."""
    cuts = []
    if len(items) > 4 and rng.random() < 0.4:
        cuts = sorted(rng.sample(range(1, len(items)), rng.randint(1, 2)))
    bounds = [0] + cuts + [len(items)]
    runs = [" ".join(items[a:b]) for a, b in zip(bounds, bounds[1:])]
    return [run + " " for run in runs[:-1]] + [runs[-1]]


# Containers

def write_zip(path, parts):
    """Write the parts in order. A fixed time keeps the bytes the same."""
    with zipfile.ZipFile(path, "w") as archive:
        for name, data in parts:
            info = zipfile.ZipInfo(name, date_time=(2020, 1, 1, 0, 0, 0))
            info.compress_type = (zipfile.ZIP_STORED if name == "mimetype"
                                  else zipfile.ZIP_DEFLATED)
            info.create_system = 0
            archive.writestr(info, data.encode("utf-8"))


# Office Open XML

OOXML = "application/vnd.openxmlformats-officedocument."
REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
PKG_REL = "http://schemas.openxmlformats.org/package/2006/relationships"
NS_W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
NS_S = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
NS_P = "http://schemas.openxmlformats.org/presentationml/2006/main"
NS_A = "http://schemas.openxmlformats.org/drawingml/2006/main"


def content_types(overrides):
    body = "".join('<Override PartName="/%s" ContentType="%s%s+xml"/>' % (name, OOXML, kind)
                   for name, kind in overrides)
    return (XML_HEAD +
            '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
            '<Default Extension="rels" ContentType='
            '"application/vnd.openxmlformats-package.relationships+xml"/>'
            '<Default Extension="xml" ContentType="application/xml"/>' + body + "</Types>")


def relationships(entries):
    """Each entry is (type, target). The ids are rId1, rId2 and so on."""
    body = "".join('<Relationship Id="rId%d" Type="%s/%s" Target="%s"/>' % (i, REL, kind, target)
                   for i, (kind, target) in enumerate(entries, 1))
    return XML_HEAD + '<Relationships xmlns="%s">%s</Relationships>' % (PKG_REL, body)


def make_docx(path, rng, index):
    count = log_uniform(rng, 5, 150)
    body = []
    for i in range(count):
        items = paragraph(rng, markers(index) if i == count // 2 else ())
        runs = "".join('<w:r><w:t xml:space="preserve">%s</w:t></w:r>' % run
                       for run in split_runs(rng, items))
        body.append("<w:p>%s</w:p>" % runs)
    document = XML_HEAD + '<w:document xmlns:w="%s"><w:body>%s<w:sectPr/></w:body></w:document>' % (
        NS_W, "".join(body))
    write_zip(path, [
        ("[Content_Types].xml", content_types(
            [("word/document.xml", "wordprocessingml.document.main")])),
        ("_rels/.rels", relationships([("officeDocument", "word/document.xml")])),
        ("word/document.xml", document),
        ("word/_rels/document.xml.rels", relationships([])),
    ])


def table_rows(rng, index, sheet_count, max_rows):
    """Make the cells of each sheet. A str is text and an int or float is a number."""
    sheets = []
    for number in range(sheet_count):
        rows = []
        for _ in range(log_uniform(rng, 20, max_rows)):
            rows.append([
                " ".join(rng.choices(WORDS, k=2)),
                rng.choice(WORDS),
                rng.randint(1, 100000),
                round(rng.uniform(0, 10000), 2),
                " ".join(rng.choices(WORDS, k=rng.randint(1, 4))),
                rng.randint(0, 999),
            ])
        sheets.append(("%s %d" % (rng.choice(WORDS).capitalize(), number + 1), rows))
    rows = sheets[sheet_count // 2][1]
    rows[len(rows) // 2][4] = " ".join(sentence(rng, markers(index)))
    return sheets


def make_xlsx(path, rng, index):
    sheets = table_rows(rng, index, rng.randint(1, 4), 2000)
    strings = {}
    uses = 0
    parts = []
    for number, (_, rows) in enumerate(sheets, 1):
        out = []
        for r, row in enumerate(rows, 1):
            cells = []
            for column, value in zip("ABCDEF", row):
                if isinstance(value, str):
                    slot = strings.setdefault(value, len(strings))
                    uses += 1
                    cells.append('<c r="%s%d" t="s"><v>%d</v></c>' % (column, r, slot))
                else:
                    cells.append('<c r="%s%d"><v>%s</v></c>' % (column, r, value))
            out.append('<row r="%d">%s</row>' % (r, "".join(cells)))
        parts.append(("xl/worksheets/sheet%d.xml" % number,
                      XML_HEAD + '<worksheet xmlns="%s"><sheetData>%s</sheetData></worksheet>'
                      % (NS_S, "".join(out))))
    shared = XML_HEAD + '<sst xmlns="%s" count="%d" uniqueCount="%d">%s</sst>' % (
        NS_S, uses, len(strings), "".join("<si><t>%s</t></si>" % s for s in strings))
    workbook = XML_HEAD + '<workbook xmlns="%s" xmlns:r="%s"><sheets>%s</sheets></workbook>' % (
        NS_S, REL, "".join('<sheet name="%s" sheetId="%d" r:id="rId%d"/>' % (name, i, i)
                           for i, (name, _) in enumerate(sheets, 1)))
    overrides = [("xl/workbook.xml", "spreadsheetml.sheet.main"),
                 ("xl/sharedStrings.xml", "spreadsheetml.sharedStrings")]
    overrides += [(name, "spreadsheetml.worksheet") for name, _ in parts]
    rels = [("worksheet", "worksheets/sheet%d.xml" % i) for i in range(1, len(sheets) + 1)]
    rels.append(("sharedStrings", "sharedStrings.xml"))
    write_zip(path, [
        ("[Content_Types].xml", content_types(overrides)),
        ("_rels/.rels", relationships([("officeDocument", "xl/workbook.xml")])),
        ("xl/workbook.xml", workbook),
        ("xl/_rels/workbook.xml.rels", relationships(rels)),
    ] + parts + [("xl/sharedStrings.xml", shared)])


def slide_texts(rng, index):
    """Return (title, bullets, notes or None) for each slide."""
    count = rng.randint(5, 40)
    slides = []
    for i in range(count):
        bullets = [" ".join(sentence(rng)) for _ in range(rng.randint(3, 6))]
        if i == count // 2:
            bullets[len(bullets) // 2] = " ".join(sentence(rng, markers(index)))
        notes = " ".join(paragraph(rng)) if rng.random() < 0.3 else None
        slides.append((title(rng), bullets, notes))
    return slides


def shape(number, name, placeholder, lines):
    text = "".join("<a:p><a:r><a:t>%s</a:t></a:r></a:p>" % line for line in lines)
    return ('<p:sp><p:nvSpPr><p:cNvPr id="%d" name="%s"/><p:cNvSpPr/>'
            '<p:nvPr><p:ph %s/></p:nvPr></p:nvSpPr><p:spPr/>'
            '<p:txBody><a:bodyPr/><a:lstStyle/>%s</p:txBody></p:sp>'
            % (number, name, placeholder, text))


def slide_xml(tag, shapes):
    return (XML_HEAD + '<p:%s xmlns:p="%s" xmlns:a="%s" xmlns:r="%s"><p:cSld><p:spTree>'
            '<p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>'
            '<p:grpSpPr/>%s</p:spTree></p:cSld></p:%s>' % (tag, NS_P, NS_A, REL, shapes, tag))


def make_pptx(path, rng, index):
    # The package has no slide master, slide layout, notes master or theme.
    # Text parsers do not need them. PowerPoint can refuse to open such a file.
    slides = slide_texts(rng, index)
    overrides = [("ppt/presentation.xml", "presentationml.presentation.main")]
    parts = []
    for number, (heading, bullets, notes) in enumerate(slides, 1):
        name = "ppt/slides/slide%d.xml" % number
        overrides.append((name, "presentationml.slide"))
        parts.append((name, slide_xml("sld", shape(2, "Title", 'type="title"', [heading]) +
                                      shape(3, "Content", 'idx="1"', bullets))))
        links = []
        if notes:
            note_name = "ppt/notesSlides/notesSlide%d.xml" % number
            overrides.append((note_name, "presentationml.notesSlide"))
            links.append(("notesSlide", "../notesSlides/notesSlide%d.xml" % number))
            parts.append((note_name,
                          slide_xml("notes", shape(2, "Notes", 'type="body" idx="1"', [notes]))))
            parts.append(("ppt/notesSlides/_rels/notesSlide%d.xml.rels" % number,
                          relationships([("slide", "../slides/slide%d.xml" % number)])))
        parts.append(("ppt/slides/_rels/slide%d.xml.rels" % number, relationships(links)))
    ids = "".join('<p:sldId id="%d" r:id="rId%d"/>' % (255 + i, i)
                  for i in range(1, len(slides) + 1))
    presentation = (XML_HEAD + '<p:presentation xmlns:p="%s" xmlns:a="%s" xmlns:r="%s">'
                    '<p:sldIdLst>%s</p:sldIdLst><p:sldSz cx="12192000" cy="6858000"/>'
                    '<p:notesSz cx="6858000" cy="9144000"/></p:presentation>'
                    % (NS_P, NS_A, REL, ids))
    write_zip(path, [
        ("[Content_Types].xml", content_types(overrides)),
        ("_rels/.rels", relationships([("officeDocument", "ppt/presentation.xml")])),
        ("ppt/presentation.xml", presentation),
        ("ppt/_rels/presentation.xml.rels", relationships(
            [("slide", "slides/slide%d.xml" % i) for i in range(1, len(slides) + 1)])),
    ] + parts)


# OpenDocument

ODF_NS = " ".join(
    'xmlns:%s="urn:oasis:names:tc:opendocument:xmlns:%s:1.0"' % pair for pair in (
        ("office", "office"), ("text", "text"), ("table", "table"), ("draw", "drawing"),
        ("presentation", "presentation"), ("svg", "svg-compatible")))


def write_odf(path, kind, body_tag, body):
    mimetype = "application/vnd.oasis.opendocument." + kind
    content = (XML_HEAD + '<office:document-content %s office:version="1.2"><office:body>'
               '<office:%s>%s</office:%s></office:body></office:document-content>'
               % (ODF_NS, body_tag, body, body_tag))
    manifest = (XML_HEAD + '<manifest:manifest xmlns:manifest='
                '"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.2">'
                '<manifest:file-entry manifest:full-path="/" manifest:media-type="%s"/>'
                '<manifest:file-entry manifest:full-path="content.xml" '
                'manifest:media-type="text/xml"/></manifest:manifest>' % mimetype)
    write_zip(path, [("mimetype", mimetype), ("META-INF/manifest.xml", manifest),
                     ("content.xml", content)])


def make_odt(path, rng, index):
    count = log_uniform(rng, 5, 150)
    body = []
    for i in range(count):
        runs = split_runs(rng, paragraph(rng, markers(index) if i == count // 2 else ()))
        spans = "".join("<text:span>%s</text:span>" % run for run in runs[1:])
        body.append("<text:p>%s%s</text:p>" % (runs[0], spans))
    write_odf(path, "text", "text", "".join(body))


def make_ods(path, rng, index):
    body = []
    for name, rows in table_rows(rng, index, rng.randint(1, 4), 500):
        out = []
        for row in rows:
            cells = []
            for value in row:
                if isinstance(value, str):
                    cells.append('<table:table-cell office:value-type="string">'
                                 '<text:p>%s</text:p></table:table-cell>' % value)
                else:
                    cells.append('<table:table-cell office:value-type="float" office:value="%s">'
                                 '<text:p>%s</text:p></table:table-cell>' % (value, value))
            out.append("<table:table-row>%s</table:table-row>" % "".join(cells))
        body.append('<table:table table:name="%s"><table:table-column '
                    'table:number-columns-repeated="6"/>%s</table:table>' % (name, "".join(out)))
    write_odf(path, "spreadsheet", "spreadsheet", "".join(body))


def odp_frame(role, y, height, lines):
    return ('<draw:frame presentation:class="%s" svg:x="2cm" svg:y="%dcm" svg:width="24cm" '
            'svg:height="%dcm"><draw:text-box>%s</draw:text-box></draw:frame>'
            % (role, y, height, "".join("<text:p>%s</text:p>" % line for line in lines)))


def make_odp(path, rng, index):
    body = []
    for number, (heading, bullets, _) in enumerate(slide_texts(rng, index), 1):
        body.append('<draw:page draw:name="page%d">%s%s</draw:page>' % (
            number, odp_frame("title", 1, 3, [heading]), odp_frame("outline", 5, 12, bullets)))
    write_odf(path, "presentation", "presentation", "".join(body))


# PDF

def wrap(items, width=90):
    lines = [items[0]]
    for item in items[1:]:
        if len(lines[-1]) + 1 + len(item) <= width:
            lines[-1] += " " + item
        else:
            lines.append(item)
    return lines


def make_pdf(path, rng, index):
    pages = log_uniform(rng, 1, 60)
    target = pages * 40
    lines = []
    marked = False
    while len(lines) < target:
        extras = ()
        if not marked and len(lines) >= target // 2:
            extras, marked = markers(index), True
        lines.extend(wrap(paragraph(rng, extras)))
        lines.append("")
    del lines[target:]

    # Objects: 1 catalog, 2 page tree, 3 font, then a page and its stream.
    kids = " ".join("%d 0 R" % (4 + 2 * p) for p in range(pages))
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        ("<< /Type /Pages /Kids [%s] /Count %d >>" % (kids, pages)).encode("ascii"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
    ]
    for p in range(pages):
        objects.append(("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                        "/Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>"
                        % (5 + 2 * p)).encode("ascii"))
        text = " T*\n".join("(%s) Tj" % line for line in lines[p * 40:(p + 1) * 40])
        stream = zlib.compress(("BT\n/F1 10 Tf\n18 TL\n50 790 Td\n%s\nET" % text).encode("cp1252"))
        objects.append(b"<< /Length %d /Filter /FlateDecode >>\nstream\n%s\nendstream"
                       % (len(stream), stream))

    data = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = []
    for number, obj in enumerate(objects, 1):
        offsets.append(len(data))
        data += b"%d 0 obj\n%s\nendobj\n" % (number, obj)
    xref = len(data)
    data += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    for offset in offsets:
        data += b"%010d 00000 n \n" % offset
    data += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (
        len(objects) + 1, xref)
    with open(path, "wb") as file:
        file.write(data)


# Folder

MAKERS = {"pdf": make_pdf, "docx": make_docx, "xlsx": make_xlsx, "pptx": make_pptx,
          "odt": make_odt, "ods": make_ods, "odp": make_odp}


def type_counts(count):
    """Divide count by the mix. The largest remainders get the files that are left."""
    counts = {kind: count * share // 100 for kind, share in MIX}
    rest = count - sum(counts.values())
    for kind, _ in sorted(MIX, key=lambda m: -(count * m[1] % 100))[:rest]:
        counts[kind] += 1
    return counts


def folder_names(rng):
    total = DIRECTORY_TOPS + DIRECTORY_SECOND + DIRECTORY_THIRD
    names = rng.sample(WORDS, total)
    tops = names[:DIRECTORY_TOPS]
    second = [os.path.join(tops[i], name) for i, name in
              enumerate(names[DIRECTORY_TOPS:DIRECTORY_TOPS + DIRECTORY_SECOND])]
    third = [os.path.join(second[i], name) for i, name in
             enumerate(names[DIRECTORY_TOPS + DIRECTORY_SECOND:])]
    return tops + second + third


def main():
    parser = argparse.ArgumentParser(description="Make synthetic documents for search tests.")
    parser.add_argument("out_folder")
    parser.add_argument("--count", type=int, default=1000)
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    if not 1 <= args.count <= 10000:
        sys.exit("--count must be from 1 to 10000.")
    out = args.out_folder
    if os.path.exists(out) and (not os.path.isdir(out) or os.listdir(out)):
        sys.exit("The output folder exists and is not empty: %s" % out)

    rng = random.Random("%d:layout" % args.seed)
    counts = type_counts(args.count)
    kinds = [kind for kind, _ in MIX for _ in range(counts[kind])]
    rng.shuffle(kinds)
    folders = folder_names(rng)
    for folder in folders:
        os.makedirs(os.path.join(out, folder), exist_ok=True)

    total = 0
    for index, kind in enumerate(kinds):
        # Each document has its own generator.
        doc_rng = random.Random("%d:%d" % (args.seed, index))
        name = "%s_%s_%04d.%s" % (doc_rng.choice(WORDS), doc_rng.choice(WORDS), index, kind)
        path = os.path.join(out, doc_rng.choice(folders), name)
        MAKERS[kind](path, doc_rng, index)
        total += os.path.getsize(path)

    print("%s; %d bytes in total; %d files with the phrase" % (
        ", ".join("%s %d" % (kind, counts[kind]) for kind, _ in MIX),
        total, len(range(0, args.count, 10))))


if __name__ == "__main__":
    main()
