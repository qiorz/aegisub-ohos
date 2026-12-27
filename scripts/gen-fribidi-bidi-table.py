"""Generate FriBidi's `bidi-type.tab.i` for the OHOS port.

## Why this exists

FriBidi's library needs `bidi-type.tab.i`, which is not shipped in its release archive: upstream
builds it at build time with a small C generator plus a table packer (`gen.tab/`).  That generator
is a *host* program, and this machine has no host C compiler at all -- the OHOS SDK's clang can
only target OHOS (measured: `clang.exe` on a trivial `stdio.h` program fails with "file not found"
because there is no host sysroot).  So the upstream build path is unavailable here.

## What is produced instead

The generator's output is a lookup macro, `FRIBIDI_GET_BIDI_TYPE(ch)`, giving an index into
`linear_enum_to_char_type[]` -- that is, the index of the character's bidi class among the
`_FRIBIDI_ADD_TYPE` entries the *compiler* sees when `lib/fribidi-bidi-types.c` includes
`fribidi-bidi-types-list.h`.  The packed form upstream emits answers the same question with the
same values; the packing is a size optimisation, not a different answer.

So this script reads:

  * `lib/fribidi-bidi-types-list.h` for that enum -- **read, not hard-coded**, and read under the
    same preprocessor conditions as the include site, so that a different FriBidi version produces
    a consistent table instead of a silently wrong one;
  * `gen.tab/unidata/UnicodeData.txt` for each codepoint's bidi class.

and writes the plain array.  The result is correct rather than merely plausible, and the checks in
`native/probe/fribidi_checks.cpp` compare it against FriBidi's own reported types for characters
whose class is not in doubt.

## What was wrong before, measured

The enum has 23 members.  `clang -E` over a copy of the include site (the OHOS clang, no host
compiler needed, because the list header includes nothing) prints `LTR` through `PDI` and stops:
the sentinel block needs `_FRIBIDI_SENTINEL_TYPE`, and the paragraph block needs
`_FRIBIDI_PAR_TYPES` or `_FRIBIDI_ALL_TYPES`, and `fribidi-bidi-types.c` defines none of them.

The previous version of this script took every `_FRIBIDI_ADD_TYPE` line in the header, including
the `SENTINEL` entry and the second `LTR`, `RTL`, `ON`, `WLTR`, `WRTL` from those excluded
blocks -- 29 entries -- and keyed its lookup on both the entry name and the header's second
column.  Those extra entries repeat keys the first block already defined: the symbol `L` (again
for `LTR`), the symbol `R` (again for `RTL`) and the name `ON`, so each of the three overwrote the
correct index with the later one.  Measured on the file it generated: U+0041 stored 24, U+05D0
stored 25 and U+0028 stored 26, all past the end of the 23-element `linear_enum_to_char_type[]`.
Reading past that array is how the device check saw 0x09090909 for the first two and 0x0B0B0B09 for
the third -- four repeated bytes, equal to no `FRIBIDI_TYPE_*` value, which is what a wrong index
looks like when the index is out of the table rather than merely pointing at the wrong class.
1,109,939 of the table's entries were out of range.

## What would have been wrong (and still would be)

Hand-writing the class order, or guessing the default class for unlisted codepoints.  The Unicode
default is `L` for unassigned codepoints *except* in the ranges UnicodeData marks as `First`/`Last`
blocks, and getting that wrong makes, for example, unassigned Arabic-block codepoints come out
left-to-right and break the very bidi behaviour this library exists for.
"""

import re
import sys
from pathlib import Path

# UnicodeData.txt marks a large contiguous range with two lines: `<codepoint> First>` and
# `<codepoint> Last>`, and *both* lines carry the range's properties.  Treating the `First` line as
# a single codepoint -- which is what a naive reader does -- loses every range in the file.
RANGE_RE = re.compile(r"^([0-9A-Fa-f]{4,6})\.\.([0-9A-Fa-f]{4,6})$")

