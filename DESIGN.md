# dcnotes – design

`dcnotes` is a light notes tool for Linux, written in C17. It is the core of
Obsidian in a terminal, without plugins: a plain folder of Markdown files,
`[[wikilinks]]`, backlinks, tags, search and live preview. It follows the dcjson
model: no dependencies (libc only, no ncurses), a single-threaded `poll()` loop,
diff-based drawing and the same Makefile layout.

All six phases (chapter 13) are done. Measured numbers are in chapter 12.

## 1. Goals and scope

| Goal | Solution | Target |
|---|---|---|
| The files are the only truth | No database and no persistent index (chapter 3) | – |
| The same folder works in Obsidian | The same syntax, unchanged bytes (chapter 4) | Saving without an edit writes nothing |
| A note is never lost | Atomic save, conflict detection, trash (chapter 7) | A power failure loses at most the last second |
| Fast start | Indexing in the background, in slices | First frame ≈30 ms, 10,000 notes < 0.5 s (measured: 36 ms and 237 ms) |
| Small memory | Note contents are not kept in memory | ≈500 B per note + open buffers (measured with 20 links and 22 tags: 805 B) |
| Small program | libc only, LTO | ≈300 KiB stripped (measured: 222 KiB) |
| Works over SSH | Only changed rows are sent, OSC 52 clipboard | Typing a letter ≈ one row of traffic (measured at 120×40: 298 B) |
| Idle when idle | No timers without a reason | `poll(-1)` when nothing is waiting |
| Safe | The bytes of a note cannot control the terminal or run anything (chapter 11) | – |

**Assumption:** dcnotes is a terminal application (TUI), because the rest of the
dc family is and "no dependencies" rules out GTK and Qt.

| Included (the core of Obsidian) | Replaced by something lighter | Left out |
|---|---|---|
| Vault = a folder of `.md` files | Graph → neighbourhood as text and `--dot` export | Plugins and their API |
| `[[link]]`, `[[a\|alias]]`, `[[a#heading]]`, `![[embed]]` | Images → placeholder, opened with `xdg-open` | Canvas, Bases, Dataview |
| Backlinks, unlinked mentions | Tabs → buffer list and history | Sync, Publish |
| Tags, frontmatter, aliases | Custom themes → the dcjson theme engine | CSS, MathJax, Mermaid, PDF viewing |
| Quick switcher, command palette, vault-wide search | | Vim mode |
| Live preview and reading mode | | |
| Daily note, templates, outline | | |
| Renaming with link updates | | |

## 2. Architecture

```
 vault/*.md ── inotify ──┐
      │ read (in slices) │
      ▼                  ▼
 vault.c ─► md.c ──► index.c  notes, symbols, links, tags
              │         │
              │         ├─► switcher.c   quick switcher, [[ completion
              │         ├─► panels.c     note list, backlinks
              │         └─► views.c      search and whole-window lists
              ▼
 buffer.c ─► view.c ─► layout.c ─► render.c ─► terminal.c
 (gap buffer, (hiding)  (wrapping)  (a hash per row and pane,
  undo)                              only changes are sent)
      │
      └─► save.c ─ fork ─► write, fsync, rename
```

The modules are in `src/`. Those marked are copied from dcjson, as dcjson copied
them from dcmon, because there is no shared library:

| Module | Origin | Purpose |
|---|---|---|
| `terminal.c`, `input.c`, `util.c` | dcjson | Raw mode, keys, mouse, bracketed paste |
| `theme.c`, `clip.c` | dcjson | Themes, OSC 52 |
| `utf8.c` | dcjson, extended | Also case folding and grapheme clusters (chapter 6.4) |
| `cli.c` | new | Options and the configuration file |
| `md.c` | new | One Markdown parser for the index and for drawing |
| `index.c`, `vault.c` | new | The state of the vault; walking it and inotify |
| `buffer.c`, `edit.c` | new | Text, undo, editing commands |
| `view.c`, `layout.c`, `render.c` | new | Display text, visual rows, panes |
| `doc.c`, `save.c`, `ops.c` | new | One open note; saving; renaming, deleting, trash |
| `views.c`, `switcher.c`, `panels.c` | new | Search and list views, quick switcher, panes |
| `read.c`, `guide.c` | new | Reading mode, the guide |
| `menu.c` | new | The Esc menu |
| `main.c`, `nav.c`, `batch.c` | new | The loop, buffers and links, command-line use |

