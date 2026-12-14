// Native sheet objects. Preserve unsupported objects and keep Gnumeric's own
// links, labels, formatting and offsets on objects that survive an edit.
#include <gnm-so-filled.h>
#include <gnm-so-line.h>
#include <sheet-object-widget.h>

static GType (*const drawing_types[])(void) = {gnm_so_filled_get_type,
                                               gnm_so_filled_get_type,
                                               sheet_widget_frame_get_type,
                                               gnm_so_line_get_type,
                                               gnm_so_line_get_type,
                                               sheet_widget_checkbox_get_type,
                                               sheet_widget_radio_button_get_type,
                                               sheet_widget_button_get_type,
                                               sheet_widget_scrollbar_get_type,
                                               sheet_widget_spinbutton_get_type,
                                               sheet_widget_slider_get_type,
                                               sheet_widget_list_get_type,
                                               sheet_widget_combo_get_type};

static int drawing_kind(SheetObject *object) {
  if (GNM_IS_SO_FILLED(object)) {
    gboolean oval = FALSE;
    g_object_get(object, "is-oval", &oval, NULL);
    return oval ? 1 : 0;
  }
  if (GNM_IS_SO_LINE(object)) {
    GOArrow *end = NULL;
    g_object_get(object, "end-arrow", &end, NULL);
    int kind = end && end->typ != GO_ARROW_NONE ? 4 : 3;
    if (end) {
      g_boxed_free(GO_ARROW_TYPE, end);
    }
    return kind;
  }
  for (size_t i = 2; i < G_N_ELEMENTS(drawing_types); i++) {
    if (G_OBJECT_TYPE(object) == drawing_types[i]()) {
      return (int)i;
    }
  }
  return -1;
}

static GPtrArray *drawing_list(Sheet *sheet) {
  GPtrArray *out = g_ptr_array_new();
  GSList *list = g_slist_reverse(g_slist_copy(sheet->sheet_objects));
  for (GSList *p = list; p; p = p->next) {
    if (drawing_kind(p->data) >= 0) {
      g_ptr_array_add(out, p->data);
    }
  }
  g_slist_free(list);
  return out;
}

static int drawing_value(SheetObject *object, int kind) {
  if (kind == 5 || kind == 6) {
    gboolean active = FALSE;
    g_object_get(object, "active", &active, NULL);
    return active;
  }
  if (kind >= 8 && kind <= 10) {
    GtkAdjustment *a = sheet_widget_adjustment_get_adjustment(object);
    return a ? (int)gtk_adjustment_get_value(a) : 0;
  }
  return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(object), "workbook-index"));
}

static ZxValue method_get_objects(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                  size_t n) {
  (void)fn;
  GnmBook *book = check_book(args, n, "getObjects");
  Sheet *sheet = book_sheet(book, (int)zx_check_number(args, n, 1, "getObjects"));
  ZxValue result = zx_array(r, NULL, 0);
  if (!sheet) {
    return result;
  }
  GPtrArray *list = drawing_list(sheet);
  for (guint i = 0; i < list->len; i++) {
    SheetObject *obj = g_ptr_array_index(list, i);
    int kind = drawing_kind(obj);
    GnmRange area = sheet_object_get_anchor(obj)->cell_bound;
    char *label = NULL;
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(obj), "text")) {
      g_object_get(obj, "text", &label, NULL);
    }
    ZxValue keys[] = {zx_utf8(r, "kind"),      zx_utf8(r, "row"),
                      zx_utf8(r, "column"),    zx_utf8(r, "endRow"),
                      zx_utf8(r, "endColumn"), zx_utf8(r, "value"),
                      zx_utf8(r, "label"),     zx_utf8(r, "nativeIndex")};
    ZxValue values[] = {zx_number(kind),
                        zx_number(area.start.row),
                        zx_number(area.start.col),
                        zx_number(area.end.row),
                        zx_number(area.end.col),
                        zx_number(drawing_value(obj, kind)),
                        zx_utf8(r, label       ? label
                                   : kind == 2 ? "Frame"
                                               : ""),
                        zx_number(i)};
    zx_set(r, result, zx_number(i), zx_object(r, keys, values, G_N_ELEMENTS(keys)));
    g_free(label);
  }
  g_ptr_array_free(list, TRUE);
  return result;
}

static int drawing_field(ZxRuntime *r, ZxValue item, const char *key) {
  ZxValue v = zx_get(r, item, zx_utf8(r, key));
  if (v.type != ZX_NUMBER || !isfinite(v.number) || v.number < 0 ||
      v.number > G_MAXINT) {
    return -1;
  }
  return (int)v.number;
}

