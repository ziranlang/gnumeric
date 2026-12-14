#include <ziran_value.h>

enum { MaxColumns = 16384, MaxRows = 16777216, MaxSheets = 64 };

static zx_value get(zx_value object, const char *name) {
  return zxv_get(object, zxv_string(name));
}

static void set(zx_value object, const char *name, zx_value value) {
  zxv_set(object, zxv_string(name), value);
}

static zx_value at(zx_value list, int index) {
  return zxv_get(list, zxv_number(index));
}

static int integer(zx_value list, int index) {
  return (int)zxv_as_number(at(list, index));
}

static int field(zx_value object, const char *name) {
  zx_value value = get(object, name);
  return zxv_is_number(value) ? (int)zxv_as_number(value) : 0;
}

static void push(zx_value list, zx_value value) {
  zxv_set(list, zxv_number(zxv_length(list)), value);
}

static zx_value clone(zx_value object) {
  return get(zxv_json_parse_safe(zxv_json_stringify(object)), "value");
}

static zx_value sheets(zx_value book) {
  return get(book, "sheets");
}

static zx_value page(zx_value book, zx_value args) {
  return zxv_get(sheets(book), at(args, 0));
}

static zx_value service(zx_value book, const char *name) {
  return get(get(book, "services"), name);
}

static zx_value names(zx_value book) {
  zx_value result = zxv_array(), all = sheets(book);
  for (int index = 0; index < zxv_length(all); index++) {
    push(result, get(at(all, index), "name"));
  }
  return result;
}

static int name_available(zx_value all, zx_value name, int except) {
  if (!zxv_length(name) || zxv_length(name) > 31) {
    return 0;
  }
  zx_value lower = zxv_method0(name, "toLowerCase");
  for (int i = 0; i < zxv_length(all); i++) {
    if (i != except &&
        zxv_equal(lower, zxv_method0(get(at(all, i), "name"), "toLowerCase"))) {
      return 0;
    }
  }
  return 1;
}

static zx_value add_sheet(zx_value book, zx_value args) {
  zx_value name = at(args, 0), all = sheets(book);
  if (zxv_length(all) >= MaxSheets || !name_available(all, name, -1)) {
    return zxv_boolean(0);
  }
  push(all, zxv_record("name", name, "visible", zxv_boolean(1), "cells", zxv_object(),
                       "hidden", zxv_object()));
  return zxv_boolean(1);
}

static zx_value count_sheets(zx_value book, zx_value args) {
  return zxv_number(zxv_length(sheets(book)));
}

static zx_value sheet_name(zx_value book, zx_value args) {
  return get(page(book, args), "name");
}

static zx_value visible(zx_value book, zx_value args) {
  return get(page(book, args), "visible");
}

static int another_visible(zx_value all, int target) {
  for (int i = 0; i < zxv_length(all); i++) {
    if (i != target && zxv_truth(get(at(all, i), "visible"))) {
      return 1;
    }
  }
  return 0;
}

static zx_value set_visible(zx_value book, zx_value args) {
  if (!zxv_truth(page(book, args)) ||
      (!zxv_truth(at(args, 1)) && !another_visible(sheets(book), integer(args, 0)))) {
    return zxv_boolean(0);
  }
  set(page(book, args), "visible", at(args, 1));
  return zxv_boolean(1);
}

static zx_value set_tab_color(zx_value book, zx_value args) {
  zx_value sheet = page(book, args), color = at(args, 1);
  if (!zxv_truth(sheet)) {
    return zxv_boolean(0);
  }
  set(sheet, "tabColor",
      zxv_truth(color) ? zxv_record("hasBg", zxv_boolean(1), "bgRgba", color, "hasFg",
                                    zxv_boolean(0), "fgRgba", zxv_number(0))
                       : zxv_null());
  return zxv_boolean(1);
}

// Rewrite only parsed references to the target. Keep string literals, range
// endpoints and absolute markers intact, even when a name contains a quote.
static void rewrite_sheet_refs(zx_value book, int target, zx_value prefix) {
  zx_value all = sheets(book), old_names = names(book);
  for (int i = 0; i < zxv_length(all); i++) {
    zx_value cells = get(at(all, i), "cells"), keys = zxv_keys(cells);
    for (int k = 0; k < zxv_length(keys); k++) {
      zx_value item = zxv_get(cells, at(keys, k));
      if (!zxv_truth(item)) {
        continue;
      }
      zx_value source = get(item, "text");
      if (zxv_char_code(source, 0) != '=') {
        continue;
      }
      zx_value result = zxv_string("");
      int from = 0, pos = 1;
      while (pos < zxv_length(source)) {
        zx_value ref = zxv_call3(service(book, "findReference"), source,
                                 zxv_number(pos), old_names);
        if (!zxv_truth(ref)) {
          break;
        }
        pos = field(ref, "end");
        if (field(ref, "sheet") != target) {
          continue;
        }
        result = zxv_concat(
            result, zxv_method2(source, "slice", zxv_number(from), get(ref, "start")));
        from = pos;
        if (zxv_truth(prefix)) {
          while (from > field(ref, "start") && zxv_char_code(source, from - 1) != '!') {
            from--;
          }
          result = zxv_concat(result, prefix);
        } else {
          result = zxv_concat(result, zxv_string("#REF!"));
        }
      }
      if (from) {
        set(item, "text",
            zxv_concat(result, zxv_method1(source, "slice", zxv_number(from))));
      }
    }
  }
}