**One parser for everything.** The indexer and the drawing code call the same
`md.c`. What looks like a link on screen is therefore a link in the index, and a
`[[x]]` inside a code block does not end up in the backlinks.

## 3. The index

**No persistent index.** The index is built in memory at every start, in
background slices, so cache invalidation does not have to be solved at all. The
opened note and the note list show at once, and the title row says "indexing"
until the walk is done. A disk cache would be added only if measurements showed a
cold start to be a problem.

```c
typedef struct {
    uint32_t target;     /* a symbol, not a note                          */
    uint32_t off;        /* start of the link in the file                 */
    uint32_t line;
    uint16_t len;        /* a longer one is not a link                    */
    uint8_t  kind;       /* MD_EV_WIKI, _EMBED, _LINK, _IMAGE             */
    uint8_t  flags;
} link_t;                /* 16 bytes                                      */

typedef struct {
    uint32_t path, path_len;       /* raw, vault-relative, in the arena   */
    uint32_t name_sym, path_sym;
    uint64_t mtime_ns, size, hash; /* hash of the contents                */
    link_t   *links;               /* one block per file                  */
    uint32_t *tags, *aliases;
    uint32_t nlinks, ntags, naliases;
    uint32_t next_same;            /* next note with the same name        */
    uint32_t seen, flags;
} note_t;
```

* **Links point to symbols, not notes.** A symbol is a normalised target name. What
  it refers to is cached, and a generation counter grows when notes are added or
  removed. Creating a missing note fixes every link to it without a single write
  to the index.
* **No reverse index.** Backlinks are found by walking the links and comparing the
  resolved target. 10,000 notes and 200,000 links take about a millisecond (measured
  1.4–1.6 ms), and it is done only when the open note or its links change and the
  pane is visible. An update swaps one block: the old one out, parse, the new one in.
* **Link resolution** is the same as in Obsidian (measured, chapter 12): an exact
  path from the vault root, then the shortest candidate under the folder of the
  link's source, then the shortest candidate in the whole vault. The candidates are
  the notes whose path ends in the link text at a folder boundary. Among paths of
  equal length Obsidian chooses differently from one run to the next, so dcnotes
  chooses alphabetically. Comparison ignores case and uses NFC. The source matters
  only when there are several candidates; otherwise the result is in the symbol's
  cache.
* **Markdown links** `[a](folder/b.md)` are decoded (`%20`) and resolved like
  `[[links]]`. Only `./` and `../` are relative to the folder of the source. A path
  that climbs above the root stays a name that leads nowhere. External addresses do
  not enter the index.
* **`[[#heading]]`** and **`[[ ]]`** link to the note itself, and white space around
  a target is removed.
* **Aliases** appear in the quick switcher and in completion, and completion writes
  `[[Note|alias]]`. `[[alias]]` does not resolve, because it does not in Obsidian.
* **The buffer being edited** is indexed again after a 300 ms pause, so the outline
  and links are current before the note is saved.

### 3.1 Changes on disk (vault.c)

inotify watches every folder, not files: `IN_CREATE`, `IN_DELETE`,
`IN_MOVED_FROM/TO`, `IN_CLOSE_WRITE`.

* `IN_Q_OVERFLOW` starts a full walk (mtime + size).
* `ENOSPC` means the watch limit is reached. The program falls back to a walk every
  30 s and says so on the status row. On older systems the limit can be as low as
  8192.
* sshfs and NFS do not report remote changes. As a remedy a focus event
  (`CSI ?1004h`) checks the vault, and a save always checks the file itself.
* The program's own writes are recognised by comparing the file with what the save
  reported and by the hash of the text, so they do not cause a reload.

## 4. Compatibility with Obsidian

**Principle:** dcnotes changes only the bytes of a file that the user edits. An
unedited buffer is never written.

| Item | Handling |
|---|---|
| CRLF | Kept. New line breaks follow the file's dominant style |
| Invalid UTF-8 | Shown as `�`, the bytes are kept |
| Final line break | Neither added nor removed |
| Frontmatter | `tags`, `aliases` and `[[links]]` in values are read, as Obsidian does from 1.9 on. `tag:` and `tags: a, b` are not tags, nor is a value with a space. Other YAML is left untouched |
| Comments | The text of a `%%comment%%` is hidden, but its links and tags count. The contents of an `<!-- HTML comment -->` do not |
| `.obsidian/` | Neither read nor written |
| `.trash/` | The same folder as Obsidian's vault trash |
| Own settings | `~/.config/dcnotes/config` and `<vault>/.dcnotes/config` |

