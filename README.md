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
