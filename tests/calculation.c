#include "../calculate.c"
#include <stdio.h>
#include <string.h>

// Exercise the web and Android calculator with real ZX inputs and references.
int main(void) {
  char long_text[4098];
  memset(long_text, 'x', sizeof long_text);
  long_text[0] = '\'';
  long_text[sizeof long_text - 1] = 0;
  char numeric[4098], formula[4098];
  memset(numeric, '0', sizeof numeric);
  memset(formula, 'x', sizeof formula);
  numeric[0] = formula[0] = long_text[0];
  numeric[4097] = formula[4097] = 0;
  formula[1] = '=';
  formula[1024] = formula[4096] = '"';
  formula[2048] = '\\';
  const char *cases[][2] = {{"'=IF(D5>20,\"yes\",\"no\")", "=IF(D5>20,\"yes\",\"no\")"},
                            {"=A1", "=IF(D5>20,\"yes\",\"no\")"},
                            {"''word", "'word"},
                            {"=A3", "'word"},
                            {"'0012", "0012"},
                            {"=A5", "0012"},
                            {"'TRUE", "TRUE"},
                            {"'", ""},
                            {"'a\"&1&\"b", "a\"&1&\"b"},
                            {"'Käse", "Käse"},
                            {long_text, long_text + 1},
                            {"=A11", long_text + 1},
                            {"'=a\"&1&\"b", "=a\"&1&\"b"},
                            {"=A13", "=a\"&1&\"b"},
                            {"=A7", "TRUE"},
                            {numeric, numeric + 1},
                            {"=A16", numeric + 1},
                            {formula, formula + 1},
                            {"=A18", formula + 1},
                            {"=1+2", "3"},
                            {"=SUM(A20:A20)", "3"},
                            {"='Sheet1'!A21*2", "6"},
                            {"='Sam''s shop'!A22+1", "7"}};
  const size_t count = sizeof cases / sizeof cases[0];
  ZxRuntime runtime = {0};
  zx_initialize(&runtime);
  ZxValue names[] = {zx_utf8(&runtime, "Sheet1"), zx_utf8(&runtime, "Sam's shop")};
  ZxValue args[] = {zx_array(&runtime, names, 2), zx_array(&runtime, NULL, 0)};
  for (size_t i = 0; i < count; i++) {
    ZxValue fields[] = {zx_number(i + 2 == count), zx_number(i), zx_number(0),
                        zx_utf8(&runtime, cases[i][0])};
    zx_set(&runtime, args[1], zx_number(i), zx_array(&runtime, fields, 4));
  }
  int failed = 0;
  for (int pass = 0; pass < 2; pass++) {
    ZxValue values = calculate(&runtime, zx_null(), args, 2);
    if (values.type != ZX_ARRAY || values.heap->length != count) {
      return 1;
    }
    for (size_t i = 0; i < count; i++) {
      ZxValue source = args[1].heap->items[i].heap->items[3];
      ZxValue value = values.heap->items[i];
      char *edit = zx_to_utf8(&runtime, source);
      char *text = zx_to_utf8(&runtime, value);
      if (strcmp(edit, cases[i][0]) || strcmp(text, cases[i][1]) ||
          value.type != (i + 4 >= count ? ZX_NUMBER : ZX_STRING)) {
        fprintf(stderr, "A%zu input [%.40s] result [%.40s] length %zu\n", i + 1, edit,
                text, strlen(text));
        failed = 1;
      }
      free(edit);
      free(text);
    }
  }
  zx_dispose(&runtime);
  return failed;
}
