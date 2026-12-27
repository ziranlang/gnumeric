#include "gnumeric.c"
#include <assert.h>

static ZxValue render(ZxRuntime *runtime, GnmBook *book, int chart, int width) {
  ZxValue image;
  assert(book_chart_png(runtime, book, 0, chart, width, 180, &image));
  return image;
}

int main(int argc, char **argv) {
  assert(argc == 2);
  ZxRuntime runtime = {0};
  zx_initialize(&runtime);
  GnmBook *book = book_open(argv[1]);
  assert(book && book_chart_count(book, 0) == 2);
  uint32_t start = runtime.program.resource_count;
  ZxValue left = render(&runtime, book, 0, 320);
  ZxValue right = render(&runtime, book, 1, 320);
  assert(render(&runtime, book, 0, 320).heap == left.heap);
  uint32_t before = runtime.program.resource_count;
  int unchanged = 0;
  for (int i = 0; i < 40; i++) {
    assert(book_set_cell(book, 0, 0, 0, i % 2 ? "17" : "41"));
    ZxValue a = render(&runtime, book, 0, 320);
    ZxValue b = render(&runtime, book, 1, 320);
    unchanged += a.heap == left.heap && b.heap == right.heap;
  }
  printf("Same-size charts distinct: %d, stable pairs: %d/40, added resources: %u\n",
         left.heap != right.heap, unchanged, runtime.program.resource_count - before);
  fflush(stdout);
  assert(left.heap != right.heap && unchanged == 40 &&
         runtime.program.resource_count == before);
  const ZxResource *a = &runtime.program.resources[before - 2];
  const ZxResource *b = &runtime.program.resources[before - 1];
  assert(a->length != b->length || memcmp(a->bytes, b->bytes, a->length));
  GBytes *original = g_bytes_new(a->bytes, a->length);
  ZxValue missing;
  assert(!book_chart_png(&runtime, book, 0, 2, 320, 180, &missing));
  assert(render(&runtime, book, 0, 400).heap != left.heap);
  GnmBook *peer = book_open(argv[1]);
  assert(peer);
  ZxValue other = render(&runtime, peer, 0, 320);
  assert(other.heap != left.heap);
  GnmSnapshot *snapshot = book_snapshot(book);
  assert(snapshot);
  before = runtime.program.resource_count;
  for (int i = 0; i < 20; i++) {
    assert(book_set_cell(book, 0, 1, 0, "500"));
    int changed = render(&runtime, book, 0, 320).heap != left.heap;
    changed += render(&runtime, book, 1, 320).heap != right.heap;
    assert(changed == 1);
    assert(book_restore_snapshot(book, snapshot));
    assert(render(&runtime, book, 0, 320).heap == left.heap);
    assert(render(&runtime, book, 1, 320).heap == right.heap);
    assert(render(&runtime, peer, 0, 320).heap == other.heap);
    assert(runtime.program.resource_count == before + 1);
  }
  snapshot_finalize(snapshot);
  for (int i = 0; i < 32; i++) {
    render(&runtime, book, 1, 500 + i);
    assert(render(&runtime, book, 0, 320).heap == left.heap);
  }
  assert(book->chart_count == CHART_CACHE_LIMIT);
  workbook_finalize(book);
  assert(render(&runtime, peer, 0, 320).heap == other.heap);
  workbook_finalize(peer);
  const ZxResource *saved = &runtime.program.resources[start];
  assert(saved->value.heap == left.heap);
  assert(saved->length == g_bytes_get_size(original));
  assert(!memcmp(saved->bytes, g_bytes_get_data(original, NULL), saved->length));
  g_bytes_unref(original);
  zx_dispose(&runtime);
  return 0;
}
