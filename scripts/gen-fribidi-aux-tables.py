"""Generate FriBidi's remaining lookup tables for the OHOS port.

## Why tables are generated here at all

See `gen-fribidi-bidi-table.py` for the full story.  Short version: FriBidi's release archive
does not ship its generated tables, upstream builds them with *host* C programs in `gen.tab/`, and
this machine has no host C compiler at all -- the OHOS SDK's clang cannot even find `stdio.h` for a
host target.  So the data sources (all present in the tree) are turned into the same tables by
Python.

The generators' outputs are `FRIBIDI_GET_*` macros; the packing upstream applies is a size
optimisation, not part of the meaning, so a plain table answers the same question with the same
values.

## The files, and what each one is

Every one of these was read out of the matching `gen.tab/gen-*.c` and its call site in `lib/`,
because the macro name, the argument count and the value encoding all have to match exactly --
a table that compiles but encodes a different meaning is the worst possible outcome.

| file | macro | returns |
|---|---|---|
| `joining-type.tab.i` | `FRIBIDI_GET_JOINING_TYPE(ch)` | `FriBidiJoiningType` |
| `mirroring.tab.i` | `FRIBIDI_GET_MIRRORING(ch)` | the mirrored character, or `ch` |
| `brackets.tab.i` | `FRIBIDI_GET_BRACKETS(ch)` | the bracket id, 0 for none |
| `brackets-type.tab.i` | `FRIBIDI_GET_BRACKET_TYPE(ch)` | 0 none, 1 opening, 2 closing |

`arabic-shaping.tab.i` is *not* written by this script.  The `arabic_shaping` function below was
written when this script was expected to produce it too; it is left in place rather than deleted so
that the Arabic shaping work can call it, but `main` does not, because two writers for the same
generated file would silently clobber each other.

## What is deliberately strict

Unknown classes, tags and malformed lines raise rather than falling back to a default.  A table
that silently defaults is a table that *looks* right: unassigned codepoints would all come out with
one value and the failure would only appear as "some languages reorder wrong" at render time.  The
three bugs hit while writing the bidi table (see the sister script) all announced themselves
because of this strictness.  Two more were hit while writing these four, and both were of the same
kind -- a rule in the data file's own header read too narrowly:

  * ArabicShaping.txt's unlisted-codepoint rule is `Mn, Me or Cf`, not `Mn or Me`, and the bidi
    controls among those Cf codepoints are joining type G rather than T;
  * BidiBrackets.txt's ids are the paired bracket's code point *folded through its canonical
    decomposition*, and the opening side of the fold is the opening bracket itself.
"""

import re
import sys
from pathlib import Path

MAX_CODEPOINT = 0x110000

# The order of the four joining shapes.  Read from the generator's own table of tags rather than
# assumed, because it decides which column of the Arabic table means what -- and a transposed
# table would render connected Arabic text with the wrong forms, which looks like a font problem.
ARABIC_SHAPE_TAGS = ["isolated", "final", "initial", "medial"]


def parse_unicode_data(path: Path):
    """Yield (first, last, bidi_class, fields) for every entry, expanding First/Last ranges.

    Ranges are yielded as a pair rather than expanded: some of them span tens of thousands of
    codepoints and expanding them here would only to be re-collapsed by the caller.
    """
    pending = None
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith("#"):
            continue
        fields = line.split(";")
        if len(fields) < 15:
            continue

        name = fields[1]
        value = int(fields[0], 16)

        if name.endswith(", First>"):
            pending = (value, fields)
            continue
        if name.endswith(", Last>"):
            if pending is None:
                raise SystemExit(f"range end without a start: {fields[0]}")
            yield pending[0], value, pending[1]
            pending = None
            continue

        yield value, value, fields