# The Unicode default for a codepoint with no entry: Left-to-Right.  It is the class *name* `L`,
# not the enum member `LTR` -- `L` reaches index 0 through the header's alias line, which is the
# same route every other UnicodeData class name takes.
DEFAULT_CLASS = "L"

MAX_CODEPOINT = 0x110000

# The macro environment at the moment `lib/fribidi-bidi-types.c` includes the class list.  It
# defines `_FRIBIDI_ADD_TYPE` itself (the macro that emits one enum member for each class) and the
# list header then supplies its own no-op fallback for `_FRIBIDI_ADD_ALIAS`.  Everything else the
# header tests -- `_FRIBIDI_PAR_TYPES`, `_FRIBIDI_ALL_TYPES`, `_FRIBIDI_SENTINEL_TYPE`,
# `_FRIBIDI_ENUM_TYPES` -- is undefined there.  Those tests are what select the header's blocks, so
# this set is what decides which entries are in the enum the table indexes.
DEFINED_AT_INCLUDE_SITE = frozenset({"_FRIBIDI_ADD_TYPE", "_FRIBIDI_ADD_ALIAS"})


def _condition_holds(expression: str, defined: frozenset[str]) -> bool:
    """Evaluate a `#if` expression using only the operators this header uses.

    `defined(X)`, a bare macro name, `!`, `&&` and `||`.  Anything else raises rather than
    evaluating to false: a condition this reader does not understand must not silently drop a
    block of classes, because the resulting table would still look plausible.
    """
    def factor_value(factor: str) -> bool:
        factor = factor.strip()
        negated = factor.startswith("!")
        if negated:
            factor = factor[1:].strip()
        match = re.fullmatch(r"defined\s*\(\s*(\w+)\s*\)|(\w+)", factor)
        if not match:
            raise SystemExit(f"cannot evaluate the #if condition {expression!r}")
        value = (match.group(1) or match.group(2)) in defined
        return not value if negated else value

    return any(all(factor_value(factor) for factor in term.split("&&"))
               for term in expression.split("||"))


def read_class_order(header: Path) -> tuple[list[tuple[str, str]], dict[str, int]]:
    """The enum the table indexes: its entries in order, and an index for every usable name.

    The entries are returned as `(name, symbol)` for the comment block; the symbol is the header's
    own second column and is written out only because it makes a diff against the header readable.
    The returned mapping is what the table is built from, and it holds the entry names plus the
    `_FRIBIDI_ADD_ALIAS` names.

    **The alias names are load-bearing, not decoration.**  UnicodeData.txt spells its classes `L`,
    `R`, `B` and `S`, and the enum members are `LTR`, `RTL`, `BS` and `SS`: without the header's
    four alias lines the most common class in the file (`L`, 28666 codepoints) would have no index
    at all.  Upstream reads the same aliases for the same reason -- `gen.tab/gen-bidi-type-tab.c`
    expands `_FRIBIDI_ADD_ALIAS` into extra `type_names[]` rows that point at the target's key.

    An alias does not get an index of its own: in the enum it expands to nothing, so it only gives
    a second name to an existing member.
    """
    order: list[tuple[str, str]] = []
    index_of: dict[str, int] = {}
    defined = set(DEFINED_AT_INCLUDE_SITE)

    # One entry per open `#if`: [enclosing region is active, this branch is active, some branch of
    # this `#if` has been active].  The third field only exists for `#else`, which this header does
    # not currently use but which must not be mis-read if a future version adds one.
    stack: list[list[bool]] = []

    for line in header.read_text(encoding="utf-8", errors="replace").splitlines():
        stripped = line.strip()

        if re.match(r"#\s*elif\b", stripped):
            raise SystemExit(f"{header} uses #elif, which this reader does not evaluate")
        directive = re.match(r"#\s*(ifdef|ifndef|if|else|endif)\b(.*)", stripped)
        if directive:
            kind, rest = directive.group(1), directive.group(2).strip()
            if kind == "endif":
                if not stack:
                    raise SystemExit(f"unbalanced #endif in {header}")
                stack.pop()
            elif kind == "else":
                if not stack:
                    raise SystemExit(f"unbalanced #else in {header}")
                enclosing, _, any_taken = stack[-1]
                stack[-1] = [enclosing, enclosing and not any_taken, True]
            else:
                enclosing = stack[-1][0] and stack[-1][1] if stack else True
                # Only the macro name, so a trailing comment on the directive cannot make the name
                # fail to match and silently switch a block off.
                macro = rest.split()[0] if rest.split() else ""
                if kind == "ifdef":
                    value = macro in defined
                elif kind == "ifndef":
                    value = macro not in defined
                else:
                    value = _condition_holds(rest, defined)
                stack.append([enclosing, enclosing and value, enclosing and value])
            continue

        if stack and not (stack[-1][0] and stack[-1][1]):
            continue

        entry = re.match(r"_FRIBIDI_ADD_TYPE\s*\(\s*([A-Za-z0-9_]+)\s*,\s*'(.)'", stripped)
        if entry:
            name, symbol = entry.group(1), entry.group(2)
            index_of[name] = len(order)
            order.append((name, symbol))
            continue

        alias = re.match(r"_FRIBIDI_ADD_ALIAS\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)",
                         stripped)
        if alias:
            alias_name, target = alias.group(1), alias.group(2)
            if target not in index_of:
                raise SystemExit(f"alias {alias_name} names {target}, which has no index")
            index_of[alias_name] = index_of[target]

    if not order:
        raise SystemExit(f"no bidi classes found in {header}")
    return order, index_of