static zx_value rename_sheet(zx_value book, zx_value args) {
  int index = integer(args, 0);
  zx_value name = at(args, 1);
  if (!zxv_truth(page(book, args)) || !name_available(sheets(book), name, index)) {
    return zxv_boolean(0);
  }
  rewrite_sheet_refs(book, index, zxv_call1(service(book, "sheetPrefix"), name));
  set(page(book, args), "name", name);
  return zxv_boolean(1);
}

static zx_value duplicate_sheet(zx_value book, zx_value args) {
  zx_value all = sheets(book), name = at(args, 1), next = zxv_array();
  if (zxv_length(all) >= MaxSheets || !zxv_truth(page(book, args)) ||
      !name_available(all, name, -1)) {
    return zxv_boolean(0);
  }
  zx_value copy = clone(page(book, args));
  if (!zxv_truth(copy)) {
    return zxv_boolean(0);
  }
  set(copy, "name", name);
  set(copy, "visible", zxv_boolean(1));
  for (int i = 0; i < zxv_length(all); i++) {
    push(next, at(all, i));
    if (i == integer(args, 0)) {
      push(next, copy);
    }
  }
  set(book, "sheets", next);
  return zxv_boolean(1);
}

static zx_value move_sheet(zx_value book, zx_value args) {
  zx_value all = sheets(book), target = page(book, args);
  int from = integer(args, 0), to = integer(args, 1);
  if (!zxv_truth(target) || to < 0 || to >= zxv_length(all)) {
    return zxv_boolean(0);
  }
  int step = from < to ? 1 : -1;
  for (int i = from; i != to; i += step) {
    zxv_set(all, zxv_number(i), at(all, i + step));
  }
  zxv_set(all, zxv_number(to), target);
  return zxv_boolean(1);
}

static zx_value delete_sheet(zx_value book, zx_value args) {
  zx_value all = sheets(book), next = zxv_array();
  int index = integer(args, 0);
  if (!zxv_truth(page(book, args)) || !another_visible(all, index)) {
    return zxv_boolean(0);
  }
  rewrite_sheet_refs(book, index, zxv_null());
  for (int i = 0; i < zxv_length(all); i++) {
    if (i != index) {
      push(next, at(all, i));
    }
  }
  set(book, "sheets", next);
  return zxv_boolean(1);
}

static zx_value column_hidden(zx_value book, zx_value args) {
  zx_value map = get(page(book, args), "hiddenColumns");
  return zxv_boolean(zxv_truth(map) && zxv_truth(zxv_get(map, at(args, 1))));
}

static double size_points(zx_value sheet, int vertical, zx_value position) {
  zx_value sizes = get(sheet, vertical ? "heights" : "widths");
  zx_value size = zxv_truth(sizes) ? zxv_get(sizes, position) : zxv_undefined();
  if (!zxv_is_number(size)) {
    size = get(sheet, vertical ? "defaultHeight" : "defaultWidth");
  }
  return zxv_is_number(size) ? zxv_as_number(size) : 0;
}

static zx_value row_height(zx_value book, zx_value args) {
  return zxv_number(size_points(page(book, args), 1, at(args, 1)) * 96 / 72);
}

static zx_value column_width(zx_value book, zx_value args) {
  return zxv_number(size_points(page(book, args), 0, at(args, 1)) * 96 / 72);
}

static zx_value distance(zx_value book, zx_value args, int vertical) {
  int from = integer(args, 1), to = integer(args, 2);
  zx_value sheet = page(book, args),
           hidden = get(sheet, vertical ? "hidden" : "hiddenColumns");
  double sum = 0;
  for (int pos = from; pos < to; pos++) {
    if (!zxv_truth(hidden) || !zxv_truth(zxv_get(hidden, zxv_number(pos)))) {
      double points = size_points(sheet, vertical, zxv_number(pos));
      sum += points > 0 ? points : vertical ? 16.5 : 72;
    }
  }
  return zxv_number(sum);
}

