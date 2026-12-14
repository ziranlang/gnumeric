#include "zx/runtime.h"

#include <gtk/gtk.h>
#include <stdlib.h>

static int available(void) {
  static int initialized;
  if (!initialized) {
    gtk_disable_setlocale();
    initialized = gtk_init_check(NULL, NULL);
  }
  return initialized;
}

static void close_dialog(GtkWidget *dialog) {
  gtk_widget_destroy(dialog);
  while (gtk_events_pending()) {
    gtk_main_iteration();
  }
}

static ZxValue pick_file(ZxRuntime *runtime, ZxValue self, const ZxValue *args,
                         size_t count) {
  (void)self;
  if (!available()) {
    return zx_null();
  }
  int save = zx_check_number(args, count, 0, "pickFile") != 0;
  char *path = zx_check_string(runtime, args, count, 1, NULL, "pickFile");
  GtkWidget *dialog = gtk_file_chooser_dialog_new(
      save ? "Save Workbook As" : "Open Workbook", NULL,
      save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel",
      GTK_RESPONSE_CANCEL, save ? "_Save" : "_Open", GTK_RESPONSE_ACCEPT, NULL);
  GtkFileChooser *chooser = GTK_FILE_CHOOSER(dialog);
  GtkFileFilter *filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "Spreadsheets (.gnumeric, .ods, .csv)");
  gtk_file_filter_add_pattern(filter, "*.gnumeric");
  gtk_file_filter_add_pattern(filter, "*.ods");
  gtk_file_filter_add_pattern(filter, "*.csv");
  gtk_file_chooser_add_filter(chooser, filter);
  if (g_path_is_absolute(path)) {
    char *folder = g_path_get_dirname(path);
    gtk_file_chooser_set_current_folder(chooser, folder);
    g_free(folder);
  }
  if (save) {
    char *name = g_path_get_basename(*path ? path : "Workbook.gnumeric");
    gtk_file_chooser_set_current_name(chooser, name);
    gtk_file_chooser_set_do_overwrite_confirmation(chooser, TRUE);
    g_free(name);
  }
  free(path);
  char *filename = NULL;
  if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
    filename = gtk_file_chooser_get_filename(chooser);
  }
  close_dialog(dialog);
  ZxValue value = zx_utf8(runtime, filename ? filename : "");
  g_free(filename);
  return value;
}

typedef struct {
  ZxRuntime *runtime;
  ZxValue lines;
  char *name;
  int rows;
  int columns;
  int rows_per_page;
  int columns_per_page;
} PrintSheet;

static int paginate(PrintSheet *sheet, double width, double height) {
  sheet->rows_per_page = MAX(1, (int)((height - 32) / 18));
  sheet->columns_per_page = MAX(1, (int)(width / 86));
  int down = (sheet->rows + sheet->rows_per_page - 1) / sheet->rows_per_page;
  int across = (sheet->columns + sheet->columns_per_page - 1) / sheet->columns_per_page;
  return down * across;
}

static void draw_page(PrintSheet *sheet, cairo_t *context, int page) {
  int across = (sheet->columns + sheet->columns_per_page - 1) / sheet->columns_per_page;
  int first_row = page / across * sheet->rows_per_page;
  int first_column = page % across * sheet->columns_per_page;
  int bottom = MIN(first_row + sheet->rows_per_page, sheet->rows);
  int right = MIN(first_column + sheet->columns_per_page, sheet->columns);
  PangoLayout *layout = pango_cairo_create_layout(context);
  PangoFontDescription *font = pango_font_description_from_string("Sans 10px");
  pango_layout_set_font_description(layout, font);
  pango_layout_set_single_paragraph_mode(layout, TRUE);
  pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
  pango_layout_set_text(layout, sheet->name, -1);
  cairo_set_source_rgb(context, 0, 0, 0);
  cairo_move_to(context, 0, 4);
  pango_cairo_show_layout(context, layout);
  pango_layout_set_width(layout, 80 * PANGO_SCALE);
  cairo_set_line_width(context, 0.5);
  for (int row = first_row; row < bottom; row++) {
    ZxValue line = sheet->lines.heap->items[row];
    for (int column = first_column; column < right; column++) {
      double left = (column - first_column) * 86;
      double top = 24 + (row - first_row) * 18;
      cairo_set_source_rgb(context, 0.7, 0.74, 0.78);
      cairo_rectangle(context, left, top, 86, 18);
      cairo_stroke(context);
      char *value = zx_to_utf8(sheet->runtime, line.heap->items[column]);
      pango_layout_set_text(layout, value, -1);
      free(value);
      cairo_move_to(context, left + 3, top + 2);
      cairo_set_source_rgb(context, 0, 0, 0);
      pango_cairo_show_layout(context, layout);
    }
  }
  pango_font_description_free(font);
  g_object_unref(layout);
}

