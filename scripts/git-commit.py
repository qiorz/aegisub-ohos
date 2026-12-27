# Aegisub on OHOS -- commit whatever the ignore rules currently allow.
#
# Split out from `init-git.py` because the two are used at different times: that one
# creates the repository once, this one is what to run after changing something.  Both
# use dulwich, for the reason given in `init-git.py`: `git` cannot be installed here
# because every download route goes through github.com, which is unreachable.
#
# Usage:
#   python scripts/git-commit.py "message subject"
#   python scripts/git-commit.py                 # prints what would be committed

import sys

from dulwich import porcelain
from dulwich.repo import Repo

ROOT = r"C:\Users\Lenovo\Documents\deepseek-harness\default-workspace\aegisub-ohos"


def main() -> int:
    repo = Repo(ROOT)

    status = porcelain.status(repo)
    changed = sorted(
        [p.decode() for p in status.unstaged]
        + [p.decode() for p in status.untracked]
        + [p.decode() for p in status.staged.get("add", [])]
        + [p.decode() for p in status.staged.get("modify", [])]
        + [p.decode() for p in status.staged.get("delete", [])]
    )

    if not changed:
        print("nothing to commit -- the working tree matches the last commit")
        return 0

    print("%d path(s) differ from the last commit:" % len(changed))
    for path in changed[:40]:
        print("  %s" % path)
    if len(changed) > 40:
        print("  ... and %d more" % (len(changed) - 40))

    if len(sys.argv) < 2:
        print("\n(no message given, so nothing was committed)")
        return 0

    message = sys.argv[1].encode()
    porcelain.add(repo, paths=[ROOT])
    porcelain.commit(
        repo,
        message=message,
        author=b"Aegisub OHOS port <noreply@localhost>",
        committer=b"Aegisub OHOS port <noreply@localhost>",
    )
    print("\ncommit: %s" % repo.head().decode())
    return 0


if __name__ == "__main__":
    sys.exit(main())