static zx_value column_distance(zx_value book, zx_value args) {
  return distance(book, args, 0);
}

static zx_value row_distance(zx_value book, zx_value args) {
  return distance(book, args, 1);
}

static zx_value tab_color(zx_value book, zx_value args) {
  zx_value value = get(page(book, args), "tabColor");
  return zxv_truth(value) ? value : zxv_null();
}

static zx_value row_hidden(zx_value book, zx_value args) {
  return zxv_boolean(zxv_truth(zxv_get(get(page(book, args), "hidden"), at(args, 1))));
}

static zx_value hide_rows(zx_value book, zx_value args) {
  zx_value hidden = get(page(book, args), "hidden");
  int start = integer(args, 1), end = integer(args, 2);
  for (int row = start; row <= end; row++) {
    zxv_set(hidden, zxv_number(row), at(args, 3));
  }
  return zxv_boolean(1);
}

static zx_value key(int row, int column) {
  return zxv_to_string(zxv_number((double)row * MaxColumns + column));
}

static zx_value cell(zx_value sheet, int row, int column, int create) {
  zx_value cells = get(sheet, "cells"), id = key(row, column);
  zx_value item = zxv_get(cells, id);
  if (create && !zxv_truth(item)) {
    item = zxv_record("row", zxv_number(row), "column", zxv_number(column), "text",
                      zxv_string(""));
    zxv_set(cells, id, item);
  }
  return item;
}

static zx_value selected(zx_value book, zx_value args) {
  return cell(page(book, args), integer(args, 1), integer(args, 2), 0);
}

static zx_value text(zx_value book, zx_value args) {
  zx_value item = selected(book, args);
  return zxv_truth(item) ? get(item, "text") : zxv_string("");
}

static zx_value set_cell(zx_value book, zx_value args) {
  int row = integer(args, 1), column = integer(args, 2);
  if (row < 0 || row >= MaxRows || column < 0 || column >= MaxColumns) {
    return zxv_boolean(0);
  }
  zx_value item = cell(page(book, args), row, column, 1);
  set(item, "text", at(args, 3));
  return zxv_boolean(1);
}

static zx_value extent(zx_value sheet, const char *dimension) {
  zx_value cells = get(sheet, "cells"), keys = zxv_keys(cells);
  int maximum = 0;
  for (int index = 0; index < zxv_length(keys); index++) {
    zx_value item = zxv_get(cells, at(keys, index));
    if (zxv_truth(item) && zxv_truth(get(item, "text")) &&
        field(item, dimension) > maximum) {
      maximum = field(item, dimension);
    }
  }
  return zxv_number(maximum + 1);
}

static zx_value rows(zx_value book, zx_value args) {
  return extent(page(book, args), "row");
}

static zx_value columns(zx_value book, zx_value args) {
  return extent(page(book, args), "column");
}

static zx_value count_cells(zx_value book, zx_value args) {
  int count = 0;
  zx_value all = sheets(book);
  for (int index = 0; index < zxv_length(all); index++) {
    count += zxv_length(zxv_keys(get(at(all, index), "cells")));
  }
  return zxv_number(count);
}

// Keep calculation results separate from the editable cells and undo snapshots.
static zx_value evaluate(zx_value book, zx_value args) {
  zx_value all = sheets(book), input = zxv_array(), values = zxv_array();
  for (int index = 0; index < zxv_length(all); index++) {
    zx_value cells = get(at(all, index), "cells"), keys = zxv_keys(cells);
    push(values, zxv_object());
    for (int pos = 0; pos < zxv_length(keys); pos++) {
      zx_value item = zxv_get(cells, at(keys, pos));
      if (zxv_truth(item) && zxv_truth(get(item, "text"))) {
        push(input, zxv_list(zxv_number(index), get(item, "row"), get(item, "column"),
                             get(item, "text")));
      }
    }
  }
  zx_value output = zxv_call2(service(book, "calculate"), names(book), input);
  if (!zxv_is_array(output) || zxv_length(output) != zxv_length(input)) {
    zxv_throw(zxv_error(zxv_string("Workbook calculation failed")));
  }
  for (int index = 0; index < zxv_length(input); index++) {
    zx_value entry = at(input, index);
    zxv_set(at(values, integer(entry, 0)), key(integer(entry, 1), integer(entry, 2)),
            at(output, index));
  }
  set(book, "values", values);
  set(book, "revision", zxv_number(field(book, "revision") + 1));
  return zxv_undefined();
}

static zx_value revision(zx_value book, zx_value args) {
  return get(book, "revision");
}

