/* guide.c - the guide inside the program.  It is Markdown, drawn by reading
 * mode, so it is written like any note. */
#include "guide.h"

#include <string.h>

const char *guide_text(void)
{
    /* one literal per chapter: C limits how long a string may be */
    static const char *const PART[] = {
        "# dcnotes guide\n"
        "\n"
        "Arrows and PgUp/PgDn scroll this guide. Esc closes it.\n"
        "\n"
        "dcnotes works on plain Markdown files in a folder called a vault. The same folder also works in Obsidian. You never have to save: changes reach the disk within a second.\n"
        "\n",
        "## Getting started\n"
        "\n"
        "| Key | Action |\n"
        "|---|---|\n"
        "| `Ctrl-O` | Open a note by name |\n"
        "| `Ctrl-N` | New note |\n"
        "| `Alt-d` | Daily note |\n"
        "| `Ctrl-P` | Command palette: everything in a list |\n"
        "| `Alt-h` or `F1` | This guide |\n"
        "| `Ctrl-Q` | Quit |\n"
        "\n",
        "## Writing\n"
        "\n"
        "Markup is hidden on every line except the one with the cursor. You always type real Markdown, and a finished line looks finished. `Alt-p` shows the whole source.\n"
        "\n"
        "| Key | Action |\n"
        "|---|---|\n"
        "| `Enter` | New line, lists continue |\n"
        "| `Tab`, `Shift-Tab` | Indent, outdent |\n"
        "| `Alt-x` | Make a task, or tick it off |\n"
        "| `Alt-m`, `Alt-i` | Bold, italic |\n"
        "| `Ctrl-Z`, `Ctrl-Y` | Undo, redo |\n"
        "| `Shift` + arrow | Select |\n"
        "| `Ctrl` + arrow | Move by word |\n"
        "| `Ctrl-A` | Select all |\n"
        "| `Ctrl-C`, `Ctrl-X` | Copy, cut |\n"
        "| `Ctrl-V` | Paste what you copied here |\n"
        "| `Ctrl-W` | Delete the previous word |\n"
        "| `Ctrl-S` | Save now |\n"
        "\n"
        "Enter on an empty list item ends the list. Text copied elsewhere is pasted with your terminal's own paste.\n"
        "\n"
        "Supported markup:\n"
        "\n"
        "| Type | Result |\n"
        "|---|---|\n"
        "| `# Heading` | Heading, levels 1-6 |\n"
        "| `**word**`, `*word*` | Bold, italic |\n"
        "| `~~word~~`, `==word==` | Strikethrough, highlight |\n"
        "| `- item`, `1. item` | Lists |\n"
        "| `- [ ] item` | Task |\n"
        "| `> text` | Quote |\n"
        "| `#topic/sub` | Tag |\n"
        "| `%%text%%` | Comment, not shown |\n"
        "\n",
        "## Links\n"
        "\n"
        "Type `[[` to get a list of notes. `Enter` or `Tab` accepts, Esc closes the list.\n"
        "\n"
        "| Type | Meaning |\n"
        "|---|---|\n"
        "| `[[Name]]` | Link to a note |\n"
        "| `[[Name#Heading]]` | Link to a heading |\n"
        "| `[[Name|text]]` | Shown as text |\n"
        "| `![[Name]]` | Embed: opens in reading mode |\n"
        "\n"
        "| Key | Action |\n"
        "|---|---|\n"
        "| `Ctrl-]` or `Alt-Enter` | Follow the link at the cursor |\n"
        "| `Alt-Left`, `Alt-Right` | Back, forward |\n"
        "| `Alt-b` | Backlinks and outgoing links |\n"
        "| `Alt-t` | Note list |\n"
        "| `Alt-g` | Neighbours: connected notes |\n"
        "| `Alt-o` | Headings |\n"
        "\n"
        "A dim link leads to a note that does not exist yet. Following it opens a new one, and the file appears when you write something in it.\n"
        "\n",
        "## Panes\n"
        "\n"
        "The screen is divided into panes: the note list on the left and the note beside it. `Alt-b` opens a third pane for links. A mark in the title shows which pane you are in.\n"
        "\n"
        "| Key | Action |\n"
        "|---|---|\n"
        "| `Alt-w` | Next pane |\n"
        "| `Tab` | In a list: next pane |\n"
        "| Esc | From a list back to the text |\n"
        "| `Enter` | Open the selected item |\n"
        "| `Alt-,`, `Alt-.` | Narrower, wider pane |\n"
        "\n"
        "`Alt-t` goes to the list, and pressing it again closes the list. Under 120 columns one side pane shows at a time, and under 80 columns a pane fills the window.\n"
        "\n",
        "## Search\n"
        "\n"
        "`Ctrl-F` finds in this note. `Enter` or the down arrow goes to the next match, the up arrow to the previous one, Esc stops.\n"
        "\n"
        "`Alt-f` searches the whole vault, ignoring case. A search can be narrowed:\n"
        "\n"
        "| Type | Finds |\n"
        "|---|---|\n"
        "| `two words` | Notes that have both |\n"
        "| `\"two words\"` | Exactly this text |\n"
        "| `tag:topic` | By tag, sub-tags included |\n"
        "| `path:folder` | By part of the path |\n"
        "| `file:name` | By file name |\n"
        "| `line:word` | Words on the same line |\n"
        "\n",
        "## Command palette\n"
        "\n"
        "`Ctrl-P` opens the list. Type part of a name and press `Enter`. Only in the palette:\n"
        "\n"
        "- Tags, tasks, orphans and broken links\n"
        "- Unlinked mentions\n"
        "- Insert template\n"
        "- Move to trash\n"
        "- Unsaved notes\n"
        "- Change theme\n"
        "\n",
        "## Reading mode\n"
        "\n"
        "`Alt-e` shows the note finished: tables aligned and embeds open. In reading mode the text cannot change by accident. `Tab` selects a link and `Enter` follows it. `Alt-e` or Esc returns to editing.\n"
        "\n",
        "## Renaming and deleting\n"
        "\n"
        "`Alt-r` renames the note. The name may include a folder, which moves the note there. The program first tells how many links will be updated and asks for permission.\n"
        "\n"
        "A note moved to the trash goes to the `.trash` folder of the vault. It can be moved back by hand.\n"
        "\n",
        "## When another program changes a file\n"
        "\n"
        "If a file changes on disk and you have no unsaved changes, the new version loads by itself. Otherwise the program stops saving and asks:\n"
        "\n"
        "| Key | Action |\n"
        "|---|---|\n"
        "| `d` | Show the differences |\n"
        "| `r` | Take the disk version (undo brings yours back) |\n"
        "| `k` | Write your version over the one on disk |\n"
        "| `c` | Save your version as a copy and go on there |\n"
        "| Esc | Decide later, saving waits |\n"
        "\n",
        "## Settings\n"
        "\n"
        "Settings are in `~/.config/dcnotes/config`, with lines of the form `key = value`. For example `text-width = 80` or `preview = off`. A theme chosen from the palette is saved there by itself.\n"
        "\n"
        "Daily notes and templates are set with `daily-folder`, `daily-format`, `daily-template` and `templates-folder`. Templates can use `{{title}}`, `{{date}}` and `{{time}}`.\n"
        "\n",
        "## Command line\n"
        "\n"
        "`dcnotes --help` lists the options and the commands meant for scripts, such as `dcnotes search`, `dcnotes check` and `dcnotes rename`.\n",
    };
    static char all[16384];
    if (!all[0]) {
        size_t n = 0;
        for (size_t i = 0; i < sizeof PART / sizeof PART[0]; i++) {
            size_t k = strlen(PART[i]);
            memcpy(all + n, PART[i], k);
            n += k;
        }
        all[n] = '\0';
    }
    return all;
}