**Syntax:** a practical subset of CommonMark, plus `[[…]]`, `![[…]]`, `#tag/sub`,
`==highlight==`, `~~strikethrough~~`, `%%comment%%`, `^block-id`, `- [ ]` tasks,
`> [!note]` callouts and tables. Full CommonMark compatibility is not a goal.
Parsing is per line from a one-byte block state, which brings two deliberate
limitations:

- Inline formatting does not continue onto the next line.
- Setext headings (`Title` + `===`) are not recognised, because that would need
  reading the next line. `---` is always a rule.

Indented code is recognised as in Obsidian: after a blank line and outside a list.

Lines over 64 KiB get no inline parsing.

**Finding the vault:** the argument, `$DCNOTES_VAULT`, searching upwards (`.obsidian`
or `.dcnotes`), the `vault =` setting, otherwise `~/.local/share/dcnotes`, which is
made on first use. It is not `~/.dcnotes`, because that name would mark the whole home
folder as a vault. A `vault =` folder that is missing is an error, so that notes do not
go to another vault when a disk is not mounted. Folders starting with a dot are skipped
inside a vault. Symbolic links are not followed.

## 5. The editor

**The text** is a gap buffer, because notes are small. A rope or a piece table would
be needless code. Files over 32 MiB open read-only.

**The line table** holds the start offset of each line and one byte of block state
(plain, code fence, frontmatter, `%%` comment). An edit marks the stale range, and
before the next frame the state is recomputed forward only until it matches the old
one. Opening a code fence is the only case that affects the whole rest of the note.

**Terminal mode:** unlike dcjson, `ISIG` is off, because `Ctrl-C` and `Ctrl-Z` are
editor keys. The erase of a row is sent before its contents, because without
autowrap a `CSI K` after a full row would wipe the last character.

**Undo** is a linear log of `(offset, deleted, inserted, cursor)`. Consecutive typing
is merged, and a pause of over a second starts a new step. A paste and a rewrite of
links are one step each. The history lives for the session.

**Markdown help:** lists continue on Enter, Tab indents, tasks toggle, brackets and
`[[ ]]` pairs complete, and a selection can be formatted.

## 6. View and drawing

```
 ◆ Notes                   │ ● Projects/dcnotes.md             │ Links
───────────────────────────┬───────────────────────────────────┬───────────────────
 ▾ Projects                │ Design                            │ Backlinks (2)
   · dcnotes               │                                   │ Day 2026-11-07
   · ahjo                  │ See also ahjo and shttpd.         │   see [[dcnotes]]
 ▸ Days                    │                                   │
 · Home                    │ ☐ index                           │ Outgoing
                           │ ☑ scope                           │ ahjo, shttpd
───────────────────────────┴───────────────────┤ dcnotes ├─────┴───────────────────
 unsaved                                                 line 7:3 │ 312 words
```

In a vault the screen is divided by default: the note list on the left and the text
beside it. `Alt-w` goes round the panes, and `Alt-,` and `Alt-.` set the width. The
choices are saved in the settings.

Under 120 columns only one side pane fits. The other stays open but hidden and comes
back when there is room. Under 80 columns the pane in use fills the window. The text
always keeps at least 40 columns, and it is at most 100 columns wide by default,
centred.

The title and status rows are divided from the panes by lines that join the lines
between the panes. Windows under 8 rows leave them out to keep room for the text.

The quick switcher and `[[` completion are drawn across the whole width, over the
text and the panes.

### 6.1 Live preview

Markup (`**`, `#`, `[[ ]]`, `[](…)`) is hidden on every line except the cursor's and
those the selection touches. `Alt-p` switches to the source.

**An important simplification:** hiding works per line, so the cursor is always on a
line of raw text. The cursor never has to travel through hidden text.

**Implementation:** `md.c` gives every source byte an attribute, and `view.c` builds
from them the display text and a map from display bytes to source bytes. Wrapping and
drawing handle only display text and know nothing about hiding. Only the mouse and
the selection highlight need the map. Vertical movement uses the raw text of the
target line, because the line turns raw when the cursor arrives.