static zx_value style(zx_value book, zx_value args) {
  zx_value item = selected(book, args);
  return zxv_truth(item) && zxv_truth(get(item, "style")) ? get(item, "style")
                                                          : zxv_null();
}

static zx_value display(zx_value book, zx_value args) {
  zx_value map = zxv_get(get(book, "values"), at(args, 0));
  if (!zxv_truth(map)) {
    return zxv_string("");
  }
  zx_value value = zxv_get(map, key(integer(args, 1), integer(args, 2)));
  if (!zxv_is_number(value)) {
    return zxv_is_string(value) ? value : zxv_string("");
  }
  zx_value look = style(book, args);
  if (zxv_truth(look) && field(look, "format") > 520) {
    return zxv_call2(service(book, "formatNumber"), value, look);
  }
  return zxv_call1(service(book, "numberText"), value);
}

static zx_value constant(zx_value value, zx_value args) {
  return value;
}

static zx_value get_objects(zx_value book, zx_value args) {
  zx_value objects = get(page(book, args), "objects");
  return zxv_is_array(objects) ? clone(objects) : zxv_array();
}

static zx_value set_objects(zx_value book, zx_value args) {
  zx_value objects = at(args, 1);
  if (!zxv_is_array(objects)) {
    return zxv_boolean(0);
  }
  set(page(book, args), "objects", clone(objects));
  return zxv_boolean(1);
}

static zx_value cell_style(zx_value item) {
  zx_value look = get(item, "style");
  if (!zxv_truth(look)) {
    look = zxv_record("fontSize", zxv_number(10), "fontName", zxv_string("Noto Sans"),
                      "format", zxv_number(520), "alignH", zxv_number(0));
    set(item, "style", look);
  }
  return look;
}

static int overlaps(zx_value range, int top, int left, int bottom, int right) {
  return field(range, "startRow") <= bottom && field(range, "endRow") >= top &&
         field(range, "startCol") <= right && field(range, "endCol") >= left;
}

static zx_value cell_merge(zx_value book, zx_value args) {
  zx_value ranges = get(page(book, args), "merges");
  if (zxv_truth(ranges)) {
    int row = integer(args, 1), column = integer(args, 2);
    for (int index = 0; index < zxv_length(ranges); index++) {
      zx_value range = at(ranges, index);
      if (overlaps(range, row, column, row, column)) {
        return range;
      }
    }
  }
  return zxv_null();
}

static zx_value merge_range(zx_value sheet, zx_value args, int merge) {
  int top = integer(args, 1), left = integer(args, 2), bottom = integer(args, 3),
      right = integer(args, 4);
  zx_value ranges = get(sheet, "merges"), result = zxv_array();
  int found = 0;
  if (zxv_truth(ranges)) {
    for (int index = 0; index < zxv_length(ranges); index++) {
      zx_value range = at(ranges, index);
      if (overlaps(range, top, left, bottom, right)) {
        found = 1;
      } else {
        push(result, range);
      }
    }
  }
  if (merge) {
    if (found || (top == bottom && left == right)) {
      return zxv_boolean(0);
    }
    push(result, zxv_record("startRow", at(args, 1), "startCol", at(args, 2), "endRow",
                            at(args, 3), "endCol", at(args, 4)));
    zx_value cells = get(sheet, "cells"), keys = zxv_keys(cells);
    for (int index = 0; index < zxv_length(keys); index++) {
      zx_value item = zxv_get(cells, at(keys, index));
      if (!zxv_truth(item)) {
        continue;
      }
      int row = field(item, "row"), column = field(item, "column");
      if ((row != top || column != left) && row >= top && row <= bottom &&
          column >= left && column <= right) {
        set(item, "text", zxv_string(""));
      }
    }
  } else if (!found) {
    return zxv_boolean(0);
  }
  set(sheet, "merges", result);
  return zxv_boolean(1);
}

