#include "zx/runtime.h"
#include <emscripten.h>
#include <math.h>
#include <stdlib.h>
#include <workbook__engine.h>

EM_JS_DEPS(workbook_dependencies, "$UTF8ToString,$lengthBytesUTF8,$stringToUTF8");

EM_JS(size_t, browser_request, (const char *operation, const char *payload), {
  Module.workbookReply =
      workbookRequest(UTF8ToString(operation), UTF8ToString(payload));
  return Module.workbookReply ? lengthBytesUTF8(Module.workbookReply) + 1 : 0;
});

EM_JS(void, browser_reply, (char *output, size_t size), {
  stringToUTF8(Module.workbookReply, output, size);
  Module.workbookReply = null;
});

static ZxValue files(ZxRuntime *runtime, ZxValue self, const ZxValue *args,
                     size_t count) {
  (void)self;
  char *operation = zx_check_string(runtime, args, count, 0, NULL, "files");
  char *payload = zx_check_string(runtime, args, count, 1, NULL, "files");
  size_t size = browser_request(operation, payload);
  free(operation);
  free(payload);
  if (!size) {
    return zx_utf8(runtime, "");
  }
  char *reply = malloc(size);
  if (!reply) {
    zx_error("Out of memory reading workbook");
  }
  browser_reply(reply, size);
  ZxValue result = zx_utf8(runtime, reply);
  free(reply);
  return result;
}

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
    int success =
        workbook__engine_WorkbookSetCell(book, sheet, row, column, (int8_t *)text);
    free(text);
    if (!success) {
      goto done;
    }
  }
  workbook__engine_WorkbookEvaluate(book);
  result = zx_array(runtime, NULL, 0);
  for (size_t index = 0; index < length; index++) {
    ZxValue *fields = args[1].heap->items[index].heap->items;
    ZxValue value = display(runtime, book, (int)fields[0].number, (int)fields[1].number,
                            (int)fields[2].number);
    zx_set(runtime, result, zx_number(index), value);
  }
done:
  workbook__engine_WorkbookFree(book);
  return result;
}

void zx_gnumeric_register(ZxRuntime *runtime, void *host) {
  (void)host;
  zx_register_native(runtime, "gnumeric.calculate", calculate);
  zx_register_native(runtime, "gnumeric.files", files);
}