def arabic_shaping(source: Path, unidata: Path) -> str:
    """The four presentation forms per codepoint.

    Upstream reads UnicodeData.txt and looks for the `<isolated>` / `<final>` / `<initial>` /
    `<medial>` compatibility tags in the decomposition field (field 5).  Everything starts as
    itself, so a codepoint with no shaping form maps to itself and the access macro needs no
    special case.

    The table is indexed between `minshaped` and `maxshaped` -- the bounds of codepoints that
    actually have a form -- so anything outside is passed through by the macro itself.  Emitting
    the full Unicode range instead would work but would make the file an order of magnitude larger
    for no behaviour change.
    """
    # table[codepoint] = [isolated, final, initial, medial]
    table: dict[int, list[int]] = {}
    highest = 0

    for first, last, fields in parse_unicode_data(unidata):
        decomposition = fields[5].strip()
        if not decomposition.startswith("<"):
            continue
        match = re.match(r"<([a-z]+)>\s+([0-9A-Fa-f]{4,6})", decomposition)
        if not match:
            continue
        tag, target = match.group(1), int(match.group(2), 16)
        if tag not in ARABIC_SHAPE_TAGS:
            # Other compatibility tags (circle, super, fraction, ...) are not shaping forms.  They
            # are skipped rather than rejected because UnicodeData legitimately contains them --
            # but an *unknown* tag among the four is impossible, so nothing is hidden here.
            continue
        if first != last:
            raise SystemExit(f"shaping form on {fields[0]} spans a range; not expected")

        shape = ARABIC_SHAPE_TAGS.index(tag)
        entry = table.setdefault(first, [first, first, first, first])
        entry[shape] = target
        highest = max(highest, first)

    if not table:
        raise SystemExit("no Arabic shaping forms found -- UnicodeData.txt looks wrong")

    lowest = min(table)
    lines = [
        "/* Generated by scripts/gen-fribidi-aux-tables.py -- do not edit.",
        " *",
        " * Upstream builds this with a host C program that this machine cannot run (no host",
        " * compiler).  Shape order, read from gen.tab/gen-arabic-shaping-tab.c:",
        f" *   {', '.join(f'{i}={name}' for i, name in enumerate(ARABIC_SHAPE_TAGS))}",
        f" * Shaped codepoints: U+{lowest:04X}..U+{highest:04X}",
        " */",
        "",
        f"static const FriBidiChar ArShap[{highest - lowest + 1}][4] = {{",
    ]
    for codepoint in range(lowest, highest + 1):
        entry = table.get(codepoint, [codepoint] * 4)
        lines.append("  {" + ",".join(f"0x{value:04x}" for value in entry) + "},")
    lines.append("};")
    lines.append("")
    lines.append("#ifndef FRIBIDI_ACCESS_SHAPE_TABLE")
    lines.append("# define FRIBIDI_ACCESS_SHAPE_TABLE(table,min,max,x,shape) \\")
    lines.append("	(((x)<(min)||(x)>(max))?(x):(table)[(x)-(min)][(shape)])")
    lines.append("#endif")
    lines.append("")
    lines.append("#define FRIBIDI_GET_ARABIC_SHAPE_PRES(x,shape) \\")
    lines.append(f"	FRIBIDI_ACCESS_SHAPE_TABLE(ArShap, 0x{lowest:04x}, 0x{highest:04x}, (x), (shape))")
    lines.append("")
    lines.append("/* End of generated arabic-shaping.tab.i */")
    return "\n".join(lines) + "\n"


def read_enum_names(header: Path) -> list[str]:
    """The `_FRIBIDI_ADD_TYPE (NAME, symbol)` names, in declaration order.

    Read rather than hard-coded, for the same reason as the bidi table: an index into an enum is
    only meaningful against the enum it came from, and a hard-coded order would go quietly wrong
    on a version bump.
    """
    names: list[str] = []
    for line in header.read_text(encoding="utf-8", errors="replace").splitlines():
        stripped = line.strip()
        if not stripped.startswith("_FRIBIDI_ADD_TYPE"):
            continue
        match = re.match(r"_FRIBIDI_ADD_TYPE\s*\(\s*([A-Za-z0-9_]+)\s*,", stripped)
        if match:
            names.append(match.group(1))
    if not names:
        raise SystemExit(f"no joining types found in {header}")
    return names