static int apply_format(zx_value look, zx_value first, int command) {
  if (command >= 500 && command <= 502) {
    const char *name = command == 500   ? "bold"
                       : command == 501 ? "italic"
                                        : "underline";
    set(look, name, zxv_boolean(!zxv_truth(get(first, name))));
  } else if (command == 503 || command == 504) {
    int size = field(first, "fontSize") + (command == 503 ? 2 : -2);
    set(look, "fontSize", zxv_number(size < 6 ? 6 : size > 72 ? 72 : size));
  } else if (command >= 510 && command <= 512) {
    set(look, "alignH", zxv_number(command == 510 ? 2 : command == 511 ? 8 : 4));
  } else if (command == 515 || command == 516) {
    set(look, "alignH", zxv_number(2));
    int indent = field(first, "indent") + (command == 515 ? -1 : 1);
    set(look, "indent", zxv_number(indent < 0 ? 0 : indent > 15 ? 15 : indent));
  } else if (command == 517) {
    set(look, "wrap", zxv_boolean(!zxv_truth(get(first, "wrap"))));
  } else if (command == 518) {
    set(look, "alignH", zxv_number(field(first, "alignH") == 64 ? 0 : 64));
  } else if (command >= 580 && command <= 582) {
    static const int alignments[] = {1, 4, 2};
    set(look, "alignV", zxv_number(alignments[command - 580]));
  } else if (command == 583 || command == 584) {
    int script = command == 583 ? 1 : -1;
    set(look, "script", zxv_number(field(first, "script") == script ? 0 : script));
  } else if (command == 527 || command == 528) {
    int format = field(look, "format");
    int digits = format == 520                        ? 0
                 : zxv_is_number(get(look, "digits")) ? field(look, "digits")
                                                      : 2;
    digits += command == 527 ? 1 : -1;
    if (format != 522 && format != 523 && format != 525) {
      set(look, "format", zxv_number(521));
    }
    set(look, "digits", zxv_number(digits < 0 ? 0 : digits > 15 ? 15 : digits));
  } else if (command >= 570 && command <= 575) {
    static const char *widths[] = {"borderTopWidth", "borderBottomWidth",
                                   "borderLeftWidth", "borderRightWidth"};
    static const char *colors[] = {"borderTopRgba", "borderBottomRgba",
                                   "borderLeftRgba", "borderRightRgba"};
    for (int side = 0; side < 4; side++) {
      if (command <= 571 || command == 572 + side) {
        set(look, widths[side], zxv_number(command == 570 ? 0 : 1));
        set(look, colors[side], zxv_number(0x243449ff));
      }
    }
  } else if (command >= 520 && command <= 526) {
    set(look, "format", zxv_number(command));
    set(look, "digits", zxv_number(2));
  } else if (command >= 530 && command <= 535) {
    static const double inks[] = {0x000000ff, 0xc62828ff, 0x168a42ff,
                                  0x2457d6ff, 0xffffffff, 0x843bb5ff};
    set(look, "hasFg", zxv_boolean(1));
    set(look, "fgRgba", zxv_number(inks[command - 530]));
  } else if (command >= 540 && command <= 545) {
    static const double fills[] = {0xffffffff, 0xffec99ff, 0xb8e8c4ff,
                                   0xb9d8ffff, 0xdac5f4ff, 0xf7c8c8ff};
    set(look, "hasBg", zxv_boolean(command != 540));
    set(look, "bgRgba", zxv_number(fills[command - 540]));
  } else if (command >= 550 && command <= 552) {
    set(look, "fontName",
        zxv_string(command == 550   ? "Noto Sans"
                   : command == 551 ? "Noto Serif"
                                    : "DejaVu Sans Mono"));
  } else if (command >= 560 && command <= 564) {
    static const int sizes[] = {10, 12, 14, 18, 24};
    set(look, "fontSize", zxv_number(sizes[command - 560]));
  } else {
    return 0;
  }
  return 1;
}

static zx_value format_range(zx_value book, zx_value args) {
  int top = integer(args, 1), left = integer(args, 2), bottom = integer(args, 3),
      right = integer(args, 4);
  if (top < 0 || left < 0 || bottom >= MaxRows || right >= MaxColumns ||
      (double)(bottom - top + 1) * (right - left + 1) > 100000) {
    return zxv_boolean(0);
  }
  zx_value sheet = page(book, args);
  if (zxv_length(args) == 6 && (integer(args, 5) == 513 || integer(args, 5) == 514)) {
    return merge_range(sheet, args, integer(args, 5) == 513);
  }
  zx_value first = clone(cell_style(cell(sheet, top, left, 1)));
  for (int row = top; row <= bottom; row++) {
    for (int column = left; column <= right; column++) {
      zx_value look = cell_style(cell(sheet, row, column, 1));
      if (zxv_length(args) == 8) {
        set(look, "hasBg", zxv_boolean(zxv_truth(at(args, 5))));
        set(look, "bgRgba", at(args, 5));
        set(look, "hasFg", zxv_boolean(zxv_truth(at(args, 6))));
        set(look, "fgRgba", at(args, 6));
        set(look, "bold", at(args, 7));
      } else if (!apply_format(look, first, integer(args, 5))) {
        return zxv_boolean(0);
      }
    }
  }
  return zxv_boolean(1);
}