**Reading mode** (`Alt-e`) does not go through the editor's line logic, because tables
and embeds make rows that do not exist in the source. The note is laid out once into
a list of finished rows, and scrolling moves an index. It is laid out again only when
the text, the width or the set of notes in the vault changes.

- Frontmatter, code fences and comments are not shown.
- Tables are aligned, and cells that are too wide are cut with `…`. A table of over
  500 rows or 32 columns is shown as plain lines.
- A line with nothing but `![[embed]]` is opened in place, also `#heading` and
  `^block`. The depth is at most 4, and a cycle stays a mark.
- Tab selects a link and Enter follows it, because reading mode has no cursor.
- What is shown is the text of the buffer, unsaved changes included.

**The guide** (`Alt-h`, `F1`) is Markdown compiled into the program and shown with
the same layout. `Alt-h` is needed besides F1 because many terminals use F1
themselves.

### 6.2 Scrolling without laying out the whole document

The scroll anchor is `(logical line, visual row within it)`. Layout is computed only
for visible lines, so editing a large file does not pay for all of it.

### 6.3 Drawing

The per-row hash of dcjson is split by pane: each row of each pane has its own
FNV-1a hash and is drawn with a CUP move to its own column. Scroll regions (`CSI r`)
are not used, because they could work only with the editor at full width: terminals
do not commonly support horizontal margins. Unlike in dcjson, a real cursor is
visible and is placed at the end of the frame.

### 6.4 Unicode

The `utf8.c` of dcjson was not enough as it was, because its search folds only ASCII.
A small folding table (Latin, Greek, Cyrillic) makes `Ä` find `ä`, and NFD→NFC handles
common Latin combinations, because in file names from macOS `ä` can be two characters.
The cursor moves by grapheme cluster: combining marks and ZWJ emoji are one step.

## 7. Data safety

This is the most important chapter. Automatic saving replaces the original file, so
a mistake here destroys the user's data.

**A save** starts 1 s after the first unsaved change, so even long continuous typing
does not postpone it. `Ctrl-S`, losing focus and switching buffers also save at once:

1. `fork()`: the child gets the buffer as a copy-on-write copy with no separate copying.
2. The child compares the file with what is expected (mtime, ctime, size, inode and,
   if they differ, the hash). A mere `touch` is therefore not a conflict.
3. The child: an `O_EXCL` temporary file in the same folder, permissions and xattrs,
   `write`, `fsync`, **a second comparison right before the swap**, `rename`, `fsync`
   of the folder. A new file is created with `RENAME_NOREPLACE`.
4. The loop reads the result from a pipe and records the new identity of the file. If
   the pipe closes with no result, the child crashed.

**Why a fork and not a thread:** `fsync` can take tens of milliseconds and cannot be
sliced, so it cannot be done between keystrokes. A fork gives an immutable snapshot
with no locks, and a crash of the child is only a failed save. One child runs at a
time, and a new change waits for it to finish.

| Situation | Action |
|---|---|
| The file changed, the buffer is clean | Reload silently, keep the cursor |
| The file changed, the buffer has changes | Autosave stops. Choice: reload, keep mine, save a copy `name (conflict 2026-11-08 2215).md`. `d` shows the differences before choosing |
| The file was deleted, the buffer is open | The buffer stays, the status row says so, a save recreates the file only on request |
| A save fails (full disk, permissions) | The buffer stays dirty, the error is visible, quitting needs confirmation |
| A symbolic link | Written to its target, the link stays |
| `st_nlink > 1` or the folder is not writable | `rename` cannot be used, so the file is written in place. Not atomic, and needs a successful session backup |
| No write permission for the file | Opened read-only, because `rename` would replace it anyway |
| SIGTERM, SIGHUP or the terminal disappears | Saved. In a conflict the text goes to a copy |

**Session backup:** before the first save of a file in a session the original is
copied to `$XDG_STATE_HOME/dcnotes/backup/<hash of its folder>/`. Backups are removed
after 7 days. This is a light counterpart of Obsidian's file recovery.

**The remaining risk:** between the check and the `rename` there is a short window
in which another program's write can be overwritten. POSIX has no compare-and-swap for
files. The session backup does not cover this case. A lock file is not used, because
Obsidian or another editor would not honour it.

### 7.1 Renaming

1. Save the open notes, parse every source again and show a preview: "Rename and
   update 14 link(s) in 9 file(s)?". Code blocks are thereby left alone, and aliases
   and `#heading` are kept.
