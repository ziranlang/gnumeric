# gnumeric

Gnumeric (libspreadsheet) document bindings for Ziran. The module links the
installed Gnumeric library directly through pkg-config and exposes one
`Workbook` userdata class with the document calls the Workbook editor needs.

- Sources: `gnumeric.c` (C natives), `workbook.ts` (typed surface).
- Registration: `zx_gnumeric_register` binds `gnumeric.open` and
  `gnumeric.create`; applications call them through `native(...)`.
- The typed surface in `workbook.ts` is the engine contract shared with the
  built-in Workbook engine: the editor swaps implementations without changing
  call sites.

The Linux host also registers `gnumeric.pickFile` and `gnumeric.printSheet`
from `dialogs.c`. GTK opens a display only when the app requests a chooser,
preview or print dialog. The `cell` command works without a display.

## Sheet operations

`renameSheet` updates formula references. `duplicateSheet` inserts a visible
copy after the source, and `moveSheet` takes the final zero-based index.
`deleteSheet` and `setSheetVisible` require another visible sheet before
removing or hiding a tab. `setSheetTabColor` accepts an RRGGBBAA number or
zero to clear the color. The browser document uses `findReference` and
`sheetPrefix` from the formula module when rewriting cell references.

## Editing text versus display text

`cellText` reports the full real value for the formula bar and in-cell
editing: Gnumeric's `gnm_cell_get_text_for_editing` semantics (full-precision
general number, percent as value*100 with `%`, dates with their time when
present, formulas verbatim) with no length limit. `cellDisplay` reports the
rendered grid text, including the General-number rule the grid uses. Editors
must fill the formula bar from `cellText` only; committing an untouched edit
must write the same text back, which keeps stored values at full precision.

## Build requirements

The module is declared in `native.json` with the `libspreadsheet-1.12`
pkg-config package plus the goffice dependency chain (`libgsf-1`,
`gmodule-2.0`, `gtk+-3.0`, `gdk-pixbuf-2.0`, `pango`, `cairo`, `gio-2.0`,
`gobject-2.0`, `glib-2.0`, `libxml-2.0`, `librsvg-2.0`). No dlopen: hosts
link the library directly. Where the system lacks development metadata for
the dependency chain, a support prefix (for example extracted .deb headers
with prefix-rewritten .pc files) supplies it through `PKG_CONFIG_PATH`.

## Notes

- Row/column shifts and clipboard pastes map libspreadsheet 1.12 semantics,
  where `sheet_insert_rows`, `sheet_delete_rows`, `sheet_insert_cols`,
  `sheet_delete_cols` and `clipboard_paste_region` report success as FALSE;
  the module exposes plain success/failure booleans to TypeScript.
- Saves are atomic (temporary file plus rename). `.ods` archives are
  repacked with the original number formats preserved.
- `.csv` files open through Gnumeric's CSV importer. `save` writes the first
  sheet for a `.csv` path, and `csvText()` returns the same CSV as text, for
  tools that print it instead of writing a file.
- `restore` keeps the document's kind, so an ODS document keeps its column
  widths after an undo.

## Browser provider

The `document` entry exposes `createDocument(sheets, services)` from portable
C. It holds sparse cells, styles, geometry, sheet objects, range copies and
undo snapshots. The editor supplies the CSV and formula module functions
and host callbacks. The calculation service accepts sheet names and tuples
of sheet, row, column and editing text. It evaluates them together using the
built-in Workbook C engine and returns the resulting values in input order.
Formatting a cell changes its display without replacing its editing text.

`native.json` selects `web.c` and `calculator.c` for Emscripten. Supply the
built-in engine include directory, a 16 MiB stack and the editor's browser
host script as in `apps/kryon/workbook/build-web.sh`. The web build needs
neither GTK nor libspreadsheet. The native `workbook` entry continues to use
libspreadsheet, including its importers, graph renderer and ODS writer.
