#include "gnumeric.c"
#include <assert.h>
#include <malloc.h>

int main(int argc, char **argv) {
  assert(argc == 3);
  for (int j = 1; j < 3; j++) {
    GnmBook *book = book_open(argv[j]);
    assert(book);
    GnmSnapshot *history[100];
    int count = j == 1 ? 100 : 8;
    size_t capacity = 0, encoded = 0;
    for (int i = 0; i < count; i++) {
      char value[10];
      snprintf(value, sizeof value, "%d", 4001 + i);
      assert(book_set_cell(book, 0, 0, 0, value));
      history[i] = book_snapshot(book);
      assert(history[i]);
      encoded += history[i]->length;
      capacity += malloc_usable_size(history[i]->bytes);
    }
    printf("%d snapshots: %zu encoded, %zu allocated, %zu excess\n", count, encoded,
           capacity, capacity - encoded);
    assert(capacity >= encoded && capacity - encoded < 64u * (unsigned)count);
    GnmClipboard *copy = book_copy_range(book, 0, 0, 0, 0, 1);
    assert(copy && copy->view && copy->sheet && copy->region);
    for (int i = count - 1; i >= 0; i--) {
      assert(book_restore_snapshot(book, history[i]));
      snapshot_release(history[i]);
      assert(!history[i]->bytes && !history[i]->uri && !history[i]->length &&
             !history[i]->cells);
      assert(!book_restore_snapshot(book, history[i]));
      snapshot_release(history[i]);
      snapshot_finalize(history[i]);
      char *text = book_cell_text(book, 0, 0, 0);
      assert(text && atoi(text) == 4001 + i);
      g_free(text);
    }
    assert(book_paste_range(book, 0, 0, 2, copy));
    clipboard_release(copy);
    assert(!copy->view && !copy->sheet && !copy->region && !copy->rows &&
           !copy->columns);
    assert(!book_paste_range(book, 0, 0, 2, copy));
    clipboard_release(copy);
    workbook_finalize(book);
    clipboard_finalize(copy);
  }
}