def read_joining_type_values(header: Path) -> dict[str, int]:
    """The numeric value each joining type name stands for.

    The header spells these as `FRIBIDI_JOINING_TYPE_<NAME>_VAL`, and several of them are
    **multi-line expressions** built from mask macros:

        #define FRIBIDI_JOINING_TYPE_T_VAL      \\
          ( FRIBIDI_MASK_TRANSPARENT | FRIBIDI_MASK_JOINS | FRIBIDI_MASK_IGNORED )

    so a single-line regex over `#define FRIBIDI_JOINING_TYPE_<NAME>` finds only the one-line
    entries and silently leaves the rest missing.  That is what happened first: it matched `U` and
    `G` (both plain numbers) and reported the others as absent.

    Only the mask names actually used here are resolved; anything else raises, because a value this
    reader cannot compute must not become a zero in a table of enum values.
    """
    text = header.read_text(encoding="utf-8", errors="replace")

    # Mask values, so the expressions above can be evaluated.
    masks: dict[str, int] = {}
    for match in re.finditer(r"#\s*define\s+(FRIBIDI_MASK_[A-Z_]+)\s+(0[xX][0-9A-Fa-f]+|\d+)",
                             text):
        masks[match.group(1)] = int(match.group(2), 0)

    # Each `_VAL` definition, with its line continuations joined.
    joined = re.sub(r"\\\s*\n\s*", " ", text)
    values: dict[str, int] = {}
    for match in re.finditer(
            r"#\s*define\s+FRIBIDI_JOINING_TYPE_([A-Z]+)_VAL\s+\(?\s*([^)\n]+?)\s*\)?\s*$",
            joined, re.M):
        name, expression = match.group(1), match.group(2).strip()

        if re.fullmatch(r"0[xX][0-9A-Fa-f]+|\d+", expression):
            values[name] = int(expression, 0)
            continue

        terms = [term.strip() for term in expression.split("|")]
        total = 0
        for term in terms:
            if term not in masks:
                raise SystemExit(
                    f"cannot evaluate {name}: {term} is not a known mask in {header}")
            total |= masks[term]
        values[name] = total

    if "U" not in values:
        raise SystemExit(f"no FRIBIDI_JOINING_TYPE_U_VAL in {header}")
    return values


def joining_types(source: Path, unidata: Path) -> str:
    """`FRIBIDI_GET_JOINING_TYPE(ch)` returning a `FriBidiJoiningType`.

    Data: `ArabicShaping.txt`, whose header (lines 114-119 of the shipped file) states the rule for
    code points it does not list, and that rule has three parts, not two:
      * a listed codepoint has the joining type in its third field;
      * an unlisted codepoint whose general category is **Mn, Me or Cf is Transparent**.  Leaving Cf
        out -- which is easy to do, since Cf is the format category and not a combining mark -- is
        what this function originally got wrong.  For example U+00600 ARABIC NUMBER SIGN is Cf and
        is *listed*, so it takes its listed type, while U+00AD SOFT HYPHEN is Cf and *unlisted* and
        is therefore Transparent;
      * an unlisted codepoint that is neither is Non_Joining, which is the default the table starts
        from.

    The upstream generator then applies one more override, and it is not a detail: the bidi
    controls (bn/LRE/RLE/LRO/RLO/PDF/LRI/RLI/FSI/PDI) are joining type **G** (iGnored), not T.
    They are Cf, so the category rule alone would make them Transparent.  Upstream's
    `read_unicode_data_txt` sets T as well and then sets G afterwards, i.e. G wins, which is why
    the order of the two assignments below is G last.

    **The table holds the enum *values*, not indices into the enum**, and that distinction is the
    one thing this function got wrong at first.  `fribidi_get_joining_type` is:

        return FRIBIDI_GET_JOINING_TYPE (ch);

    -- a direct return, with no mapping through a lookup array, so the macro has to produce
    `FRIBIDI_JOINING_TYPE_R` and friends itself.  Indices looked plausible because the first few
    enum values happen to be small, and the device check caught it on the one class whose value is
    far from its index: `FRIBIDI_JOINING_TYPE_T` is 12 while `T` is the fifth name.

    The values are read out of the header rather than assumed, so a version that renumbers them
    cannot silently produce a table of wrong numbers.
    """
    names = read_enum_names(source / "lib" / "fribidi-joining-types-list.h")
    index_of = {name: i for i, name in enumerate(names)}

    value_of = read_joining_type_values(source / "lib" / "fribidi-joining-types.h")

    # Default: Non_Joining.
    values = bytearray([value_of["U"]] * MAX_CODEPOINT)

    # Transparent for combining marks and format characters, before the explicit list is applied so
    # that an explicit entry in ArabicShaping.txt always wins.  This ordering is observable: a
    # listed Cf codepoint that ArabicShaping.txt gives some other type must keep that type, and
    # applying the category rule afterwards would overwrite it with T.
    for first, last, fields in parse_unicode_data(unidata):
        category = fields[2].strip()
        if category in ("Mn", "Me", "Cf"):
            for codepoint in range(first, last + 1):
                values[codepoint] = value_of["T"]

    # ... and then the bidi controls become G, overriding the T just written.  These code points
    # are absent from ArabicShaping.txt, so nothing in the explicit pass above protects them.
    for first, last, fields in parse_unicode_data(unidata):
        if fields[4].strip() in ("BN", "LRE", "RLE", "LRO", "RLO", "PDF",
                                 "LRI", "RLI", "FSI", "PDI"):
            for codepoint in range(first, last + 1):
                values[codepoint] = value_of["G"]

    arabic_shaping_file = source / "gen.tab" / "unidata" / "ArabicShaping.txt"
    listed = 0
    for line in arabic_shaping_file.read_text(encoding="utf-8", errors="replace").splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        fields = [part.strip() for part in stripped.split(";")]
        if len(fields) < 3:
            continue
        codepoint_field = fields[0]
        joining = fields[2].split()[0] if fields[2] else ""
        if joining not in index_of:
            raise SystemExit(f"unknown joining type {joining!r} for {codepoint_field}")

        if ".." in codepoint_field:
            start, end = codepoint_field.split("..")
            first, last = int(start, 16), int(end, 16)
        else:
            first = last = int(codepoint_field, 16)

        for codepoint in range(first, last + 1):
            values[codepoint] = value_of[joining]
        listed += 1

    if listed < 100:
        raise SystemExit(f"only {listed} joining entries parsed -- ArabicShaping.txt looks wrong")

    return _emit_uint8_table(values, "fribidi_joining_type_table", "FRIBIDI_GET_JOINING_TYPE",
                             names, f"joining entries: {listed}")