static zx_value copy_range(zx_value book, zx_value args) {
  int top = integer(args, 1), left = integer(args, 2), bottom = integer(args, 3),
      right = integer(args, 4);
  zx_value sheet = page(book, args), items = zxv_array();
  for (int row = top; row <= bottom; row++) {
    for (int column = left; column <= right; column++) {
      zx_value item = cell(sheet, row, column, 0);
      push(items, zxv_truth(item) ? item : zxv_null());
    }
  }
  return zxv_record("items", clone(items), "top", zxv_number(top), "left",
                    zxv_number(left), "rows",
                    zxv_bind(constant, zxv_number(bottom - top + 1)), "columns",
                    zxv_bind(constant, zxv_number(right - left + 1)));
}

static zx_value paste_range(zx_value book, zx_value args) {
  zx_value clipboard = at(args, 3), items = clone(get(clipboard, "items"));
  int width = (int)zxv_as_number(zxv_method0(clipboard, "columns"));
  int height = (int)zxv_as_number(zxv_method0(clipboard, "rows"));
  int top = integer(args, 1), left = integer(args, 2);
  if (top + height > MaxRows || left + width > MaxColumns) {
    return zxv_boolean(0);
  }
  zx_value cells = get(page(book, args), "cells");
  for (int index = 0; index < zxv_length(items); index++) {
    int row = top + index / width, column = left + index % width;
    zx_value item = at(items, index);
    if (zxv_truth(item)) {
      zx_value source = get(item, "text");
      if (zxv_char_code(source, 0) == '=') {
        set(item, "text",
            zxv_call3(service(book, "relocate"), source,
                      zxv_number(top - field(clipboard, "top")),
                      zxv_number(left - field(clipboard, "left"))));
      }
      set(item, "row", zxv_number(row));
      set(item, "column", zxv_number(column));
    }
    zxv_set(cells, key(row, column), item);
  }
  return zxv_boolean(1);
}

static int shift(int index, int start, int count) {
  if (index < start) {
    return index;
  }
  return index + count < start ? -1 : index + count;
}

// Insertion and deletion move absolute addresses as well as relative ones.
// A partially deleted range retains the portion on the surviving side.
static zx_value shifted_formula(zx_value book, zx_value source, zx_value sheet_names,
                                int home, zx_value args) {
  int from = 1, target = integer(args, 0), start = integer(args, 1),
      count = integer(args, 2);
  int vertical = zxv_truth(at(args, 3));
  if (!zxv_truth(at(args, 4))) {
    count = -count;
  }
  zx_value result = zxv_string("=");
  while (from < zxv_length(source)) {
    zx_value ref = zxv_call3(service(book, "findReference"), source, zxv_number(from),
                             sheet_names);
    if (!zxv_truth(ref)) {
      break;
    }
    int sheet = field(ref, "sheet"), end = field(ref, "end");
    if (sheet != target && !(sheet == -1 && home == target)) {
      result = zxv_concat(
          result, zxv_method2(source, "slice", zxv_number(from), zxv_number(end)));
      from = end;
      continue;
    }
    int first = field(ref, vertical ? "firstRow" : "firstColumn");
    int last = field(ref, vertical ? "lastRow" : "lastColumn");
    int low = shift(first, start, count), high = shift(last, start, count);
    if (low == -1 && high == -1) {
      result = zxv_concat(
          result, zxv_method2(source, "slice", zxv_number(from), get(ref, "start")));
      result = zxv_concat(result, zxv_string("#REF!"));
    } else {
      int corner = end;
      while (corner > field(ref, "start") && zxv_char_code(source, corner - 1) != '!') {
        corner--;
      }
      int second = 0;
      for (int pos = corner; pos < end;) {
        int code = (int)zxv_char_code(source, pos);
        if (code == ':') {
          second = 1;
        }
        int digit = code >= '0' && code <= '9';
        if (code == '$' || code == ':' || vertical != digit) {
          pos++;
          continue;
        }
        result = zxv_concat(
            result, zxv_method2(source, "slice", zxv_number(from), zxv_number(pos)));
        int next = second ? high : low;
        if (next == -1) {
          next = second ? start - 1 : start;
        }
        zx_value part = vertical
                            ? zxv_to_string(zxv_number(next + 1))
                            : zxv_call1(service(book, "columnName"), zxv_number(next));
        result = zxv_concat(result, part);
        while (pos < end) {
          code = (int)zxv_char_code(source, pos);
          if (code == ':' || code == '$' || vertical != (code >= '0' && code <= '9')) {
            break;
          }
          pos++;
        }
        from = pos;
      }
      result = zxv_concat(
          result, zxv_method2(source, "slice", zxv_number(from), zxv_number(end)));
    }
    from = end;
  }
  return zxv_concat(result, zxv_method1(source, "slice", zxv_number(from)));
}

