# dcnotes

A light Markdown notes tool for the Linux terminal. A vault is a plain folder of Markdown files, and the same folder also works in Obsidian: `[[links]]`, backlinks, tags, search and live preview, without plugins.

![A note in the middle, the note list on the left and its backlinks on the right](docs/vault.png)

The program is a C binary of about 254 KiB that needs only libc. It also works over SSH.

```bash
make
./dcnotes ~/notes
```

To install into `/usr/local/bin` (`PREFIX=` picks another place):

```bash
sudo make install
```

Building needs gcc and make. The program runs on Linux only.

## Starting

```bash
dcnotes ~/notes        # opens the vault, with the last note you edited
dcnotes memo.md        # opens a file; if it is in a vault, the vault comes along
dcnotes                # opens your vault, from any folder
```

A vault is recognised by a `.obsidian` or `.dcnotes` folder. Any folder works as a vault when given as an argument.

Without an argument, `dcnotes` opens the first of these:

1. the folder in the `$DCNOTES_VAULT` variable
2. the vault that the current folder is in
3. the `vault` setting
4. `~/.local/share/dcnotes` (or `$XDG_DATA_HOME/dcnotes`), which is made on first use

If the variable or the setting names a folder that is not there, the program says so and does not open another vault.

Saving is automatic, within a second of a change.

In a vault the screen is divided into panes: the note list on the left and the note beside it. `Alt-b` opens a third pane for links. Under 120 columns one side pane shows at a time, and under 80 columns a side pane fills the window when you move to it.

## Keys

**`Esc` opens a menu anywhere.** It lists what you can do in that place, with the shortcuts: on a link it offers to follow it, on a task to tick it off, in a search to go to the next match. Choose with the arrows and press `Enter`, or click. A second `Esc` goes back: it closes the search, list or pane that you were in.

![The Esc menu on a task with a link: follow the link, tick the task off, find, rename](docs/esc-menu.png)

| Key | Action | Key | Action |
| --- | --- | --- | --- |
| `Alt-h` or `F1` | Guide inside the program | `Ctrl-P` | Command palette |
| `Ctrl-O` | Open a note | `Ctrl-R` | Find and replace |
| `Ctrl-N` | New note | `Alt-d` | Daily note |
| `Ctrl-]` or `Alt-Enter` | Follow a link | `Alt-←` `Alt-→` | History |
| `Ctrl-F` | Find in the note | `Alt-f` | Search the vault |
| `Alt-t` | Note list | `Alt-b` | Links and backlinks |
| `Alt-w` | Next pane | `Alt-,` `Alt-.` | Narrower, wider pane |
| `Alt-o` | Outline | `Alt-g` | Neighbours |
| `Alt-e` | Reading mode | `Alt-p` | Preview / source |
| `Alt-r` | Rename | `Alt-x` | Toggle a task |
| `Alt-i` `Alt-m` | Italic, bold | `Tab` `Shift-Tab` | Indent, outdent |
| `Ctrl-Z` `Ctrl-Y` | Undo, redo | `Ctrl-A` | Select all |
| `Ctrl-C` `Ctrl-X` | Copy, cut | `Ctrl-V` | Paste the internal clipboard |
| `Ctrl-S` | Save now | `Ctrl-Q` | Quit |

`[[` opens completion, and `Enter` or `Tab` accepts it. Everything else is in `Ctrl-P`: tags, tasks, orphans, broken links, unlinked mentions, templates, moving to the trash and changing the theme.

Copying also works over SSH (OSC 52, if the terminal allows it). Text from elsewhere is pasted with the terminal's own paste.

In find and replace, `Tab` moves between the fields, `Enter` replaces one match and `Ctrl-A` all of them, as one undo step.

Vault search understands `tag:topic`, `path:folder`, `file:name`, `line:word` and `"two words"`. It ignores case.

![Search results for "tomato" from every note, with the matches marked](docs/search.png)

In reading mode `Tab` selects a link, `Enter` follows it, and `Alt-e` returns to editing.

