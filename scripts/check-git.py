# Aegisub on OHOS -- report what the repository actually contains.
#
# A check, not a summary: it prints what a clone would receive, groups it so that an
# unexpectedly large category is obvious, and fails loudly if something that should not
# be tracked turned up.  The list of things that must NOT be there is the point -- a
# repository that accidentally carries 700 MB of build output works fine and is only
# noticed much later.

import os
import sys

from dulwich.repo import Repo

ROOT = r"C:\Users\Lenovo\Documents\deepseek-harness\default-workspace\aegisub-ohos"

# Paths that must never appear in the index.  Each is ignored on purpose and each would
# be a real problem: build output bloats the clone, upstream sources are inputs rather
# than part of this work, and the fetched C libraries are 277 MB.
FORBIDDEN = [
    "entry/build/",
    "native/build/",
    "native/third_party/",
    "third_party/",
    "_deps/",
    ".hvigor/",
    "native/libaegisub/ass/",
    "native/libaegisub/common/",
    "native/libaegisub/unix/",
    "native/libaegisub/include/",
    "native/core/",
]


def main() -> int:
    repo = Repo(ROOT)
    index = repo.open_index()

    paths = sorted(p.decode() for p in index)
    print("commit : %s" % repo.head().decode())
    print("tracked: %d files" % len(paths))

    # Size of the content, read back from the objects the commit points at -- this is
    # what a clone of this branch would fetch.
    #
    # `IndexEntry` is an object in dulwich 2.x, not a tuple: it carries `.sha` and `.size`
    # directly.  The first version of this script indexed it as `entry[1][:2]`, which
    # raised for every file and made the total print as 0.00 MB -- a check that silently
    # measured nothing while reporting PASSED.  The banned-path and required-path lists
    # below were unaffected, which is why only the size line was wrong.
    def blobsize(path: str) -> int:
        try:
            return len(repo.get_object(index[path.encode()].sha).data or b"")
        except Exception as exc:
            print("  (could not size %s: %s)" % (path, exc))
            return 0

    total = sum(blobsize(p) for p in paths)
    print("size   : %.2f MB of file content" % (total / 1024.0 / 1024.0))

    # Where the content lives, by top-level directory, so a surprise stands out.
    groups = {}
    for path in paths:
        top = path.split("/")[0]
        groups[top] = groups.get(top, 0) + blobsize(path)
    print("by top level:")
    for top, size in sorted(groups.items(), key=lambda kv: -kv[1]):
        print("  %-16s %9.1f KB" % (top, size / 1024.0))

    problems = [f for f in FORBIDDEN if any(p.startswith(f) for p in paths)]
    if problems:
        print("FAILED: forbidden paths are tracked:")
        for f in problems:
            print("  %s" % f)
        return 1

    # And the reverse check: things that must be present, because their absence would
    # mean the commit is missing the actual work.
    REQUIRED = [
        "entry/src/main/ets/pages/Index.ets",
        "entry/src/main/ets/core/AegisubCore.ets",
        "entry/src/main/ets/core/ScaleProbe.ets",
        "native/api/agi_core_c_api.cpp",
        "native/probe/change_checks.cpp",
        "docs/ROADMAP.md",
        "docs/STATUS.md",
        ".gitignore",
    ]
    missing = [r for r in REQUIRED if r not in paths]
    if missing:
        print("FAILED: expected paths are not tracked:")
        for m in missing:
            print("  %s" % m)
        return 1

    print("CHECK PASSED: no build output, no upstream sources, no fetched libraries; "
          "the port's own sources and documents are present")
    return 0


if __name__ == "__main__":
    sys.exit(main())
