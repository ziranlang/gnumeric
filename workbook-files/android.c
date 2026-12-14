#include "android.h"

static ZxValue call(ZxRuntime *r, void *state, ZxValue request) {
  return zx_java_call(r, state, request);
}

void zx_workbook_files_prepare(ZxRuntime *r, void *platform) {
  zx_register_service(r, "workbook-files", call,
                      zx_java_service(platform, "com/ziran/modules/WorkbookFiles"),
                      zx_java_dispose);
}