2. Write the sources one by one with the same save as when editing (conflict check,
   backup, atomic swap). Open buffers are edited as one undo step.
3. Rename the file last. An open note follows its file.

Links are written as Obsidian writes them (measured, chapter 12): with the shortest
name that reaches the note from the source. `.md` is dropped from wikilinks and always
present in Markdown links, a relative path becomes a name, and spaces are encoded as
`%20`, but balanced parentheses are not encoded.

A change across several files is not atomic. Every file is always whole, and the
files left un-updated are listed. The rest show up as broken links.

**Deleting** moves the file to the `.trash/` folder after confirmation and closes the
buffer, so that nothing can save it back. A file of the same name gets a number.

## 8. Search and navigation

* **The quick switcher and `[[` completion** use the same fuzzy subsequence match with
  word-boundary bonuses on names, paths and aliases. The work is in memory.
* **Vault-wide search** is a background job: files are read into a reused buffer, and
  a case-folding search runs in slices. Results appear as they are found, and the next
  key press cancels the job. Matches in names come at once from the index and are at
  the top of the list.
* **Find in the note** (`Ctrl-F`) highlights the matches and shows their number. Both
  searches ignore case and composition: `Ä`, `ä` and a decomposed `ä` are the same.
* **Replace** (`Ctrl-R`) uses the same matches. The replacement is literal text. One
  replacement moves past what it wrote, so a replacement that contains the query does
  not loop. Replacing all goes from the end of the note to the start, so the earlier
  offsets hold, and it is one undo step. `Ctrl-H` is not used, because many terminals
  send it for Backspace.
* **Search has one path and no reverse index.** Memory stays small, and 10,000 files
  (35 MiB) took 51 ms from the page cache when measured. If that is not enough, a
  trigram Bloom filter per note can be added (chapter 13).
* **Filters:** `tag:`, `path:`, `file:`, `line:` and quotation marks. There are no
  regular expressions.
* **Unlinked mentions** use the same background job with the name and aliases.
* **Neighbours** (`Alt-g`): depth 1–2 as a text tree, ← incoming, → outgoing. A
  force-directed graph is useless at terminal resolution, so that is left to the
  `graph --dot` export for Graphviz.
* **Other views:** orphans, broken links, tags, outline and tasks.
* **List view.** Search, tags, outline, neighbours and the command palette use the same
  whole-window list, which can be filtered by typing. They are not sections of the
  panes, because a small pane holds little and each would need its own keys.

## 9. Keys

In a terminal `Ctrl-Shift-letter` cannot be told from `Ctrl-letter`, and `Ctrl-M`,
`Ctrl-I`, `Ctrl-H` and `Ctrl-[` are Enter, Tab, Backspace and Esc. `Ctrl-B` is the tmux
prefix. So the key map differs from Obsidian's. The keys are fixed, and the command
palette finds the commands.

**The Esc menu** (`menu.c`) opens anywhere and lists what fits the place. Nearly every
item is a key event: choosing it closes the menu and the key is handled as if typed, so
an item cannot drift apart from its shortcut. The second `Esc` is passed on the same way,
which keeps the old meaning of `Esc` (close, go back) one press further. Other keys close
the menu and do what they do, so nothing typed is lost. If the place changes while the
menu is open, for example when a file changes on disk, the menu is built again before
anything can be chosen from it.

| Key | Action | Key | Action |
|---|---|---|---|
| `Ctrl-O` | Quick switcher | `Alt-f` | Search the vault |
| `Ctrl-P` | Command palette | `Ctrl-F` | Find in the note |
| `Ctrl-N` | New note | `Alt-d` | Daily note |
| `Ctrl-]` or `Alt-Enter` | Follow a link | `Alt-←` `Alt-→` | History |
| `Alt-b` | Right pane | `Alt-t` | Left pane |
| `Alt-g` | Neighbours | `Alt-e` | Reading mode |
| `Alt-i` `Alt-m` | Italic, bold | `Alt-x` | Toggle a task |
| `Ctrl-Z` `Ctrl-Y` | Undo, redo | `Ctrl-Q` | Quit |
| `Alt-p` | Preview / source | `Ctrl-S` | Save now |
| `Alt-o` | Outline | `Alt-r` | Rename |
| `Alt-w` | Next pane | `Alt-,` `Alt-.` | Pane width |
| `Alt-h`, `F1` | Guide | `Ctrl-R` | Find and replace |