## Commands

For scripts, with no terminal needed. The vault comes from `--vault`, or is found as above. Only `new` and `daily` make the default vault if it does not exist.

```bash
dcnotes search "query"             # path:line: text
dcnotes --json tags                # machine-readable
dcnotes backlinks Memo
dcnotes orphans
dcnotes broken
dcnotes new "Folder/New name"
dcnotes daily
dcnotes rename Old "Folder/New"    # updates the links
dcnotes graph --dot | dot -Tsvg > graph.svg
dcnotes check                      # exit status 1 if links are broken or names repeat
```

A file with the same name wins over a command, so `./tags` always opens the file.

## Settings

The file `~/.config/dcnotes/config`, with lines of the form `key = value`:

| Key | Meaning | Default |
| --- | --- | --- |
| `theme` | `default`, `nord`, `gruvbox`, `dracula`, `solarized`, `mono`, `light` | `default` |
| `text-width` | Widest text column | `100` |
| `tab-width` | Tab stop | `4` |
| `preview` | `off` starts in the source view | on |
| `mouse` | `off` leaves the mouse to the terminal | on |
| `file-panel` | `off` hides the note list | on |
| `left-width`, `right-width` | Widths of the side panes | `28`, `34` |
| `vault` | Default vault, for example `~/notes` | `~/.local/share/dcnotes` |
| `clipboard` | `auto`, `osc52`, `tmux`, `screen`, `command`, `file` | `auto` |
| `copy-command` | Copy command for the `command` mode | – |
| `clip-max` | Larger copies (bytes) go to a file | `1048576` |
| `daily-folder` | Folder of the daily notes | vault root |
| `daily-format` | Name in strftime format | `%Y-%m-%d` |
| `daily-template` | Template for the daily note, a path in the vault | – |
| `templates-folder` | Folder of the templates | `Templates` |

Templates can use `{{title}}`, `{{date}}`, `{{time}}` and `{{date:YYYY-MM-DD}}`.

The file `<vault>/.dcnotes/config` can hold only the last four keys. A vault may come from somewhere else, so its settings must not be able to, for example, run commands.

## Compatibility with Obsidian

dcnotes changes only the bytes of a file that you edit, and it neither reads nor writes the `.obsidian` folder.

Link resolution, tags and the result of renaming have been compared with a real Obsidian on a test vault (`tests/compat`), with 0 differences. The rules were worked out from how Obsidian behaves, since they are not documented, so they may change in new versions. Between duplicate names of equal path length Obsidian's own choice varies from one run to the next, and dcnotes picks alphabetically.

Not included: plugins, Canvas, Sync, Publish, displaying images and a graphical graph view. An image shows as a placeholder and can be opened externally after confirmation.

## Data safety

- Saving is atomic: a note is always either entirely old or entirely new.
- If a file changes on disk during editing, the program does not write over it but asks: reload, keep mine, save a copy or show the differences.
- The first save of a session leaves a backup in `~/.local/state/dcnotes/backup`. Backups are removed after 7 days.
- Moving to the trash puts the file in the vault's `.trash` folder, from where it can be moved back by hand.
- The content or name of a note cannot control the terminal or run anything. Outside links open only after confirmation.

## Limitations

- Renaming across several files is not atomic. If it is interrupted the files are intact, but some links may be left broken. They show up in the list of broken links.
- Setext headings (`Title` with `===` on the next line) are not recognised, and inline formatting does not continue onto the next line.
- Symbolic links inside a vault are not followed.
- Wrapped list items have no hanging indent.
- Files over 32 MiB open read-only.
- Fuzzy matching does not treat `a` and `ä` as the same letter.

The program has been tested on WSL2. A real power failure, a cold disk and slow network drives have not been tested.

## Development

```bash
make debug    # ASan and UBSan
make test     # unit tests, chaos tests and runs in a pseudo-terminal
make fuzz     # fuzzers
make bench    # measurements
```

Design decisions and measured numbers are in [DESIGN.md](DESIGN.md).
