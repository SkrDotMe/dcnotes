#!/usr/bin/env python3
"""A vault for comparing renames with Obsidian.

    make_rename_vault.py DIR
"""
import os
import sys

FILES = {
    "Old.md": "# Heading\n\nself [[Old#Heading]] [[#Heading]]\n",
    "Older.md": "[[Older]] not the same note\n",
    "sub/Old.md": "another of the same name\n",
    "kuva.png": "PNG\n",
    "Links.md": """[[Old]] [[Old|alias]] [[Old#Heading]] [[Old#Heading|alias]] ![[Old]] [[old]] [[OLD]] [[Old.md]]
[md](Old.md) [md](Old.md#Heading) [md](<Old.md>) [md](Old.md "title") [md](./Old.md) [md](old.md)
![[kuva.png]] ![alt](kuva.png) [[kuva.png|200]]
`[[Old]]` ``[md](Old.md)``
%%[[Old]]%%
<!-- [[Old]] -->

```
[[Old]]
```

    [[Old]]

| a |
|---|
| [[Old\\|al]] |

[[Older]] [[sub/Old]] [[Oldest]]
""",
    "Fm.md": '---\nrelated: "[[Old]]"\nlist:\n  - "[[Old|x]]"\n---\nbody [[Old]]\n',
    "Crlf.md": "[[Old]]\r\n[md](Old.md)\r\n",
    "deep/er/Far.md": "[[Old]] [up](../../Old.md) [same](./Near.md) [name](Near.md)\n",
    "deep/er/Near.md": "[[Far]] [f](Far.md) [f](./Far.md) [o](../../Older.md) [[../../Older]]\n",
    "Mover.md": "[a](./Older.md) [b](deep/er/Near.md) [c](./deep/er/Near.md) [[Older]]\n",
    "ToMover.md": "[[Mover]] [m](Mover.md) [m](./Mover.md)\n",
    "Spaces.md": "body\n",
    "ToSpaces.md": "[[Spaces]] [s](Spaces.md) [s](<Spaces.md>)\n",
    "Plain.md": "body\n",
    "ToPlain.md": "[[Plain]] [p](Plain.md)\n",
}

RENAMES = [
    ("Old.md", "New/Place/Fresh.md"),
    ("Mover.md", "deep/Mover.md"),
    ("Spaces.md", "With Spaces (1).md"),
    ("Plain.md", "Renamed.md"),
    ("kuva.png", "media/pic.png"),
]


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
