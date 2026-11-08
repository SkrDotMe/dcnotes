#!/usr/bin/env python3
"""Write a vault of awkward cases for comparing dcnotes with Obsidian.

    make_vault.py DIR
"""
import os
import sys

FILES = {
    "Note.md": "root note\n",
    "a/Note.md": "in a\n",
    "b/deep/Note.md": "deep\n",
    "a/Only.md": "# Head\n\n## Second\n\ntext ^blk\n",
    "Twice.md": "first\n",
    "x/Twice.md": "in x\n",
    "y/Twice.md": "in y\n",
    "Ääkkös.md": "# Head\n",
    "UPPER.md": "up\n",
    "with space.md": "s\n",
    "dot.v1.2.md": "dots\n",
    "kuva.png": "PNG\n",
    "doc.pdf": "PDF\n",
    "Links.md": """# Links

[[Note]] [[a/Note]] [[deep/Note]] [[b/deep/Note]] [[note]] [[NOTE]] [[Note.md]] [[a/Note.md]]
[[Only]] [[a/Only]] [[Only#Head]] [[Only#^blk]] [[Only|alias]] [[Only#Head|alias]]
[[ääkkös]] [[ÄÄKKÖS]] [[upper]] [[with space]] [[dot.v1.2]] [[Twice]] [[x/Twice]]
![[kuva.png]] ![[Only]] ![[doc.pdf]] [[kuva.png]] [[kuva]] [[doc]]
[[Missing]] [[missing]] [[a/Missing]] [[Missing#Head]] [[Missing|alias]] ![[missing.png]]
[[#Head]] [[#^blk]]
[md](Only.md) [md](a/Only.md) [md](a/Only) [md](Note.md) [md](with%20space.md) [md](<with space.md>)
[md](UPPER.md) [md](upper.md) [md](./Note.md) [md](/a/Note.md) [md](Nope.md) [md](Only.md#Head)
[out](https://example.com) [out](mailto:a@b.fi) ![img](kuva.png) ![web](https://example.com/a.png)
https://example.com/[[NotALink]]

`[[InlineCode]]` ``[[Inline2]]`` \\[[Escaped]] \\[\\[Escaped2]]
%%[[InComment]]%%
a %% [[InLongComment]]
still [[StillComment]] %% [[AfterComment]]
<!-- [[InHtml]] -->

```
[[InFence]]
```

~~~md
[[InTilde]]
~~~

    [[Indented]]

- item

    [[IndentedInList]]

> [[InQuote]]

| a | b |
|---|---|
| [[InTable\\|al]] | [[InTable2]] |

[[a]] [[b|]] [[|c]] [[ ]] [[x]y]] [[x[y]]
[[ Note ]] [[Note ]]
[[Unclosed
]]
""",
    "a/Rel.md": """[[Note]] [[Only]] [[Twice]]
[r](Only.md) [r](Note.md) [r](../UPPER.md) [r](../a/Only.md) [r](a/Only.md) [r](../../Out.md)
""",
    "b/deep/Near.md": "[[Note]] [[Twice]]\n[n](Note.md) [n](../../Note.md)\n",
    "x/Near2.md": "[[Twice]] [[Note]]\n",
    "Tags.md": """---
tags: [front1, Front2, "front three"]
---
#simple #CaseTag #casetag #nested/child #1984 #y1984 #with-dash #under_score #ää #Ääk
mid#word (#paren) [#bracket] "#quoted" #comma, #dot. #semi; #a.b #emoji🙂 #x:y
#/lead #trail/ #-dash #_under ## notag #
`#incode` %%#incomment%%

```
#infence
```

# Heading #intitle

- [ ] #intask
> #inquote
[[Note#notatag]] [x](https://a.fi/#fragment)
""",
    "FmList.md": """---
tags:
  - listed
  - "quoted"
  - with/nested
aliases:
  - Other Name
---
body
""",
    "FmSingle.md": "---\ntag: single\n---\nbody\n",
    "FmComma.md": "---\ntags: one, two\n---\nbody\n",
    "FmSpace.md": "---\ntags: one three\n---\nbody\n",
    "FmHash.md": '---\ntags: ["#hashed"]\n---\nbody\n',
    "FmLink.md": '---\nrelated: "[[Note]]"\n---\nbody\n',
    "NoFront.md": "text\n---\ntags: [notfront]\n---\n",
    "Aliased.md": "---\naliases: [Nickname]\n---\n[[Nickname]]\n",
    "Crlf.md": "[[Note]]\r\n#crlf\r\n",
    # the same name with no note in the root: who wins?
    "p/Same.md": "p\n",
    "q/Same.md": "q\n",
    "p/InP.md": "[[Same]] [s](Same.md)\n",
    "q/InQ.md": "[[Same]] [s](Same.md)\n",
    "r/InR.md": "[[Same]] [s](Same.md)\n",
    "RootSame.md": "[[Same]]\n",
    "lng/aaaa/bbbb/Dup.md": "long\n",
    "z/Dup.md": "short\n",
    "lng/aaaa/InLong.md": "[[Dup]]\n",
    "z/InShort.md": "[[Dup]]\n",
    "RootDup.md": "[[Dup]]\n",
    "m/n/Tail.md": "t\n",
    "o/n/Tail.md": "t\n",
    "TailLink.md": "[[n/Tail]] [[m/n/Tail]] [[Tail]]\n",
    "m/InM.md": "[[n/Tail]] [[Tail]]\n",
    "Html.md": "<!--\n[[InHtmlBlock]]\n-->\n[[AfterHtml]]\ntext <!-- [[Inl]] --> [[AfterInl]]\ntext <!-- [[Open]]\n[[Next]] -->\n",
    "Code2.md": "para\n    [[NotCodeNoBlank]]\n\n    [[Code]]\n\n\tTabbed [[TabCode]]\n\n1. n\n\n    [[InOrdered]]\n\ntext\n\n    [[Code2]]\n",
    "Rel2.md": "[[./Note]] [[../Out]] [a](./a/Only.md)\n",
    "a/Rel3.md": "[[./Only]] [[../Note]] [[../UPPER]]\n",
    # order of creation against order of names
    "w/Ord.md": "w\n",
    "v/Ord.md": "v\n",
    "RootOrd.md": "[[Ord]]\n",
    # three of the same length
    "t3/Tri.md": "t\n", "t1a/Tri.md": "t\n", "t2b/Tri.md": "t\n",
    "RootTri.md": "[[Tri]]\n",
    # how near is near?
    "lng/aaaa/cc/InSib.md": "[[Dup]]\n",
    "lng/InUp.md": "[[Dup]]\n",
    "k1/Cl.md": "c\n", "k1/sub/Cl.md": "c\n", "k2/Cl.md": "c\n",
    "k1/sub/deep/InDeep.md": "[[Cl]]\n",
    "k1/other/InOther.md": "[[Cl]]\n",
    "k2/sub2/InK2.md": "[[Cl]]\n",
    "k3/InK3.md": "[[Cl]]\n",
    # the same folder beats a shorter path elsewhere?
    "h/i/j/Far.md": "f\n", "Far.md": "root\n", "h/i/j/InFar.md": "[[Far]]\n", "h/i/InFarUp.md": "[[Far]]\n",
    # frontmatter tag shapes, one per note
    "F1.md": "---\ntags: [aa1, Bb1]\n---\n", "F2.md": '---\ntags: [cc1, "dd1 ee1"]\n---\n',
    "F3.md": "---\ntags: ff1, gg1\n---\n", "F4.md": "---\ntags: hh1 ii1\n---\n",
    "F5.md": "---\ntag: jj1\n---\n", "F6.md": "---\ntags:\n  - kk1/ll1\n---\n",
    "F7.md": "---\nTags: mm1\n---\n", "F8.md": "---\ntags: nn1/oo1\n---\n",
    "Setext.md": "Title [[Note]]\n===\n\ntext\n---\n",
}


def main():
    root = sys.argv[1]
    for rel, text in FILES.items():
        p = os.path.join(root, *rel.split("/"))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="") as f:
            f.write(text)
    print(len(FILES), "files in", root)


if __name__ == "__main__":
    main()
