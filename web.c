#include "zx/runtime.h"
#include <emscripten.h>
#include <stdlib.h>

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

void zx_gnumeric_register_files(ZxRuntime *runtime) {
  zx_register_native(runtime, "gnumeric.files", files);
}