static void shift_map(zx_value sheet, const char *name, int start, int count) {
  zx_value entries = get(sheet, name);
  if (!zxv_truth(entries)) {
    return;
  }
  zx_value keys = zxv_keys(entries), result = zxv_object();
  for (int index = 0; index < zxv_length(keys); index++) {
    zx_value label = at(keys, index);
    int position = 0;
    for (int digit = 0; digit < zxv_length(label); digit++) {
      position = position * 10 + (int)zxv_char_code(label, digit) - '0';
    }
    int next = shift(position, start, count);
    if (next >= 0) {
      zxv_set(result, zxv_number(next), zxv_get(entries, label));
    }
  }
  set(sheet, name, result);
}

static void shift_ranges(zx_value sheet, int vertical, int start, int count,
                         int objects) {
  const char *name = objects ? "objects" : "merges";
  zx_value ranges = get(sheet, name);
  if (!zxv_truth(ranges)) {
    return;
  }
  zx_value result = zxv_array();
  const char *first =
      objects ? (vertical ? "row" : "column") : (vertical ? "startRow" : "startCol");
  const char *last = vertical ? "endRow" : (objects ? "endColumn" : "endCol");
  for (int index = 0; index < zxv_length(ranges); index++) {
    zx_value range = at(ranges, index);
    int low = shift(field(range, first), start, count),
        high = shift(field(range, last), start, count);
    if (low == -1 && high == -1) {
      continue;
    }
    set(range, first, zxv_number(low == -1 ? start : low));
    set(range, last, zxv_number(high == -1 ? start - 1 : high));
    if (objects || field(range, "startRow") != field(range, "endRow") ||
        field(range, "startCol") != field(range, "endCol")) {
      push(result, range);
    }
  }
  set(sheet, name, result);
}

static zx_value edit_structure(zx_value book, zx_value args) {
  zx_value all = clone(sheets(book)), sheet_names = names(book);
  int target = integer(args, 0), start = integer(args, 1), count = integer(args, 2);
  int vertical = zxv_truth(at(args, 3));
  if (!zxv_truth(at(args, 4))) {
    count = -count;
  }
  for (int index = 0; index < zxv_length(all); index++) {
    zx_value sheet = at(all, index), cells = get(sheet, "cells"),
             keys = zxv_keys(cells), moved = zxv_object();
    for (int pos = 0; pos < zxv_length(keys); pos++) {
      zx_value item = zxv_get(cells, at(keys, pos));
      if (!zxv_truth(item)) {
        continue;
      }
      if (index == target) {
        const char *dimension = vertical ? "row" : "column";
        int next = shift(field(item, dimension), start, count);
        if (next < 0) {
          continue;
        }
        if (next >= (vertical ? MaxRows : MaxColumns)) {
          return zxv_boolean(0);
        }
        set(item, dimension, zxv_number(next));
      }
      zx_value source = get(item, "text");
      if (zxv_char_code(source, 0) == '=') {
        set(item, "text", shifted_formula(book, source, sheet_names, index, args));
      }
      zxv_set(moved, key(field(item, "row"), field(item, "column")), item);
    }
    set(sheet, "cells", moved);
    if (index == target) {
      shift_map(sheet, vertical ? "hidden" : "hiddenColumns", start, count);
      shift_map(sheet, vertical ? "heights" : "widths", start, count);
      shift_ranges(sheet, vertical, start, count, 0);
      shift_ranges(sheet, vertical, start, count, 1);
    }
  }
  set(book, "sheets", all);
  return zxv_boolean(1);
}

static zx_value snapshot(zx_value book, zx_value args) {
  return zxv_record("source", zxv_json_stringify(sheets(book)), "cells",
                    zxv_bind(constant, count_cells(book, args)), "uri",
                    zxv_bind(constant, zxv_string("")));
}

static zx_value restore(zx_value book, zx_value args) {
  zx_value data = zxv_json_parse_safe(get(at(args, 0), "source"));
  if (!zxv_truth(get(data, "ok"))) {
    return zxv_boolean(0);
  }
  set(book, "sheets", get(data, "value"));
  evaluate(book, args);
  return zxv_boolean(1);
}

static zx_value save(zx_value book, zx_value args) {
  return zxv_call2(service(book, "save"), at(args, 0), sheets(book));
}