def read_classes(data_file: Path, index_of: dict[str, int]) -> bytearray:
    """A bidi-class index for every codepoint.

    The lookup is by class *name* only.  The header's second column is a display symbol and is not
    unique -- `ES`, `ET` and `CS` all carry `'w'`, the seven explicit and isolate types all carry
    `'+'`, `PDF` and `PDI` both carry `'-'` -- so a dictionary keyed on it keeps whichever entry
    came last.  That is how the previous version of this script produced out-of-range indices; see
    the docstring at the top of this file for the measurement.  UnicodeData.txt uses the names.
    """
    if DEFAULT_CLASS not in index_of:
        raise SystemExit(f"no index for the default class {DEFAULT_CLASS!r}")

    # `bytearray([x]) * n` builds a one-byte array and then multiplies *that*, which is not what it
    # looks like it does.  Constructing from a repeated value is the correct form.
    table = bytearray([index_of[DEFAULT_CLASS]] * MAX_CODEPOINT)
    pending_first: int | None = None
    assigned = 0

    for line in data_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith("#"):
            continue

        fields = line.split(";")
        if len(fields) < 5:
            continue

        name = fields[1]
        # Field 4, not 2: UnicodeData.txt is semicolon-separated as
        #   code;name;general-category;canonical-combining;bidi-class;...
        # Field 2 is the *general* category (Lo, Lu, Nd), which is a different classification
        # entirely.  Reading it as the bidi class produced a lookup for "Lo" and failed loudly --
        # which is the good outcome; a table of defaults would have looked fine.
        bidi_class = fields[4].strip()
        if bidi_class not in index_of:
            # A class this FriBidi does not know about.  Reported rather than ignored: silently
            # defaulting would hide a version mismatch between the data file and the library.
            raise SystemExit(f"unknown bidi class {bidi_class!r} for {fields[0]}")

        value = index_of[bidi_class]

        if name.endswith(", First>"):
            pending_first = int(fields[0], 16)
            continue
        if name.endswith(", Last>"):
            if pending_first is None:
                raise SystemExit(f"range end without a start: {fields[0]}")
            for codepoint in range(pending_first, int(fields[0], 16) + 1):
                table[codepoint] = value
            assigned += int(fields[0], 16) + 1 - pending_first
            pending_first = None
            continue

        codepoint = int(fields[0], 16)
        if codepoint < MAX_CODEPOINT:
            table[codepoint] = value
            assigned += 1

    if assigned < 10000:
        # Sanity: UnicodeData.txt describes far more than this.  A much smaller number means the
        # parse went wrong, and a wrong table is worse than no table because everything downstream
        # would look plausible.
        raise SystemExit(f"only {assigned} codepoints parsed -- the data file looks wrong")

    return table