def mirroring(source: Path, unidata: Path) -> str:
    """`FRIBIDI_GET_MIRRORING(ch)`, returning the mirrored character or `ch` itself.

    Data: `BidiMirroring.txt`, whose lines are `codepoint; mirrored # comment`.
    """
    mirrored = source / "gen.tab" / "unidata" / "BidiMirroring.txt"
    values = list(range(MAX_CODEPOINT))
    pairs = 0

    for line in mirrored.read_text(encoding="utf-8", errors="replace").splitlines():
        stripped = line.split("#", 1)[0].strip()
        if not stripped:
            continue
        parts = [part.strip() for part in stripped.split(";")]
        if len(parts) < 2:
            continue
        values[int(parts[0], 16)] = int(parts[1], 16)
        pairs += 1

    if pairs < 100:
        raise SystemExit(f"only {pairs} mirroring pairs parsed -- BidiMirroring.txt looks wrong")

    name, macro = "fribidi_mirroring_table", "FRIBIDI_GET_MIRRORING"
    lines = [
        "/* Generated by scripts/gen-fribidi-aux-tables.py -- do not edit. */",
        f"/* mirroring pairs: {pairs} */",
        "",
        f"static const FriBidiChar {name}[0x110000] = {{",
    ]
    for start in range(0, len(values), 16):
        lines.append("  " + ",".join(f"0x{v:04x}" for v in values[start:start + 16]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"#define {macro}(ch) ((ch) < 0x110000 ? {name}[(ch)] : (ch))")
    lines.append("")
    return "\n".join(lines) + "\n"


def read_canonical_equivalences(unidata: Path) -> dict[int, int]:
    """`code point -> canonical decomposition code point`, for simple decompositions only.

    This exists for one reason: upstream's bracket generator folds both sides of a bracket pair
    through it (`read_unicode_data_txt_equivalence` in gen.tab/gen-brackets-tab.c), and the
    resulting bracket ids are what this table has to produce.

    Two things it must not do.  It must not accept a *compatibility* decomposition -- the ones
    introduced by a `<tag>` prefix such as `<wide>`, `<small>`, `<narrow>` -- because those exist
    for compatibility, not for the UAX #9 BD16 equivalence bracket pairing uses; accepting them
    would fold U+FF08 onto U+0028.  And it must not record a multi-code-point mapping, because the
    upstream reader takes only the first code point and recording that here would make the bracket
    ids depend on a parse detail nobody would find later.  In practice every canonical
    decomposition that reaches a bracket is a single code point.
    """
    equivalences: dict[int, int] = {}
    for first, last, fields in parse_unicode_data(unidata / "UnicodeData.txt"):
        if first != last:
            # A First/Last line's properties are the range's, but UnicodeData.txt never puts a
            # decomposition on one; treating it as a codepoint would invent an equivalence.
            continue
        decomposition = fields[5].strip()
        if not decomposition or decomposition.startswith("<"):
            continue
        parts = decomposition.split()
        if len(parts) != 1:
            continue
        equivalences[first] = int(parts[0], 16)
    return equivalences


def brackets(unidata: Path) -> tuple[str, str, str]:
    """The two bracket tables plus a note about them for the caller to print.

    Takes the `unidata` directory rather than a single data file, because it needs two of them:
    `BidiBrackets.txt` for the pairs and `UnicodeData.txt` for the canonical equivalences.

    Data: `BidiBrackets.txt`, whose lines are `codepoint; paired; o|c # comment`.

    **Two separate files, each defining only its own macro and its own table.**  Upstream splits
    them and `lib/fribidi-brackets.c` includes both; putting both macros in both files would be a
    redefinition at best, and a silently different table at worst.  They come from the same data, so
    they are produced together and returned as a pair rather than parsing the file twice.

    The id is 0 for a non-bracket.  For a bracket it is what upstream's packed table produces:

        `FRIBIDI_GET_BRACKETS(x)` is `(x) + FRIBIDI_GET_BRACKETS_DELTA(x)`

    and the generator stores, for each side of a pair, the *distance to the other side after both
    have been folded through their canonical decomposition*.  An opening bracket is folded from
    itself (its stored value is the opening bracket's own code point, even when it has a canonical
    equivalent); a closing bracket is folded from its paired opening bracket.  Deltas are not
    emitted here -- the finished value is -- but the fold has to be reproduced or the ids differ
    from upstream's for U+232A, U+3009 and their like.

    **Why it is not simply "the paired bracket's code point".**  That reading is close and the
    library would still pair correctly, because `fribidi_get_bracket()` only ever compares one id
    with another.  It is not what upstream stores, and the point of a generated table is to carry
    the same values as the generator it replaces.  It gives no different an answer for pairing:
    both schemes produce 130 non-zero entries and 64 distinct ids for the 65 pairs in the shipped
    file, because the two pairs whose sides are distinct canonically-equal code points
    (U+2329/U+232A and U+3008/U+3009) share an id under both.  So this is fidelity to upstream's
    values, not a pairing bug being papered over.

    Ids are not made dense: nothing in the library iterates ids, only equality between the two
    sides of a pair is used, so a sparse id costs nothing and keeps the value traceable to a code
    point.
    """
    equivalences = read_canonical_equivalences(unidata)
    data = unidata / "BidiBrackets.txt"
    bracket_id = [0] * MAX_CODEPOINT
    bracket_type = bytearray(MAX_CODEPOINT)

    entries = data.read_text(encoding="utf-8", errors="replace").splitlines()
    records: list[tuple[int, int, str]] = []
    for line in entries:
        stripped = line.split("#", 1)[0].strip()
        if not stripped:
            continue
        parts = [part.strip() for part in stripped.split(";")]
        if len(parts) < 3:
            continue
        codepoint, paired, kind = int(parts[0], 16), int(parts[1], 16), parts[2]
        if kind not in ("o", "c"):
            # Field 2 is documented as o, c or n; an `n` line carries no pairing to record.  No
            # such line occurs in the shipped file, so anything else is a parse problem.
            raise SystemExit(f"{data}: unexpected bracket type {kind!r} in {line!r}")
        for value in (codepoint, paired):
            if value >= MAX_CODEPOINT:
                raise SystemExit(f"{data}: code point {value:04X} is out of range")
        records.append((codepoint, paired, kind))
        # 1 = a bracket (opening), 2 = closing.  Taken from the comment above the call site in
        # lib/fribidi-brackets.c, which states those three values explicitly, and the call site
        # tests `char_type & 2`, so the bits are not free to renumber.
        bracket_type[codepoint] = 1 if kind == "o" else 2

    duplicates = len(records) - len({codepoint for codepoint, _, _ in records})
    if duplicates:
        # BidiBrackets.txt lists each side of a pair on its own line, so a repeated first field
        # would mean a code point belongs to two pairs and whichever was stored last would win.
        raise SystemExit(f"{data}: {duplicates} code points appear on more than one line")

    for codepoint, paired, kind in records:
        target = codepoint if kind == "o" else paired
        bracket_id[codepoint] = equivalences.get(target, target)

    if len(records) < 100:
        raise SystemExit(f"{data}: only {len(records)} bracket entries parsed -- the file looks wrong")

    # Whatever the scheme, the one invariant `fribidi_get_bracket()` depends on is that the two
    # sides of a pair carry the same non-zero id and the right type.  It is checked rather than
    # trusted, because a mistake here shows up as mismatched brackets at render time and nothing
    # would point back to this table.
    for codepoint, paired, kind in records:
        if kind != "o":
            continue
        if bracket_id[codepoint] == 0 or bracket_id[codepoint] != bracket_id[paired]:
            raise SystemExit(
                f"{data}: bracket ids disagree for {codepoint:04X}/{paired:04X}: "
                f"{bracket_id[codepoint]:04X} vs {bracket_id[paired]:04X}")
        if bracket_type[codepoint] != 1 or bracket_type[paired] != 2:
            raise SystemExit(f"{data}: wrong bracket types for {codepoint:04X}/{paired:04X}")

    opened = sum(1 for _, _, kind in records if kind == "o")
    closed = len(records) - opened
    distinct = len({bracket_id[codepoint] for codepoint, _, _ in records})
    ids_text = _emit_array("fribidi_bracket_table", "uint32_t", bracket_id,
                           f"bracket entries: {len(records)}, distinct ids: {distinct}",
                           "FRIBIDI_GET_BRACKETS")
    types_text = _emit_array("fribidi_bracket_type_table", "uint8_t", list(bracket_type),
                             "0 none, 1 opening, 2 closing", "FRIBIDI_GET_BRACKET_TYPE")
    note = f"brackets: {opened} open / {closed} close, {distinct} distinct ids"
    return ids_text, types_text, note


def _emit_array(name: str, element_type: str, values, note: str, macro: str) -> str:
    lines = [
        "/* Generated by scripts/gen-fribidi-aux-tables.py -- do not edit.",
        f" * {note}",
        " */",
        "",
        f"static const {element_type} {name}[0x110000] = {{",
    ]
    for start in range(0, len(values), 16):
        lines.append("  " + ",".join(f"{v}" for v in values[start:start + 16]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"#define {macro}(ch) ((ch) < 0x110000 ? {name}[(ch)] : 0)")
    lines.append("")
    return "\n".join(lines) + "\n"


def _emit_uint8_table(values: bytearray, name: str, macro: str, names: list[str], note: str) -> str:
    lines = [
        "/* Generated by scripts/gen-fribidi-aux-tables.py -- do not edit.",
        f" * {note}",
        " * Value order (index into the enum the accessor returns):",
    ]
    for i, entry in enumerate(names):
        lines.append(f" *   {i:3d}  {entry}")
    lines.append(" */")
    lines.append("")
    lines.append(f"static const uint8_t {name}[0x110000] = {{")
    for start in range(0, len(values), 16):
        lines.append("  " + ",".join(f"{v}" for v in values[start:start + 16]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"#define {macro}(ch) ((ch) < 0x110000 ? {name}[(ch)] : 0)")
    lines.append("")
    return "\n".join(lines) + "\n"


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: gen-fribidi-aux-tables.py <fribidi-source-dir> <output-dir>", file=sys.stderr)
        return 2

    source = Path(sys.argv[1])
    output = Path(sys.argv[2])
    unidata = source / "gen.tab" / "unidata"

    for required in [source / "lib" / "fribidi-joining-types-list.h",
                     unidata / "UnicodeData.txt",
                     unidata / "ArabicShaping.txt",
                     unidata / "BidiMirroring.txt",
                     unidata / "BidiBrackets.txt"]:
        if not required.is_file():
            print(f"missing {required}", file=sys.stderr)
            return 1

    output.mkdir(parents=True, exist_ok=True)

    written = []

    def write(name: str, text: str) -> None:
        if not text:
            return
        path = output / name
        path.write_text(text, encoding="utf-8")
        size = path.stat().st_size
        written.append((name, size))
        print(f"  {name:28s} {size:>14,} bytes")

    # `arabic-shaping.tab.i` belongs to the Arabic shaping work and is not written here: a second
    # writer for the same file would silently clobber whoever owns it.
    write("joining-type.tab.i", joining_types(source, unidata / "UnicodeData.txt"))
    write("mirroring.tab.i", mirroring(source, unidata / "BidiMirroring.txt"))
    brackets_ids, brackets_types, brackets_note = brackets(unidata)
    write("brackets.tab.i", brackets_ids)
    write("brackets-type.tab.i", brackets_types)

    print(brackets_note)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