static void begin_print(GtkPrintOperation *operation, GtkPrintContext *context,
                        gpointer data) {
  int pages = paginate(data, gtk_print_context_get_width(context),
                       gtk_print_context_get_height(context));
  gtk_print_operation_set_n_pages(operation, pages);
}

static void print_page(GtkPrintOperation *operation, GtkPrintContext *context, int page,
                       gpointer data) {
  (void)operation;
  draw_page(data, gtk_print_context_get_cairo_context(context), page);
}

static gboolean preview_page(GtkWidget *area, cairo_t *context, gpointer data) {
  (void)area;
  PrintSheet *sheet = data;
  double left, top, right, bottom;
  cairo_clip_extents(context, &left, &top, &right, &bottom);
  int pages = paginate(sheet, 540, 756);
  for (int page = MAX(0, (int)(top / 790)); page < pages && page * 790 < bottom;
       page++) {
    cairo_save(context);
    cairo_translate(context, 20, 20 + page * 790);
    cairo_rectangle(context, -10, -10, 560, 772);
    cairo_set_source_rgb(context, 1, 1, 1);
    cairo_fill(context);
    draw_page(sheet, context, page);
    cairo_restore(context);
  }
  return FALSE;
}

static int preview(PrintSheet *sheet) {
  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "Print Preview", NULL, GTK_DIALOG_MODAL, "_Close", GTK_RESPONSE_CANCEL, "_Print",
      GTK_RESPONSE_ACCEPT, NULL);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  GtkWidget *area = gtk_drawing_area_new();
  gtk_widget_set_size_request(area, 580, 790 * paginate(sheet, 540, 756));
  gtk_window_set_default_size(GTK_WINDOW(dialog), 620, 620);
  gtk_container_add(GTK_CONTAINER(scroll), area);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), scroll,
                     TRUE, TRUE, 0);
  g_signal_connect(area, "draw", G_CALLBACK(preview_page), sheet);
  gtk_widget_show_all(dialog);
  int response = gtk_dialog_run(GTK_DIALOG(dialog));
  close_dialog(dialog);
  return response == GTK_RESPONSE_ACCEPT;
}

static ZxValue print_sheet(ZxRuntime *runtime, ZxValue self, const ZxValue *args,
                           size_t count) {
  (void)self;
  if (count != 3 || args[1].type != ZX_ARRAY || !args[1].heap->length || !available()) {
    return zx_boolean(0);
  }
  PrintSheet sheet = {
      .runtime = runtime, .lines = args[1], .rows = (int)args[1].heap->length};
  for (int row = 0; row < sheet.rows; row++) {
    ZxValue line = sheet.lines.heap->items[row];
    if (line.type != ZX_ARRAY || !line.heap->length ||
        (row && (int)line.heap->length != sheet.columns)) {
      return zx_boolean(0);
    }
    sheet.columns = (int)line.heap->length;
  }
  int show = zx_check_number(args, count, 2, "printSheet") != 0;
  sheet.name = zx_check_string(runtime, args, count, 0, NULL, "printSheet");
  int success = 1;
  if (!show || preview(&sheet)) {
    GtkPrintOperation *operation = gtk_print_operation_new();
    gtk_print_operation_set_job_name(operation, sheet.name);
    gtk_print_operation_set_unit(operation, GTK_UNIT_POINTS);
    g_signal_connect(operation, "begin-print", G_CALLBACK(begin_print), &sheet);
    g_signal_connect(operation, "draw-page", G_CALLBACK(print_page), &sheet);
    success =
        gtk_print_operation_run(operation, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG,
                                NULL, NULL) != GTK_PRINT_OPERATION_RESULT_ERROR;
    g_object_unref(operation);
  }
  free(sheet.name);
  return zx_boolean(success);
}

void zx_gnumeric_register_dialogs(ZxRuntime *runtime) {
  zx_register_native(runtime, "gnumeric.pickFile", pick_file);
  zx_register_native(runtime, "gnumeric.printSheet", print_sheet);
}