static zx_value csv(zx_value book, zx_value args) {
  zx_value table = zxv_array(), sheet = at(sheets(book), 0);
  int height = (int)zxv_as_number(extent(sheet, "row"));
  int width = (int)zxv_as_number(extent(sheet, "column"));
  if ((double)height * width > 2000000) {
    return zxv_null();
  }
  for (int row = 0; row < height; row++) {
    zx_value line = zxv_array();
    for (int column = 0; column < width; column++) {
      push(line,
           display(book, zxv_list(zxv_number(0), zxv_number(row), zxv_number(column))));
    }
    push(table, line);
  }
  return zxv_call2(service(book, "format"), table, zxv_string(","));
}

static void resolve_shared(zx_value book) {
  zx_value all = sheets(book);
  for (int index = 0; index < zxv_length(all); index++) {
    zx_value cells = get(at(all, index), "cells"), keys = zxv_keys(cells);
    for (int pos = 0; pos < zxv_length(keys); pos++) {
      zx_value item = zxv_get(cells, at(keys, pos));
      if (zxv_truth(item) && zxv_truth(get(item, "shared"))) {
        zx_value origin = get(item, "shared");
        set(item, "text",
            zxv_call3(service(book, "relocate"), get(origin, "text"),
                      get(origin, "rows"), get(origin, "columns")));
        set(item, "shared", zxv_undefined());
      }
    }
  }
}

static zx_value document(zx_value initial, zx_value services) {
  zx_value book =
      zxv_record("sheets", initial, "services", services, "revision", zxv_number(0));
  if (!zxv_length(initial)) {
    add_sheet(book, zxv_list(zxv_string("Sheet1")));
  } else {
    resolve_shared(book);
  }
  evaluate(book, zxv_array());
  zx_value none = zxv_bind(constant, zxv_null()),
           zero = zxv_bind(constant, zxv_number(0));
  zx_value result = zxv_object();
  set(result, "free", none);
  set(result, "isOds", zxv_bind(constant, zxv_boolean(0)));
  set(result, "revision", zxv_bind(revision, book));
  set(result, "sheetCount", zxv_bind(count_sheets, book));
  set(result, "sheetName", zxv_bind(sheet_name, book));
  set(result, "sheetVisible", zxv_bind(visible, book));
  set(result, "setSheetVisible", zxv_bind(set_visible, book));
  set(result, "addSheet", zxv_bind(add_sheet, book));
  set(result, "renameSheet", zxv_bind(rename_sheet, book));
  set(result, "duplicateSheet", zxv_bind(duplicate_sheet, book));
  set(result, "moveSheet", zxv_bind(move_sheet, book));
  set(result, "deleteSheet", zxv_bind(delete_sheet, book));
  set(result, "setSheetTabColor", zxv_bind(set_tab_color, book));
  set(result, "rows", zxv_bind(rows, book));
  set(result, "columns", zxv_bind(columns, book));
  set(result, "cellCount", zxv_bind(count_cells, book));
  set(result, "cellText", zxv_bind(text, book));
  set(result, "cellDisplay", zxv_bind(display, book));
  set(result, "setCell", zxv_bind(set_cell, book));
  set(result, "evaluate", zxv_bind(evaluate, book));
  set(result, "evaluateChanged", zxv_bind(evaluate, book));
  set(result, "editStructure", zxv_bind(edit_structure, book));
  set(result, "rowHidden", zxv_bind(row_hidden, book));
  set(result, "setRowsHidden", zxv_bind(hide_rows, book));
  set(result, "colHidden", zxv_bind(column_hidden, book));
  set(result, "colWidth", zxv_bind(column_width, book));
  set(result, "colDistancePts", zxv_bind(column_distance, book));
  set(result, "rowDistancePts", zxv_bind(row_distance, book));
  set(result, "rowHeight", zxv_bind(row_height, book));
  set(result, "getObjects", zxv_bind(get_objects, book));
  set(result, "setObjects", zxv_bind(set_objects, book));
  set(result, "cellMerge", zxv_bind(cell_merge, book));
  set(result, "cellStyle", zxv_bind(style, book));
  set(result, "styleRange", zxv_bind(format_range, book));
  set(result, "formatRange", zxv_bind(format_range, book));
  set(result, "copyRange", zxv_bind(copy_range, book));
  set(result, "pasteRange", zxv_bind(paste_range, book));
  set(result, "sheetTabColor", zxv_bind(tab_color, book));
  set(result, "chartCount", zero);
  set(result, "chartBounds", none);
  set(result, "chartPng", none);
  set(result, "snapshot", zxv_bind(snapshot, book));
  set(result, "restore", zxv_bind(restore, book));
  set(result, "save", zxv_bind(save, book));
  set(result, "csvText", zxv_bind(csv, book));
  return result;
}

static void zx_module_init(void) {
  zxv_export("createDocument", zxv_callback(document),
             "(sheets: unknown[], services: unknown) => unknown");
}
