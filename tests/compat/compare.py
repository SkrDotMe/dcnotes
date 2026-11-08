#!/usr/bin/env python3
"""Compare what Obsidian and dcnotes know about a vault.

    compare.py OBSIDIAN.json DCNOTES.json

Unresolved targets and tags are compared without regard to case, because
each program remembers just one spelling.  Exit status 1 if they differ.
"""
import json
import sys
import unicodedata


# With several candidates of equal length nothing decides for Obsidian: the
# winner changes from one run to the next.  Here only the name has to match.
TIES = {"r/InR.md", "RootSame.md", "RootOrd.md", "RootTri.md", "k3/InK3.md", "k1/other/InOther.md",
        "k1/sub/deep/InDeep.md", "k2/sub2/InK2.md", "p/InP.md", "lng/aaaa/cc/InSib.md", "TailLink.md"}


def base(d):
    out = {}
    for k, v in d.items():
        k = k.rsplit("/", 1)[-1]
        out[k] = out.get(k, 0) + v
    return out


def parents(tags):
    """Obsidian's getTags() also counts the parents of nested tags."""
    out = {}
    for t, v in tags.items():
        parts = t.split("/")
        for i in range(1, len(parts) + 1):
            k = "/".join(parts[:i])
            if k != "#":
                out[k] = out.get(k, 0) + v
    return out


def norm(s):
    return unicodedata.normalize("NFC", s).casefold()


def fold_inner(d):
    out = {}
    for k, v in d.items():
        k = norm(k)
        out[k] = out.get(k, 0) + v
    return out


def main():
    ob = json.load(open(sys.argv[1], encoding="utf-8"))
    dc = json.load(open(sys.argv[2], encoding="utf-8"))
    bad = 0
    for part in ("resolved", "unresolved"):
        a, b = ob[part], dc[part]
        same = 0
        for src in sorted(set(a) | set(b)):
            x, y = a.get(src, {}), b.get(src, {})
            if part == "unresolved":
                x, y = fold_inner(x), fold_inner(y)
            elif src in TIES:
                x, y = base(x), base(y)
            for t in sorted(set(x) | set(y)):
                if x.get(t) == y.get(t):
                    same += 1
                    continue
                bad += 1
                print(f"{part:10} {src}: {t!r}  obsidian={x.get(t)} dcnotes={y.get(t)}")
        print(f"-- {part}: {same} agree")
    x, y = fold_inner(ob["tags"]), fold_inner(parents(dc["tags"]))
    same = 0
    for t in sorted(set(x) | set(y)):
        if x.get(t) == y.get(t):
            same += 1
            continue
        bad += 1
        print(f"tag        {t!r}  obsidian={x.get(t)} dcnotes={y.get(t)}")
    print(f"-- tags: {same} agree")
    print("differences:", bad)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