static SheetObject *make_drawing(int kind, const char *label) {
  SheetObject *obj = kind == 1 ? g_object_new(GNM_SO_FILLED_TYPE, "is-oval", TRUE, NULL)
                               : g_object_new(drawing_types[kind](), NULL);
  if (kind == 2) {
    sheet_widget_frame_set_label(obj, label);
  }
  if (kind == 4) {
    GOArrow end;
    go_arrow_init_kite(&end, 8, 10, 3);
    g_object_set(obj, "end-arrow", &end, NULL);
  }
  if (kind == 5) {
    sheet_widget_checkbox_set_label(obj, label);
  }
  if (kind == 6) {
    sheet_widget_radio_button_set_label(obj, label);
  }
  if (kind == 7) {
    sheet_widget_button_set_label(obj, label);
  }
  if (kind >= 8 && kind <= 10) {
    sheet_widget_adjustment_set_details(obj, NULL, 0, 0, 100, 1, 10);
    if (kind != 9) {
      sheet_widget_adjustment_set_horizontal(obj, TRUE);
    }
  }
  return obj;
}

static void change_drawing_value(SheetObject *obj, int kind, int value) {
  if (kind == 5 || kind == 6) {
    g_object_set(obj, "active", value != 0, NULL);
  } else if (kind >= 8 && kind <= 10) {
    GtkAdjustment *a = sheet_widget_adjustment_get_adjustment(obj);
    if (a) {
      gtk_adjustment_set_value(a, value);
    }
  } else {
    g_object_set_data(G_OBJECT(obj), "workbook-index", GINT_TO_POINTER(value));
  }
}

static ZxValue method_set_objects(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                  size_t n) {
  (void)fn;
  GnmBook *book = check_book(args, n, "setObjects");
  Sheet *sheet = book_sheet(book, (int)zx_check_number(args, n, 1, "setObjects"));
  if (!sheet || n < 3 || args[2].type != ZX_ARRAY) {
    return zx_boolean(0);
  }
  GPtrArray *list = drawing_list(sheet);
  int count = drawing_field(r, args[2], "length");
  gboolean *keep = g_new0(gboolean, list->len);
  gboolean ok = count >= 0;
  // Validate the entire edit before detaching or changing any sheet object.
  for (int i = 0; i < count && ok; i++) {
    ZxValue item = zx_get(r, args[2], zx_number(i));
    int kind = drawing_field(r, item, "kind"),
        index = drawing_field(r, item, "nativeIndex");
    int row = drawing_field(r, item, "row"), col = drawing_field(r, item, "column");
    int end_row = drawing_field(r, item, "endRow"),
        end_col = drawing_field(r, item, "endColumn");
    ok = kind >= 0 && (guint)kind < G_N_ELEMENTS(drawing_types) && row >= 0 &&
         col >= 0 && end_row >= row && end_col >= col &&
         end_row < gnm_sheet_get_max_rows(sheet) &&
         end_col < gnm_sheet_get_max_cols(sheet);
    if (index >= 0) {
      ok = ok && (guint)index < list->len && !keep[index] &&
           drawing_kind(g_ptr_array_index(list, index)) == kind;
      if (ok) {
        keep[index] = TRUE;
      }
    }
  }
  for (int i = 0; i < count && ok; i++) {
    ZxValue item = zx_get(r, args[2], zx_number(i));
    int kind = drawing_field(r, item, "kind"),
        index = drawing_field(r, item, "nativeIndex");
    GnmRange area;
    area.start.row = drawing_field(r, item, "row");
    area.start.col = drawing_field(r, item, "column");
    area.end.row = drawing_field(r, item, "endRow");
    area.end.col = drawing_field(r, item, "endColumn");
    SheetObject *object;
    if (index < 0) {
      char *label = zx_to_utf8(r, zx_get(r, item, zx_utf8(r, "label")));
      object = make_drawing(kind, label);
      free(label);
      SheetObjectAnchor anchor;
      const double offsets[] = {0, 0, 1, 1};
      sheet_object_anchor_init(&anchor, &area, offsets,
                               GOD_ANCHOR_DIR_RIGHT | GOD_ANCHOR_DIR_DOWN,
                               GNM_SO_ANCHOR_TWO_CELLS);
      sheet_object_set_anchor(object, &anchor);
      sheet_object_set_sheet(object, sheet);
      g_object_unref(object);
    } else {
      object = g_ptr_array_index(list, index);
      SheetObjectAnchor anchor = *sheet_object_get_anchor(object);
      if (!range_equal(&anchor.cell_bound, &area)) {
        anchor.cell_bound = area;
        sheet_object_set_anchor(object, &anchor);
      }
    }
    int value = drawing_field(r, item, "value");
    if (value >= 0 && value != drawing_value(object, kind)) {
      change_drawing_value(object, kind, value);
    }
  }
  if (ok) {
    for (guint i = 0; i < list->len; i++) {
      if (!keep[i]) {
        sheet_object_clear_sheet(g_ptr_array_index(list, i));
      }
    }
  }
  g_free(keep);
  g_ptr_array_free(list, TRUE);
  return zx_boolean(ok && book_refresh(book));
}