The clipboard is written with OSC 52 (`clip.c` of dcjson). A paste arrives as the
terminal's bracketed paste and is one undo step. Reading OSC 52 is not used, because
most terminals block it, so `Ctrl-V` pastes only the internal clipboard.

## 10. The loop and the command line

`poll()` listens to a `signalfd`, the keyboard, inotify and the pipe of the save child.
The timeout is 0 while indexing or a search is under way (slices of at most 8 ms, as
in dcjson), otherwise the next timer (save, index, status message).

**A known limitation:** single-threaded reading stalls the interface on a slow network
drive. Slices help, but a single `open()` cannot be interrupted.

Batch use is meant for scripts and shares the same index:

```
dcnotes [vault] [note]
dcnotes new "Title" | daily
dcnotes rename note "New name"
dcnotes search "query"  [--json]
dcnotes backlinks note  [--json]
dcnotes tags | orphans | broken  [--json]
dcnotes graph --dot
dcnotes check                      # broken links and duplicate names, exit status
```

The vault comes from `--vault DIR`, or is found as in chapter 4. Only `new` and `daily`
make the default vault. A file of the same name wins over a command, so `./tags` always opens the
file. Output may end up on a terminal, so control characters are kept out of it, and
in JSON they are escaped.

**Daily notes and templates:** `daily-folder`, `daily-format` (strftime),
`daily-template`, `templates-folder`. The variables are `{{title}}`, `{{date}}`,
`{{time}}` and `{{date:YYYY-MM-DD}}`. A template is plain text substitution with no
scripting.

## 11. Threat model

A note may have been downloaded or shared by someone else. Its content is untrusted.