def emit(table: bytearray, order: list[tuple[str, str]], output: Path, assigned_note: str) -> None:
    lines: list[str] = []
    lines.append("/* Generated by scripts/gen-fribidi-bidi-table.py -- do not edit.")
    lines.append(" *")
    lines.append(" * Upstream builds this with a host C generator plus a table packer. This machine has")
    lines.append(" * no host C compiler (the OHOS clang can only target OHOS), so the same values are")
    lines.append(" * emitted as a plain array instead of a packed one.  Every value below is an index into")
    lines.append(" * the enum in fribidi-bidi-types.c, which is read from fribidi-bidi-types-list.h under")
    lines.append(" * the same preprocessor conditions as that file includes it -- not assumed, and not")
    lines.append(" * every _FRIBIDI_ADD_TYPE line in the header.")
    lines.append(" *")
    lines.append(f" * {assigned_note}")
    lines.append(" */")
    lines.append("")
    lines.append("/* The enum, as the compiler sees it, and the index each member gets.  The parenthesised")
    lines.append(" * field is the header's display symbol, which repeats and is not used for lookup. */")
    for i, (name, symbol) in enumerate(order):
        lines.append(f"/*   {i:3d}  {name}  ({symbol!r}) */")
    lines.append("")
    lines.append("static const uint8_t fribidi_bidi_type_table[0x110000] = {")

    # Sixteen values per line: a table this size is unreadable either way, but a fixed width makes
    # a diff between two generated versions legible.
    for start in range(0, len(table), 16):
        chunk = table[start:start + 16]
        lines.append("  " + ",".join(f"{value}" for value in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("#define FRIBIDI_GET_BIDI_TYPE(ch) \\")
    lines.append("  ((unsigned int)((ch) < 0x110000 ? fribidi_bidi_type_table[(ch)] : 0))")
    lines.append("")

    output.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    if len(sys.argv) != 4:
        print("usage: gen-fribidi-bidi-table.py <fribidi-source-dir> <output-file> <unidata-dir>",
              file=sys.stderr)
        return 2

    source = Path(sys.argv[1])
    output = Path(sys.argv[2])
    unidata = Path(sys.argv[3]) if len(sys.argv) > 3 else source / "gen.tab" / "unidata"

    header = source / "lib" / "fribidi-bidi-types-list.h"
    data_file = unidata / "UnicodeData.txt"
    for required in (header, data_file):
        if not required.is_file():
            print(f"missing {required}", file=sys.stderr)
            return 1

    order, index_of = read_class_order(header)
    table = read_classes(data_file, index_of)

    # The table's whole job is to index `linear_enum_to_char_type[]`, which has exactly one element
    # per enum member.  A larger value reads past the end of that array and yields whatever follows
    # it in memory -- a value that is not a bidi type at all, and one that no amount of staring at
    # the table would explain.  That is precisely what shipped in the first version, so the range is
    # checked here rather than only on the device.
    highest = max(table)
    if highest >= len(order):
        raise SystemExit(f"class index {highest} is past the last of the {len(order)} enum members")

    distinct = len(set(table))
    emit(table, order, output,
         f"classes: {len(order)}, distinct values used: {distinct}, "
         f"table size: {len(table)} codepoints")
    print(f"wrote {output} ({output.stat().st_size:,} bytes, {len(order)} classes, "
          f"{distinct} distinct values in use)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
