#include "zx/runtime.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <workbook__engine.h>

static ZxValue display(ZxRuntime *runtime, Workbook *book, int sheet, int row,
                       int column) {
  Sheet *page = &book->sheets[sheet];
  int index;
  if (!workbook__engine_CellSearch(page, (int64_t)row * 16384 + column, &index)) {
    return zx_utf8(runtime, "");
  }
  workbook__engine_Cell *cell = &page->cells[index];
  if (cell->cached_kind == 1 && isfinite(cell->cached_number)) {
    return zx_number(cell->cached_number);
  }
  if (cell->cached_kind == 2 && cell->cached_text) {
    return zx_utf8(runtime, (const char *)cell->cached_text);
  }
  int8_t buffer[128];
  workbook__engine_WorkbookCellDisplay(book, sheet, row, column, buffer, sizeof buffer);
  return zx_utf8(runtime, (const char *)buffer);
}

static int coordinate(ZxValue value, int limit) {
  return value.type == ZX_NUMBER && value.number >= 0 && value.number < limit &&
                 value.number == floor(value.number)
             ? (int)value.number
             : -1;
}

// The editor uses a leading apostrophe to force text. Keep plain text raw
// (the formula parser limits string constants), and quote ambiguous input
// using Excel string syntax so dependent formulas also receive text.
static int set_input(Workbook *book, int sheet, int row, int column, char *text) {
  char *quoted = NULL;
  if (*text == '\'') {
    text++;
    const char *first = text + strspn(text, " \t\r\n");
    if (!*first || strchr("=+-.0123456789#TtFf", *first)) {
      size_t length = strlen(text);
      if (length > (SIZE_MAX - 4) / 2 || !(quoted = malloc(length * 2 + 4))) {
        return 0;
      }
      char *out = quoted;
      *out++ = '=';
      *out++ = '"';
      for (; *text; text++) {
        if (*text == '"') *out++ = '"';
        *out++ = *text;
      }
      *out++ = '"';
      *out = 0;
      text = quoted;
    }
  }
  int ok = workbook__engine_WorkbookSetCell(book, sheet, row, column, (int8_t *)text);
  free(quoted);
  return ok;
}

static ZxValue calculate(ZxRuntime *runtime, ZxValue self, const ZxValue *args,
                         size_t count) {
  (void)self;
  if (count != 2 || args[0].type != ZX_ARRAY || args[1].type != ZX_ARRAY ||
      args[0].heap->length > 64) {
    return zx_null();
  }
  Workbook *book = workbook__engine_WorkbookNew();
  ZxValue result = zx_null();
  if (!book) {
    return result;
  }
  for (size_t index = 0; index < args[0].heap->length; index++) {
    char *name = zx_to_utf8(runtime, args[0].heap->items[index]);
    Sheet *page = workbook__engine_WorkbookAddSheet(book, (int8_t *)name);
    free(name);
    if (!page) {
      goto done;
    }
  }
  size_t length = args[1].heap->length;
  for (size_t index = 0; index < length; index++) {
    ZxValue item = args[1].heap->items[index];
    if (item.type != ZX_ARRAY || item.heap->length != 4) {
      goto done;
    }
    ZxValue *fields = item.heap->items;
    int sheet = coordinate(fields[0], book->sheet_count);
    int row = coordinate(fields[1], 16777216);
    int column = coordinate(fields[2], 16384);
    if (sheet < 0 || row < 0 || column < 0 || fields[3].type != ZX_STRING) {
      goto done;
    }
    char *text = zx_to_utf8(runtime, fields[3]);
    int success = text && set_input(book, sheet, row, column, text);
    free(text);
    if (!success) {
      goto done;
    }
  }
  workbook__engine_WorkbookEvaluate(book);
  result = zx_array(runtime, NULL, 0);
  for (size_t index = 0; index < length; index++) {
    ZxValue *fields = args[1].heap->items[index].heap->items;
    ZxValue source = fields[3];
    ZxValue value = source.heap->length && source.heap->text[0] == '\''
        ? zx_string(runtime, source.heap->text + 1, source.heap->length - 1)
        : display(runtime, book, (int)fields[0].number, (int)fields[1].number,
                  (int)fields[2].number);
    zx_set(runtime, result, zx_number(index), value);
  }
done:
  workbook__engine_WorkbookFree(book);
  return result;
}

#ifndef __ANDROID__
void zx_gnumeric_register_files(ZxRuntime *runtime);
#endif
void zx_gnumeric_register(ZxRuntime *runtime, void *host) {
  (void)host;
  zx_register_native(runtime, "gnumeric.calculate", calculate);
#ifndef __ANDROID__
  zx_gnumeric_register_files(runtime);
#endif
}