| Threat | Protection |
|---|---|
| Terminal control sequences | The rule from dcjson: only printable UTF-8, the rest shows as `�`; also for file names |
| Path escape `[a](../../etc/passwd)` | The path is normalised, and a link above the root leads nowhere. Files are read with `openat2(RESOLVE_BENEATH \| RESOLVE_NO_SYMLINKS)`. When opening for editing this is a check before the open, so someone with write access to the vault could get in between |
| A new note with a hostile name | `..`, parts starting with a dot, control characters, `\` and `:` are refused |
| A symbolic link out of the vault | Not followed |
| A link that runs something | `xdg-open` only after confirmation, with the whole address shown, argv with no shell, only `http`, `https`, `mailto` and attachments in the vault |
| A parsing bomb | Limits: line length, nesting, embed depth 4, cycle detection; `md.c` is linear |
| A huge file | The contents of files over the limit are not indexed |
| YAML from strangers | Only a few forms are read, there is no general YAML parser |
| A settings file that comes with a vault | `<vault>/.dcnotes/config` can only set where daily notes and templates are. For example `copy-command` is ignored, because it would run a command |

## 12. Testing

| Test | What it shows |
|---|---|
| Open and close with no edit | The mtime and bytes of the file do not change |
| Edit + undo through every step | The bytes are as they were, also CRLF and invalid UTF-8 |
| Random edits against a naive model | `buffer.c`, the line table and block states are right |
| **Chaos test: `kill -9` on the save child at every stage** | The file is always entirely old or entirely new |
| Fault injection: `ENOSPC`, `EACCES`, `EIO` | The buffer is kept, the error is visible |
| Conflict scenarios | A foreign write is never silently overwritten |
| **Renaming against a real Obsidian** (`tests/compat`) | The same five renames in the same vault with both programs. Result: 15 files identical byte for byte |
| Failures during a rename | A write-protected source, `ENOSPC` or a crashing child: files stay whole and the failed ones are listed |
| **Comparison with a real Obsidian** (`tests/compat`) | An awkward vault of 75 files is opened in a real Obsidian with a separate profile, and its `metadataCache` is compared with the `--dump-links` output of dcnotes. Result: 49 + 26 links and 40 tags, 0 differences (Obsidian installed on Windows) |
| Runs in a pseudo-terminal | Keys, panes, conflicts, signals and hostile input through the real program |
| Fuzzers (`make fuzz`): `md.c`, frontmatter, `input.c`, the whole editor pipeline, reading mode, renames | No crashes under ASan and UBSan. Also invariants: hiding does not break UTF-8, the map is in order, `md_next_state` agrees with `md_parse` |
| Block states under random edits | The incremental result equals one computed from the start |
| Pathological lines at the limit | Parsing stays linear (measured worst case at 64 KiB: under 4 ms with sanitizers) |
| Reading mode | Tables align also with wide characters, cycles and deep embeds end, no typing reaches the note |
| `make bench` | The numbers below, from the real program in a pseudo-terminal |

Not tested: a real power failure, inotify overflow and mass changes such as a
`git checkout` (the code path is the full walk that other tests use).

### Measured

10,000 notes, 35 MiB, 20 links and 22 tags in each, files in the page cache.
i5-10400F, WSL2, ext4, `make bench`. Window 120×40.

| Measure | Result | Target |
|---|---|---|
| First frame in a vault | 36 ms | ≈30 ms |
| Indexing the whole vault | 237 ms | < 500 ms |
| Walking again, no changes | 14 ms | – |
| Memory | 805 B per note | ≈500 B, exceeded |
| Program size | 222 KiB | ≈300 KiB |
| Key to screen (terminal included) | 0.3–0.8 ms, worst 1.9 ms | – |
| A letter over SSH | 298 B | ≈ one row |
| An arrow key over SSH | 178 B | – |
| Backlinks | 1.5 ms | ≈ 1 ms |
| Quick switcher | 1.2 ms | – |
| Search of the whole vault | 51 ms | < 300 ms |
| Search by tag | 0.8 ms | – |
| The fork of a save | 0.17 ms (10 MiB RSS) | < 1 ms |
| A whole save, `fsync` included | 0.5 ms | – |
| Wakeups when idle | 0 | 0 |

The memory target was exceeded because the notes of the test have many links and tags.
A cold disk and slow network drives have not been measured.

## 13. Order of work

The line counts are rough estimates.

| Phase | Contents | Lines | Done when |
|---|---|---|---|
| 1 ✓ | Copied base, `buffer`, `edit`, `save`, `doc`, a raw-text editor | 2,500 | Chaos and byte tests pass |
| 2 ✓ | `md.c`, `view`, `layout`, live preview | 1,800 | Fuzzers clean, a note looks right |
| 3 ✓ | `vault`, `index`, `nav`, quick switcher, links, backlinks, panes | 2,000 | Usable for everyday work |
| 4 ✓ | Search (note and vault, case folding), tags, outline, neighbours, daily note, templates, command palette | 1,200 | The comparison with Obsidian passes |
| 5 ✓ | Renaming, deleting, the conflict view, batch use | 1,000 | The renaming corpus passes |
| 6 ✓ | Reading mode, tables, embeds, themes, measurements | 800 | Results recorded in this file |

Saving comes in phase 1 on purpose: all later use rests on it.

**Possible later work:** a hanging indent for wrapped lists, following symbolic links,
restoring from the trash, a disk cache for the index, a trigram Bloom filter for search,
folding headings, two notes side by side, Vim mode, kitty or sixel images, Landlock
(needs a separate helper process kept open for `xdg-open`, because the restriction is
inherited).

## 14. Risks

- **Link resolution:** Obsidian's rule is not documented but worked out from its own
  cache. The rules may change with Obsidian, so `tests/compat` is worth running again
  with new versions. For duplicate names of equal length the programs may pick
  different files, because Obsidian's own choice varies from run to run. Aliases have
  not been compared, because Obsidian's cache does not show how the quick switcher
  uses them.
- **Emoji width:** terminals count ZWJ sequences differently, so the cursor can appear
  to move wrongly on some lines. A width table of our own does not remove this.
- **A power failure has not been tested.** The chaos tests kill the process at every
  stage, but the durability of the `fsync` order in a real power cut is reasoned, not
  measured.
- **A very long line:** layout goes through a visible line in every frame. Measured, an
  8 MiB line takes 65–95 ms per frame. Lines in ordinary notes are short, so this has
  not been optimised.
- **Fork in a large vault:** copying page tables grows with memory. With 10,000 notes
  (10 MiB RSS) the fork takes 0.17 ms, so this is not a problem even at ten times the
  size.
- **The editor is a large part of the code.** Bugs in it destroy data, unlike in viewers
  such as dcjson. That is why saving, undo and random tests are in the first phase.
- **Name:** "Obsidian" is kept out of the product's name and marketing, and
  compatibility is mentioned only descriptively.
