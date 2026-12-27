// Workbook document module: libspreadsheet (Gnumeric) bindings.

// The module links the installed Gnumeric library directly through
// pkg-config (libspreadsheet-1.12) and exposes the document calls the
// Workbook editor needs. Imported documents keep their styles, names,
// arrays, charts and print settings through edits, saves and undo.

#include "zx/runtime.h"
#include "../formula/decimal.h"
#include "../formula/axis.h"

#include <cairo.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <goffice/goffice.h>
#include <goffice/graph/gog-graph.h>
#include <gsf/gsf-infile-zip.h>
#include <gsf/gsf-input-memory.h>
#include <gsf/gsf-outfile-zip.h>
#include <gsf/gsf-output-memory.h>
#include <gsf/gsf-output-stdio.h>
#include <gnumeric.h>
#include <libgnumeric.h>
#include <cell.h>
#include <command-context-stderr.h>
#include <sheet-merge.h>
#include <sheet-object-graph.h>
#include <sheet-style.h>
#include <clipboard.h>
#include <colrow.h>
#include <expr.h>
#include <expr-impl.h>
#include <func.h>
#include <gnm-format.h>
#include <gnm-plugin.h>
#include <mstyle.h>
#include <parse-util.h>
#include <position.h>
#include <ranges.h>
#include <rangefunc.h>
#include <sheet-object.h>
#include <sheet-view.h>
#include <sheet.h>
#include <style-color.h>
#include <style-conditions.h>
#include <value.h>
#include <workbook-view.h>
#include <workbook.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WB_MAX_ROWS (1 << 24)
#define WB_MAX_COLS (1 << 14)

static const char ODS_TABLE_NS[] = "urn:oasis:names:tc:opendocument:xmlns:table:1.0";
static const char ODS_NUMBER_NS[] =
    "urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0";
static const char ODS_STYLE_NS[] = "urn:oasis:names:tc:opendocument:xmlns:style:1.0";

typedef struct {
  char *name;
  int max_row; /* extent end row, -1 when the sheet is empty */
  int max_col;
  int cells;
} GnmSheetMeta;

#define CHART_CACHE_LIMIT 24

typedef struct {
  int sheet;
  int chart;
  int width;
  int height;
  unsigned long revision;
  uint32_t resource;
} GnmChartCache;

typedef struct {
  WorkbookView *view;
  int is_ods; /* opened or written as ODF */
  GnmSheetMeta *sheets;
  int sheet_count;
  unsigned long revision;
  GnmChartCache *charts;
  int chart_count;
  int closed;
} GnmBook;

typedef struct {
  guint8 *bytes;
  gsize length;
  char *uri;
  int cells;
} GnmSnapshot;

typedef struct {
  GnmCellRegion *region;
  WorkbookView *view;
  Sheet *sheet;
  int rows;
  int columns;
} GnmClipboard;

/* Release every resource the workbook owns; the finalizer keeps freeing
 * the wrapper struct because free() may run while the userdata value is
 * still reachable and would leave it pointing at freed memory. */
static void workbook_release(GnmBook *book) {
  book->closed = 1;
  if (book->view) {
    g_object_unref(book->view);
    book->view = NULL;
  }
  for (int i = 0; i < book->sheet_count; i++) {
    g_free(book->sheets[i].name);
  }
  g_free(book->sheets);
  book->sheets = NULL;
  book->sheet_count = 0;
  g_free(book->charts);
  book->charts = NULL;
  book->chart_count = 0;
}

static void workbook_finalize(void *data) {
  GnmBook *book = data;
  if (!book) {
    return;
  }
  if (!book->closed) {
    workbook_release(book);
  }
  g_free(book);
}

/* Keep the userdata shell valid until GC even when the editor drops a
 * history entry or clipboard before the next collection. */
static void snapshot_release(GnmSnapshot *snapshot) {
  g_clear_pointer(&snapshot->bytes, g_free);
  g_clear_pointer(&snapshot->uri, g_free);
  snapshot->length = 0;
  snapshot->cells = 0;
}

static void snapshot_finalize(void *data) {
  if (data) {
    snapshot_release(data);
    g_free(data);
  }
}

static void clipboard_release(GnmClipboard *copy) {
  if (copy->region) {
    cellregion_unref(copy->region);
    copy->region = NULL;
  }
  if (copy->sheet) {
    g_object_unref(copy->sheet);
    copy->sheet = NULL;
  }
  if (copy->view) {
    g_object_unref(copy->view);
    copy->view = NULL;
  }
  copy->rows = 0;
  copy->columns = 0;
}

static void clipboard_finalize(void *data) {
  if (data) {
    clipboard_release(data);
    g_free(data);
  }
}

static const ZxClass workbook_class = {"GnumericWorkbook", workbook_finalize, NULL};
static const ZxClass snapshot_class = {"GnumericSnapshot", snapshot_finalize, NULL};
static const ZxClass clipboard_class = {"GnumericClipboard", clipboard_finalize, NULL};

static GnmBook *check_book(const ZxValue *args, size_t count, const char *who) {
  GnmBook *book = zx_check_userdata(args, count, 0, &workbook_class, who);
  if (book->closed) {
    zx_error("workbook is closed");
  }
  return book;
}

static Sheet *book_sheet(GnmBook *book, int index) {
  if (!book || !book->view || index < 0 || index >= book->sheet_count) {
    return NULL;
  }
  return workbook_sheet_by_index(wb_view_get_workbook(book->view), index);
}

static void mark_changed(GnmBook *book) {
  book->revision++;
}

static void bind(ZxRuntime *r, ZxValue *methods, const char *name, ZxNative fn) {
  zx_set(r, *methods, zx_utf8(r, name), zx_native_closure(r, fn, NULL, 0));
}

static ZxValue method_snapshot_cells(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                     size_t count);
static ZxValue method_snapshot_uri(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count);
static ZxValue method_clipboard_rows(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                     size_t count);
static ZxValue method_clipboard_columns(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                        size_t count);
static ZxValue native_open_build(ZxRuntime *r, GnmBook *book);

/* ---------------------------------------------------------------- init */

static GnmValue *subtotal_visit(GnmEvalPos const *ep, GnmValue const *value,
                                gpointer user_data);
static GnmValue *subtotal_nodes(GnmFuncEvalInfo *ei, int argc,
                                GnmExprConstPtr const *argv);

static int gnumeric_ready = 0;
static GOCmdContext *gnm_context = NULL;

static int ensure_gnumeric(void) {
  if (gnumeric_ready) {
    return 1;
  }
  /* Gnumeric's start-up adopts the user's locale. Restore ours afterwards,
     so a decimal comma never reaches its number parser or display. */
  char *saved = g_strdup(setlocale(LC_ALL, NULL));
  gchar argv0[] = "workbook";
  gchar *argv[] = {argv0, NULL};
  gnm_pre_parse_init(1, (gchar const **)argv);
  gnm_init();
  gnm_context = gnm_cmd_context_stderr_new();
  gnm_plugins_init(gnm_context);
  GOErrorInfo *error = NULL;
  go_plugin_db_activate_plugin_list(go_plugins_get_available_plugins(), &error);
  /* Optional plugin activation failures do not disable the core reader. */
  if (error) {
    go_error_info_free(error);
  }
  if (saved) {
    go_setlocale(LC_ALL, saved);
    g_free(saved);
  }

  /* Standard subtotals exclude other subtotal formulas in their references
     and skip filtered or hidden rows for the 101-111 variants. */
  GnmFunc *subtotal = gnm_func_lookup("SUBTOTAL", NULL);
  if (!subtotal) {
    return 0;
  }
  gnm_func_load_if_stub(subtotal);
  gnm_func_set_varargs(subtotal, subtotal_nodes, NULL);
  gnumeric_ready = 1;
  return 1;
}

static int ident_byte(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' ||
         (ch >= '0' && ch <= '9');
}

/* Standard subtotals exclude nested SUBTOTAL formulas in their references.
   Scan formula text so string literals and quoted sheet names cannot match. */
static int cell_has_subtotal(char const *text) {
  if (!text || text[0] != '=') {
    return 0;
  }
  int i = 1;
  while (text[i]) {
    char ch = text[i];
    if (ch == '"' || ch == '\'') {
      i++;
      while (text[i]) {
        if (text[i] == ch) {
          i++;
          if (text[i] != ch) {
            break;
          }
        }
        i++;
      }
    } else if (ident_byte(ch)) {
      int start = i;
      while (ident_byte(text[i]) || text[i] == '.') {
        i++;
      }
      int end = i;
      while (text[end] == ' ' || text[end] == '\t') {
        end++;
      }
      if (i - start == 8 && text[end] == '(' &&
          g_ascii_strncasecmp(text + start, "SUBTOTAL", 8) == 0) {
        return 1;
      }
    } else {
      i++;
    }
  }
  return 0;
}

typedef struct {
  double *values;
  int count;
  int capacity;
  int function;
  int ignore_hidden;
  GnmEvalPos const *base;
} SubtotalCollector;

static GnmValue *subtotal_visit(GnmEvalPos const *ep, GnmValue const *value,
                                gpointer user_data) {
  SubtotalCollector *collector = user_data;
  if (collector->ignore_hidden && ep != collector->base && ep && ep->sheet &&
      sheet_row_is_hidden(ep->sheet, ep->eval.row)) {
    return NULL;
  }
  int kind = value ? (int)value_type_of(value) : VALUE_EMPTY;
  double number = 0;
  if (kind == VALUE_FLOAT) {
    number = value_get_as_float(value);
  } else if (kind == VALUE_BOOLEAN || kind == VALUE_ERROR || kind == VALUE_STRING) {
    if (collector->function == 3) {
      number = 0; /* COUNTA counts every non-empty value */
    } else if (kind == VALUE_ERROR && collector->function == 2) {
      return NULL; /* COUNT ignores error values */
    } else if (kind != VALUE_ERROR) {
      return NULL; /* COUNT ignores text and booleans */
    } else {
      return value_dup((GnmValue *)value); /* others propagate the error */
    }
  } else if (kind != VALUE_EMPTY) {
    return value_new_error_VALUE(ep);
  } else {
    return NULL;
  }
  if (collector->count == collector->capacity) {
    collector->capacity = collector->capacity * 2 + 16;
    double *grown =
        realloc(collector->values, (size_t)collector->capacity * sizeof *grown);
    if (!grown) {
      zx_error("out of memory");
    }
    collector->values = grown;
  }
  collector->values[collector->count++] = number;
  return NULL;
}

typedef int (*RangeFunction)(double const *xs, int n, double *res);

static GnmValue *subtotal_nodes(GnmFuncEvalInfo *ei, int argc,
                                GnmExprConstPtr const *argv) {
  if (!ei || !ei->pos) {
    return NULL;
  }
  if (!argv || argc < 1) {
    return value_new_error_NUM(ei->pos);
  }
  GnmValue *function_value = gnm_expr_eval((GnmExpr const *)argv[0], ei->pos, 0);
  if (!function_value) {
    return value_new_error_NUM(ei->pos);
  }
  if (value_type_of(function_value) == VALUE_STRING) {
    return function_value;
  }
  int function = value_get_as_int(function_value);
  value_release(function_value);
  int ignore_hidden = function >= 101 && function <= 111;
  if (ignore_hidden) {
    function -= 100;
  }
  if (function < 1 || function > 11) {
    return value_new_error_NUM(ei->pos);
  }

  RangeFunction aggregate = go_range_average;
  if (function == 2 || function == 3) {
    aggregate = gnm_range_count;
  } else if (function == 4) {
    aggregate = go_range_max;
  } else if (function == 5) {
    aggregate = go_range_min;
  } else if (function == 6) {
    aggregate = gnm_range_product;
  } else if (function == 7) {
    aggregate = gnm_range_stddev_est;
  } else if (function == 8) {
    aggregate = gnm_range_stddev_pop;
  } else if (function == 9) {
    aggregate = go_range_sum;
  } else if (function == 10) {
    aggregate = gnm_range_var_est;
  } else if (function == 11) {
    aggregate = gnm_range_var_pop;
  }

  SubtotalCollector collector;
  memset(&collector, 0, sizeof collector);
  collector.function = function;
  collector.ignore_hidden = ignore_hidden;
  collector.base = ei->pos;

  GnmExprConstPtr *remaining = NULL;
  int remaining_count = 0;
  int remaining_capacity = 0;
  GnmValue *error = NULL;
  for (int argument = 1; argument < argc && !error; argument++) {
    GnmCellRef const *reference = gnm_expr_get_cellref((GnmExpr const *)argv[argument]);
    if (reference) {
      GnmEvalPos position;
      memset(&position, 0, sizeof position);
      position.eval.col = gnm_cellref_get_col(reference, ei->pos);
      position.eval.row = gnm_cellref_get_row(reference, ei->pos);
      position.sheet = reference->sheet ? reference->sheet : ei->pos->sheet;
      position.dep = NULL;
      position.array_texpr = NULL;
      GnmCell *node = position.sheet ? sheet_cell_get(position.sheet, position.eval.col,
                                                      position.eval.row)
                                     : NULL;
      if (node) {
        char *source = gnm_cell_get_entered_text(node);
        int skip = cell_has_subtotal(source);
        g_free(source);
        if (skip) {
          continue;
        }
      }
      GnmValue *reference_value = gnm_expr_eval((GnmExpr const *)argv[argument],
                                                ei->pos, GNM_EXPR_EVAL_PERMIT_EMPTY);
      error = subtotal_visit(&position, reference_value, &collector);
      if (reference_value) {
        value_release(reference_value);
      }
    } else {
      if (remaining_count == remaining_capacity) {
        remaining_capacity = remaining_capacity * 2 + 4;
        GnmExprConstPtr *grown =
            realloc(remaining, (size_t)remaining_capacity * sizeof *grown);
        if (!grown) {
          zx_error("out of memory");
        }
        remaining = grown;
      }
      remaining[remaining_count++] = argv[argument];
    }
  }
  if (!error) {
    error = function_iterate_argument_values(
        ei->pos, subtotal_visit, &collector, remaining_count,
        (GnmExprConstPtr const *)remaining, 0,
        CELL_ITER_IGNORE_SUBTOTAL | CELL_ITER_IGNORE_FILTERED);
  }
  free(remaining);
  double result = 0;
  if (!error && collector.count == 0 && (function == 4 || function == 5)) {
    free(collector.values);
    return value_new_float(0);
  }
  if (!error && aggregate(collector.values, collector.count, &result) != 0) {
    error = value_new_error_DIV0(ei->pos);
  }
  free(collector.values);
  if (error) {
    return error;
  }
  return value_new_float(result);
}

/* --------------------------------------------------- ODS packaging */

/* Keep empty Calc-grid padding out of Gnumeric's row and style
   allocations. Unrelated ZIP members, including charts and assets, keep
   their exact bytes. */

typedef struct OdsNumberFormat {
  struct OdsNumberFormat *next;
  char *name;
  GOFormat *format;
} OdsNumberFormat;

typedef struct OdsCellFormat {
  struct OdsCellFormat *next;
  char *name;
  char *data;
  char *parent;
} OdsCellFormat;

typedef struct OdsColumnFormat {
  struct OdsColumnFormat *next;
  long long start;
  long long end;
  GOFormat *format;
} OdsColumnFormat;

typedef struct OdsSavedFormat {
  struct OdsSavedFormat *next;
  char *name;
  int minimum;
  int maximum;
} OdsSavedFormat;

static void ods_patch_formats(xmlNode *node, OdsSavedFormat *saved);
static void ods_collect_formats(xmlNode *node, OdsNumberFormat **numbers,
                                OdsCellFormat **cells);
static void ods_saved_tables(xmlNode *node, Workbook *book, int *index,
                             OdsCellFormat *cells, OdsSavedFormat **saved);

static int ods_is(xmlNode *node, const char *name) {
  return node && node->type == XML_ELEMENT_NODE && node->ns && node->ns->href &&
         strcmp((const char *)node->ns->href, ODS_TABLE_NS) == 0 &&
         strcmp((const char *)node->name, name) == 0;
}

static int ods_named(xmlNode *node, const char *ns, const char *name) {
  return node && node->type == XML_ELEMENT_NODE && node->ns && node->ns->href &&
         strcmp((const char *)node->ns->href, ns) == 0 &&
         strcmp((const char *)node->name, name) == 0;
}

static char *ods_property(xmlNode *node, const char *ns, const char *name) {
  return (char *)xmlGetNsProp(node, (const xmlChar *)name, (const xmlChar *)ns);
}

static long long ods_repeat(xmlNode *node, const char *name) {
  char *text = ods_property(node, ODS_TABLE_NS, name);
  if (!text) {
    return 1;
  }
  long long value = g_ascii_strtoll(text, NULL, 10);
  xmlFree(text);
  return value;
}

static int ods_integer(xmlNode *node, const char *ns, const char *name, int missing) {
  char *text = ods_property(node, ns, name);
  if (!text) {
    return missing;
  }
  char *end = NULL;
  long value = strtol(text, &end, 10);
  int result =
      (!end || end == text || *end || value < 0 || value > 30) ? missing : (int)value;
  xmlFree(text);
  return result;
}

/* A cell is blank when its only table attributes are style or repeat
   counts and it holds no element children. */
static int ods_blank(xmlNode *node) {
  if (!ods_is(node, "table-cell")) {
    return 0;
  }
  for (xmlAttr *attr = node->properties; attr; attr = attr->next) {
    if (!attr->ns || !attr->ns->href ||
        strcmp((const char *)attr->ns->href, ODS_TABLE_NS) != 0 ||
        (strcmp((const char *)attr->name, "style-name") != 0 &&
         strcmp((const char *)attr->name, "number-columns-repeated") != 0)) {
      return 0;
    }
  }
  for (xmlNode *child = node->children; child; child = child->next) {
    if (child->type == XML_ELEMENT_NODE) {
      return 0;
    }
  }
  return 1;
}

static void ods_drop(xmlNode *node) {
  xmlUnlinkNode(node);
  xmlFreeNode(node);
}

static void ods_trim(xmlNode *node) {
  if (!node) {
    return;
  }
  for (xmlNode *child = node->children; child;) {
    xmlNode *next = child->next;
    /* Gnumeric writes an unset print area as a broken named expression. */
    if (ods_is(child, "named-expression")) {
      xmlChar *name = xmlGetNsProp(child, BAD_CAST "name", BAD_CAST ODS_TABLE_NS);
      xmlChar *expr = xmlGetNsProp(child, BAD_CAST "expression", BAD_CAST ODS_TABLE_NS);
      int unset = xmlStrEqual(name, BAD_CAST "Print_Area") &&
                  xmlStrEqual(expr, BAD_CAST "of:=#REF!");
      xmlFree(name);
      xmlFree(expr);
      if (unset) {
        ods_drop(child);
        child = next;
        continue;
      }
    }
    ods_trim(child);
    child = next;
  }
  if (ods_is(node, "table-row")) {
    xmlNode *last = node->last;
    while (last && last->type != XML_ELEMENT_NODE) {
      last = last->prev;
    }
    if (last && ods_repeat(last, "number-columns-repeated") > 1000 && ods_blank(last)) {
      ods_drop(last);
    }
  }
  /* Only trailing siblings can be dropped; interior empty ranges keep
     their indices. */
  xmlNode *last_row = NULL;
  xmlNode *last_col = NULL;
  for (xmlNode *child = node->children; child; child = child->next) {
    if (ods_is(child, "table-row")) {
      last_row = child;
    }
    if (ods_is(child, "table-column")) {
      last_col = child;
    }
  }
  if (ods_is(node, "table")) {
    /* Calc can put a final ordinary blank row after the million-row
       repeat. Inspect the entire blank suffix, keeping small styled
       spacers. */
    for (xmlNode *row = last_row; row;) {
      xmlNode *previous = row->prev;
      if (row->type != XML_ELEMENT_NODE) {
        row = previous;
        continue;
      }
      if (!ods_is(row, "table-row")) {
        break;
      }
      int blank = 1;
      for (xmlNode *child = row->children; child; child = child->next) {
        if (child->type == XML_ELEMENT_NODE && !ods_blank(child)) {
          blank = 0;
        }
      }
      for (xmlAttr *attr = row->properties; attr; attr = attr->next) {
        if (!attr->ns || !attr->ns->href ||
            strcmp((const char *)attr->ns->href, ODS_TABLE_NS) != 0 ||
            (strcmp((const char *)attr->name, "style-name") != 0 &&
             strcmp((const char *)attr->name, "number-rows-repeated") != 0)) {
          blank = 0;
        }
      }
      if (!blank) {
        break;
      }
      if (ods_repeat(row, "number-rows-repeated") > 10000) {
        ods_drop(row);
      }
      row = previous;
    }
  }
  if (ods_is(node, "table") && last_col &&
      ods_repeat(last_col, "number-columns-repeated") > 1000) {
    int blank = 1;
    for (xmlAttr *attr = last_col->properties; attr; attr = attr->next) {
      if (!attr->ns || !attr->ns->href ||
          strcmp((const char *)attr->ns->href, ODS_TABLE_NS) != 0 ||
          (strcmp((const char *)attr->name, "style-name") != 0 &&
           strcmp((const char *)attr->name, "default-cell-style-name") != 0 &&
           strcmp((const char *)attr->name, "number-columns-repeated") != 0)) {
        blank = 0;
      }
    }
    if (blank) {
      ods_drop(last_col);
    }
  }
}

static int ods_copy_zip(GsfInfile *source, GsfOutfile *target, int depth,
                        OdsSavedFormat *saved) {
  if (depth > 32) {
    return 0;
  }
  int count = gsf_infile_num_children(GSF_INFILE(source));
  for (int index = 0; index < count; index++) {
    GsfInput *child = gsf_infile_child_by_index(GSF_INFILE(source), index);
    if (!child) {
      return 0;
    }
    const char *name = gsf_input_name(child);
    int directory = gsf_infile_num_children(GSF_INFILE(child)) >= 0;
    GsfOutput *output =
        gsf_outfile_new_child_full(target, name, directory, "compression-level",
                                   strcmp(name, "mimetype") == 0 ? 0 : 8, NULL);
    if (!output) {
      g_object_unref(child);
      return 0;
    }
    int ok;
    if (directory) {
      ok = ods_copy_zip(GSF_INFILE(child), GSF_OUTFILE(output), depth + 1, saved);
    } else if (depth == 0 && (strcmp(name, "content.xml") == 0 ||
                              (saved && strcmp(name, "styles.xml") == 0))) {
      gint64 size = gsf_input_size(child);
      ok = size >= 1 && size <= 134217728;
      if (ok) {
        const guint8 *bytes = gsf_input_read(child, (size_t)size, NULL);
        xmlDoc *doc =
            bytes ? xmlReadMemory((const char *)bytes, (int)size, NULL, NULL, 2048)
                  : NULL;
        ok = doc != NULL;
        if (ok) {
          if (strcmp(name, "content.xml") == 0) {
            ods_trim(xmlDocGetRootElement(doc));
          }
          if (saved) {
            ods_patch_formats(xmlDocGetRootElement(doc), saved);
          }
          xmlChar *data = NULL;
          int length = 0;
          xmlDocDumpMemoryEnc(doc, &data, &length, "UTF-8");
          ok = data != NULL;
          if (ok) {
            ok = gsf_output_write(output, (size_t)length, data) != 0;
            xmlFree(data);
          }
        }
        if (doc) {
          xmlFreeDoc(doc);
        }
      }
    } else {
      ok = gsf_input_copy(child, output) != 0;
    }
    if (!gsf_output_is_closed(output)) {
      if (!gsf_output_close(output)) {
        ok = 0;
      }
    }
    g_object_unref(output);
    g_object_unref(child);
    if (!ok) {
      return 0;
    }
  }
  return 1;
}

static xmlDoc *ods_xml_member(GsfInfile *source, const char *name) {
  int count = gsf_infile_num_children(source);
  for (int index = 0; index < count; index++) {
    GsfInput *child = gsf_infile_child_by_index(source, index);
    if (!child) {
      continue;
    }
    const char *child_name = gsf_input_name(child);
    if (!child_name || strcmp(child_name, name) != 0) {
      g_object_unref(child);
      continue;
    }
    gint64 size = gsf_input_size(child);
    xmlDoc *doc = NULL;
    if (size >= 1 && size <= 134217728) {
      const guint8 *bytes = gsf_input_read(child, (size_t)size, NULL);
      if (bytes) {
        doc = xmlReadMemory((const char *)bytes, (int)size, NULL, NULL, 2048);
      }
    }
    g_object_unref(child);
    return doc;
  }
  return NULL;
}

static void ods_free_formats(OdsNumberFormat *numbers, OdsCellFormat *cells) {
  while (numbers) {
    OdsNumberFormat *next = numbers->next;
    g_free(numbers->name);
    go_format_unref(numbers->format);
    free(numbers);
    numbers = next;
  }
  while (cells) {
    OdsCellFormat *next = cells->next;
    g_free(cells->name);
    g_free(cells->data);
    g_free(cells->parent);
    free(cells);
    cells = next;
  }
}

/* Copy the archive into the target, rewriting content.xml without its
   trailing blank grid and, when asked, patching the saved formats. */
static gboolean ods_repack(const guint8 *bytes, gint64 count, GsfOutput *output,
                           GnmBook *book) {
  GsfInput *input = gsf_input_memory_new(bytes, (size_t)count, FALSE);
  if (!input) {
    return FALSE;
  }
  GError *error = NULL;
  GsfInfile *source = gsf_infile_zip_new(input, &error);
  if (!source) {
    if (error) {
      g_error_free(error);
    }
    g_object_unref(input);
    return FALSE;
  }
  GsfOutfile *target = gsf_outfile_zip_new(output, &error);
  if (!target) {
    if (error) {
      g_error_free(error);
    }
    g_object_unref(source);
    g_object_unref(input);
    return FALSE;
  }
  OdsSavedFormat *saved = NULL;
  if (book && book->view) {
    xmlDoc *doc = ods_xml_member(source, "content.xml");
    xmlDoc *styles = ods_xml_member(source, "styles.xml");
    OdsNumberFormat *numbers = NULL;
    OdsCellFormat *cells = NULL;
    if (styles) {
      ods_collect_formats(xmlDocGetRootElement(styles), &numbers, &cells);
    }
    ods_collect_formats(xmlDocGetRootElement(doc), &numbers, &cells);
    int index = 0;
    ods_saved_tables(xmlDocGetRootElement(doc), wb_view_get_workbook(book->view),
                     &index, cells, &saved);
    if (styles) {
      xmlFreeDoc(styles);
    }
    if (doc) {
      xmlFreeDoc(doc);
    }
    ods_free_formats(numbers, cells);
  }
  int ok = ods_copy_zip(source, target, 0, saved);
  if (!gsf_output_is_closed(GSF_OUTPUT(target))) {
    if (!gsf_output_close(GSF_OUTPUT(target))) {
      ok = 0;
    }
  }
  while (saved) {
    OdsSavedFormat *next = saved->next;
    free(saved->name);
    free(saved);
    saved = next;
  }
  g_object_unref(target);
  g_object_unref(source);
  g_object_unref(input);
  return ok;
}

/* Gnumeric's ODF reader ignores number:min-decimal-places. Restore the
   optional digits from plain ODF number styles after its native import. */
static void ods_collect_formats(xmlNode *node, OdsNumberFormat **numbers,
                                OdsCellFormat **cells) {
  if (!node) {
    return;
  }
  if (ods_named(node, ODS_NUMBER_NS, "number-style")) {
    xmlNode *number = NULL;
    int simple = 1;
    for (xmlNode *child = node->children; child; child = child->next) {
      if (child->type == XML_ELEMENT_NODE) {
        if (!number && ods_named(child, ODS_NUMBER_NS, "number")) {
          number = child;
        } else {
          simple = 0;
        }
      }
    }
    if (simple && number) {
      int minimum = ods_integer(number, ODS_NUMBER_NS, "min-decimal-places", -1);
      int maximum = ods_integer(number, ODS_NUMBER_NS, "decimal-places", -1);
      int integer = ods_integer(number, ODS_NUMBER_NS, "min-integer-digits", 1);
      if (minimum >= 0 && maximum > minimum && integer >= 1) {
        char pattern[96];
        char *grouping = ods_property(number, ODS_NUMBER_NS, "grouping");
        bool grouped = grouping && strcmp(grouping, "true") == 0;
        xmlFree(grouping);
        if (!formula_decimal_pattern(pattern, sizeof pattern, integer, minimum, maximum,
                                     grouped)) {
          return;
        }
        char *name = ods_property(node, ODS_STYLE_NS, "name");
        GOFormat *format = go_format_new_from_XL(pattern);
        if (name && format) {
          OdsNumberFormat *item = calloc(1, sizeof *item);
          item->next = *numbers;
          item->name = name;
          item->format = format;
          *numbers = item;
        } else {
          if (name) {
            xmlFree(name);
          }
          if (format) {
            go_format_unref(format);
          }
        }
      }
    }
  } else if (ods_named(node, ODS_STYLE_NS, "style")) {
    char *name = ods_property(node, ODS_STYLE_NS, "name");
    char *data = ods_property(node, ODS_STYLE_NS, "data-style-name");
    char *parent = ods_property(node, ODS_STYLE_NS, "parent-style-name");
    if (name && (data || parent)) {
      OdsCellFormat *item = calloc(1, sizeof *item);
      item->next = *cells;
      item->name = name;
      item->data = data;
      item->parent = parent;
      *cells = item;
    } else {
      if (name) {
        xmlFree(name);
      }
      if (data) {
        xmlFree(data);
      }
      if (parent) {
        xmlFree(parent);
      }
    }
  }
  for (xmlNode *child = node->children; child; child = child->next) {
    ods_collect_formats(child, numbers, cells);
  }
}

static GOFormat *ods_find_format(const char *name, OdsNumberFormat *numbers,
                                 OdsCellFormat *cells, int *format_defined) {
  if (format_defined) {
    *format_defined = 0;
  }
  const char *current = name;
  for (int depth = 0; depth < 64; depth++) {
    if (!current) {
      return NULL;
    }
    OdsCellFormat *found = NULL;
    for (OdsCellFormat *cell = cells; cell && !found; cell = cell->next) {
      if (strcmp(cell->name, current) == 0) {
        found = cell;
      }
    }
    if (!found) {
      return NULL;
    }
    if (found->data) {
      if (format_defined) {
        *format_defined = 1;
      }
      for (OdsNumberFormat *number = numbers; number; number = number->next) {
        if (strcmp(number->name, found->data) == 0) {
          return number->format;
        }
      }
      return NULL;
    }
    current = found->parent;
  }
  return NULL;
}

static void ods_columns(xmlNode *node, long long *column, OdsColumnFormat **columns,
                        OdsNumberFormat *numbers, OdsCellFormat *cells) {
  if (ods_is(node, "table-column")) {
    long long width = ods_repeat(node, "number-columns-repeated");
    char *name = ods_property(node, ODS_TABLE_NS, "default-cell-style-name");
    GOFormat *format = ods_find_format(name, numbers, cells, NULL);
    if (format) {
      OdsColumnFormat *item = calloc(1, sizeof *item);
      item->next = *columns;
      item->start = *column;
      item->end = *column + width;
      item->format = format;
      *columns = item;
    }
    if (name) {
      xmlFree(name);
    }
    *column += width;
    return;
  }
  if (ods_is(node, "table-row")) {
    return;
  }
  for (xmlNode *child = node->children; child; child = child->next) {
    ods_columns(child, column, columns, numbers, cells);
  }
}

static void ods_apply_format(Sheet *sheet, int row, long long repeated, long long start,
                             long long end, GOFormat *format) {
  if (!format || repeated <= 0 || end <= start || row < 0 ||
      (long long)row + repeated > WB_MAX_ROWS || end > WB_MAX_COLS) {
    return;
  }
  GnmStyle *style = gnm_style_new();
  gnm_style_set_format(style, format);
  GnmRange range;
  range.start.row = row;
  range.start.col = (int)start;
  range.end.row = row + (int)repeated - 1;
  range.end.col = (int)(end - 1);
  sheet_style_apply_range(sheet, &range, style);
}

static void ods_format_rows(xmlNode *container, Sheet *sheet, int *row,
                            OdsNumberFormat *numbers, OdsCellFormat *cells,
                            OdsColumnFormat *columns) {
  for (xmlNode *node = container->children; node; node = node->next) {
    if (ods_is(node, "table-row")) {
      long long repeated = ods_repeat(node, "number-rows-repeated");
      long long column = 0;
      char *row_style = ods_property(node, ODS_TABLE_NS, "default-cell-style-name");
      for (xmlNode *cell = node->children; cell; cell = cell->next) {
        if (ods_is(cell, "table-cell") || ods_is(cell, "covered-table-cell")) {
          long long width = ods_repeat(cell, "number-columns-repeated");
          char *name = ods_property(cell, ODS_TABLE_NS, "style-name");
          int defined = 0;
          GOFormat *format = ods_find_format(name, numbers, cells, &defined);
          if (!defined) {
            format = ods_find_format(row_style, numbers, cells, &defined);
          }
          if (defined) {
            ods_apply_format(sheet, *row, repeated, column, column + width, format);
          } else {
            for (OdsColumnFormat *entry = columns; entry; entry = entry->next) {
              long long start = column > entry->start ? column : entry->start;
              long long end = column + width < entry->end ? column + width : entry->end;
              ods_apply_format(sheet, *row, repeated, start, end, entry->format);
            }
          }
          if (name) {
            xmlFree(name);
          }
          column += width;
        }
      }
      if (row_style) {
        xmlFree(row_style);
      }
      *row += (int)repeated;
    } else if (node->type == XML_ELEMENT_NODE) {
      ods_format_rows(node, sheet, row, numbers, cells, columns);
    }
  }
}

static void ods_format_tables(xmlNode *node, Workbook *book, int *index,
                              OdsNumberFormat *numbers, OdsCellFormat *cells) {
  if (!node) {
    return;
  }
  if (ods_is(node, "table")) {
    Sheet *sheet = workbook_sheet_by_index(book, *index);
    *index += 1;
    int row = 0;
    long long column = 0;
    OdsColumnFormat *columns = NULL;
    ods_columns(node, &column, &columns, numbers, cells);
    if (sheet) {
      ods_format_rows(node, sheet, &row, numbers, cells, columns);
    }
    while (columns) {
      OdsColumnFormat *next = columns->next;
      free(columns);
      columns = next;
    }
    return;
  }
  for (xmlNode *child = node->children; child; child = child->next) {
    ods_format_tables(child, book, index, numbers, cells);
  }
}

static int ods_restore_formats(WorkbookView *view, const guint8 *bytes, gint64 count) {
  GsfInput *input = gsf_input_memory_new(bytes, (size_t)count, FALSE);
  if (!input) {
    return 0;
  }
  GError *error = NULL;
  GsfInfile *source = gsf_infile_zip_new(input, &error);
  if (!source) {
    if (error) {
      g_error_free(error);
    }
    g_object_unref(input);
    return 0;
  }
  xmlDoc *content = ods_xml_member(source, "content.xml");
  if (!content) {
    g_object_unref(source);
    g_object_unref(input);
    return 0;
  }
  xmlDoc *styles = ods_xml_member(source, "styles.xml");
  OdsNumberFormat *numbers = NULL;
  OdsCellFormat *cells = NULL;
  if (styles) {
    ods_collect_formats(xmlDocGetRootElement(styles), &numbers, &cells);
  }
  ods_collect_formats(xmlDocGetRootElement(content), &numbers, &cells);
  if (numbers) {
    int index = 0;
    ods_format_tables(xmlDocGetRootElement(content), wb_view_get_workbook(view), &index,
                      numbers, cells);
  }
  if (styles) {
    xmlFreeDoc(styles);
  }
  xmlFreeDoc(content);
  ods_free_formats(numbers, cells);
  g_object_unref(source);
  g_object_unref(input);
  return 1;
}

/* Goffice exports optional decimal places as just their mandatory
   minimum. Write both standard ODF bounds back from the native style
   before persisting. */
static char *ods_data_name(const char *name, OdsCellFormat *cells) {
  const char *current = name;
  for (int depth = 0; depth < 64; depth++) {
    if (!current) {
      return NULL;
    }
    OdsCellFormat *found = NULL;
    for (OdsCellFormat *entry = cells; entry && !found; entry = entry->next) {
      if (strcmp(entry->name, current) == 0) {
        found = entry;
      }
    }
    if (!found) {
      return NULL;
    }
    if (found->data) {
      return g_strdup(found->data);
    }
    current = found->parent;
  }
  return NULL;
}

static void ods_remember_format(xmlNode *node, Sheet *sheet, int row, int column,
                                OdsCellFormat *cells, OdsSavedFormat **saved) {
  char *name = ods_property(node, ODS_TABLE_NS, "style-name");
  if (!name) {
    return;
  }
  char *data = ods_data_name(name, cells);
  xmlFree(name);
  if (!data) {
    return;
  }
  for (OdsSavedFormat *entry = *saved; entry; entry = entry->next) {
    if (strcmp(entry->name, data) == 0) {
      g_free(data);
      return;
    }
  }
  GnmStyle const *style = sheet_style_get(sheet, column, row);
  if (!style) {
    g_free(data);
    return;
  }
  GOFormat const *format = gnm_style_get_format(style);
  const char *pattern = format ? go_format_as_XL(format) : NULL;
  int minimum, maximum;
  if (!formula_decimal_places(pattern, 30, &minimum, &maximum) || minimum == maximum) {
    g_free(data);
    return;
  }
  OdsSavedFormat *item = calloc(1, sizeof *item);
  item->name = data;
  item->minimum = minimum;
  item->maximum = maximum;
  item->next = *saved;
  *saved = item;
}

static void ods_saved_rows(xmlNode *container, Sheet *sheet, int *row,
                           OdsCellFormat *cells, OdsSavedFormat **saved) {
  for (xmlNode *node = container->children; node; node = node->next) {
    if (ods_is(node, "table-row")) {
      long long column = 0;
      for (xmlNode *cell = node->children; cell; cell = cell->next) {
        if (ods_is(cell, "table-cell") || ods_is(cell, "covered-table-cell")) {
          if (*row >= 0 && *row < WB_MAX_ROWS && column < WB_MAX_COLS) {
            ods_remember_format(cell, sheet, *row, (int)column, cells, saved);
          }
          column += ods_repeat(cell, "number-columns-repeated");
        }
      }
      *row += (int)ods_repeat(node, "number-rows-repeated");
    } else if (node->type == XML_ELEMENT_NODE) {
      ods_saved_rows(node, sheet, row, cells, saved);
    }
  }
}

static void ods_saved_tables(xmlNode *node, Workbook *book, int *index,
                             OdsCellFormat *cells, OdsSavedFormat **saved) {
  if (!node) {
    return;
  }
  if (ods_is(node, "table")) {
    Sheet *sheet = workbook_sheet_by_index(book, *index);
    *index += 1;
    int row = 0;
    if (sheet) {
      ods_saved_rows(node, sheet, &row, cells, saved);
    }
    return;
  }
  for (xmlNode *child = node->children; child; child = child->next) {
    ods_saved_tables(child, book, index, cells, saved);
  }
}

static void ods_patch_formats(xmlNode *node, OdsSavedFormat *saved) {
  if (!node) {
    return;
  }
  if (ods_named(node, ODS_NUMBER_NS, "number-style")) {
    char *name = ods_property(node, ODS_STYLE_NS, "name");
    if (name) {
      for (OdsSavedFormat *entry = saved; entry; entry = entry->next) {
        if (strcmp(entry->name, name) == 0) {
          for (xmlNode *child = node->children; child; child = child->next) {
            if (ods_named(child, ODS_NUMBER_NS, "number")) {
              char minimum[16];
              char maximum[16];
              g_snprintf(minimum, sizeof minimum, "%d", entry->minimum);
              g_snprintf(maximum, sizeof maximum, "%d", entry->maximum);
              xmlSetNsProp(child, child->ns, (const xmlChar *)"decimal-places",
                           (const xmlChar *)maximum);
              xmlSetNsProp(child, child->ns, (const xmlChar *)"min-decimal-places",
                           (const xmlChar *)minimum);
            }
          }
          break;
        }
      }
      xmlFree(name);
    }
  }
  for (xmlNode *child = node->children; child; child = child->next) {
    ods_patch_formats(child, saved);
  }
}

/* --------------------------------------------------- file reading */

static guint8 *read_file_bytes(const char *path, gsize *length) {
  *length = 0;
  FILE *file = fopen(path, "rb");
  if (!file) {
    return NULL;
  }
  if (fseek(file, 0, SEEK_END) != 0) {
    fclose(file);
    return NULL;
  }
  long size = ftell(file);
  if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
    fclose(file);
    return NULL;
  }
  guint8 *bytes = g_malloc((gsize)size + 1);
  size_t read = fread(bytes, 1, (size_t)size, file);
  fclose(file);
  if (read != (size_t)size) {
    g_free(bytes);
    return NULL;
  }
  bytes[size] = 0;
  *length = (gsize)size;
  return bytes;
}

static int extension_is(const char *path, const char *suffix) {
  size_t length = strlen(path);
  size_t count = strlen(suffix);
  if (length < count) {
    return 0;
  }
  return g_ascii_strcasecmp(path + length - count, suffix) == 0;
}

static const char *const OPEN_ODS = "Gnumeric_OpenCalc:openoffice";
static const char *const OPEN_XLSX = "Gnumeric_Excel:xlsx";
static const char *const OPEN_GNUMERIC = "Gnumeric_XmlIO:sax";
static const char *const OPEN_CSV = "Gnumeric_stf:stf_csvtab";

static WorkbookView *read_input(GsfInput *input, const char *uri, const char *format) {
  GOIOContext *io = go_io_context_new(gnm_context);
  GOFileOpener *opener = go_file_opener_for_id(format);
  WorkbookView *view = NULL;
  if (opener) {
    view = workbook_view_new_from_input(input, uri, opener, io, NULL);
  }
  int failed = go_io_error_occurred(io);
  g_object_unref(io);
  if (failed && view) {
    g_object_unref(view);
    view = NULL;
  }
  return view;
}

static WorkbookView *read_document(const guint8 *bytes, gsize length, const char *uri,
                                   const char *format) {
  GsfInput *input = gsf_input_memory_new(bytes, length, FALSE);
  if (!input) {
    return NULL;
  }
  WorkbookView *view = read_input(input, uri, format);
  g_object_unref(input);
  return view;
}

/* The CSV importer names the sheet after the file, so it reads the file
   itself rather than an anonymous memory copy. */
static WorkbookView *read_csv(const char *path, const char *uri) {
  GsfInput *input = gsf_input_stdio_new(path, NULL);
  if (!input) {
    return NULL;
  }
  WorkbookView *view = read_input(input, uri, OPEN_CSV);
  g_object_unref(input);
  return view;
}

static char *document_uri(const char *path) {
  char *absolute = g_canonicalize_filename(path, NULL);
  if (!absolute) {
    return NULL;
  }
  char *uri = g_filename_to_uri(absolute, NULL, NULL);
  g_free(absolute);
  return uri;
}

/* The native document owns all cell sources and computed values. Only
   sheet metadata is kept eagerly. */
static void book_free_meta(GnmBook *book) {
  for (int i = 0; i < book->sheet_count; i++) {
    g_free(book->sheets[i].name);
  }
  g_free(book->sheets);
  book->sheets = NULL;
  book->sheet_count = 0;
}

static int book_refresh(GnmBook *book) {
  book_free_meta(book);
  Workbook *workbook = wb_view_get_workbook(book->view);
  workbook_recalc(workbook);
  unsigned count = workbook_sheet_count(workbook);
  book->sheets = g_new0(GnmSheetMeta, count);
  book->sheet_count = (int)count;
  for (unsigned index = 0; index < count; index++) {
    Sheet *sheet = workbook_sheet_by_index(workbook, (int)index);
    GnmSheetMeta *meta = &book->sheets[index];
    char *name = NULL;
    g_object_get(sheet, "name", &name, NULL);
    meta->name = name;
    meta->cells = (int)sheet_cells_count(sheet);
    GnmRange extent = sheet_get_extent(sheet, FALSE, TRUE);
    meta->max_row = meta->cells > 0 ? extent.end.row : -1;
    meta->max_col = meta->cells > 0 ? extent.end.col : -1;
  }
  book->revision++;
  return 1;
}

/* A cell edit queues its dependents in Gnumeric. Recalculate that queue
   and refresh only the edited sheet's extent, rather than rescanning
   every sheet of a large workbook. */
static int book_refresh_cell_change(GnmBook *book, int index) {
  Workbook *workbook = wb_view_get_workbook(book->view);
  workbook_recalc(workbook);
  if (index >= 0 && index < book->sheet_count) {
    Sheet *sheet = workbook_sheet_by_index(workbook, index);
    GnmSheetMeta *meta = &book->sheets[index];
    meta->cells = (int)sheet_cells_count(sheet);
    GnmRange extent = sheet_get_extent(sheet, FALSE, TRUE);
    meta->max_row = meta->cells > 0 ? extent.end.row : -1;
    meta->max_col = meta->cells > 0 ? extent.end.col : -1;
  }
  book->revision++;
  return 1;
}

static GnmBook *book_open(const char *path) {
  if (!ensure_gnumeric()) {
    return NULL;
  }
  gsize length = 0;
  guint8 *bytes = read_file_bytes(path, &length);
  if (!bytes) {
    return NULL;
  }
  int ods = extension_is(path, ".ods");
  int document = extension_is(path, ".gnumeric");
  int xlsx = extension_is(path, ".xlsx");
  int csv = extension_is(path, ".csv");
  int zip = length >= 4 && bytes[0] == 0x50 && bytes[1] == 0x4b && bytes[2] == 0x03 &&
            bytes[3] == 0x04;
  char *uri = document_uri(path);
  WorkbookView *view = NULL;
  if (ods) {
    /* Save trimmed content and restored number formats into a clean
       temporary archive, then import that archive. */
    GsfOutput *compact = gsf_output_memory_new();
    if (compact) {
      if (ods_repack(bytes, (gint64)length, compact, NULL)) {
        view = read_document(gsf_output_memory_get_bytes(GSF_OUTPUT_MEMORY(compact)),
                             gsf_output_size(compact), uri, OPEN_ODS);
        if (view && !ods_restore_formats(
                        view, gsf_output_memory_get_bytes(GSF_OUTPUT_MEMORY(compact)),
                        gsf_output_size(compact))) {
          g_object_unref(view);
          view = NULL;
        }
      }
      g_object_unref(compact);
    }
  } else if (document) {
    view = read_document(bytes, length, uri, OPEN_GNUMERIC);
  } else if (csv) {
    view = read_csv(path, uri);
  } else if (xlsx || zip) {
    view = read_document(bytes, length, uri, OPEN_XLSX);
    if (!view && zip) {
      /* Zip documents without the xlsx structure open as ODF. */
      view = read_document(bytes, length, uri, OPEN_ODS);
      if (view) {
        ods = 1;
      }
    }
    if (view && ods && !ods_restore_formats(view, bytes, (gint64)length)) {
      g_object_unref(view);
      view = NULL;
    }
  }
  g_free(uri);
  g_free(bytes);
  if (!view) {
    return NULL;
  }
  GnmBook *book = g_new0(GnmBook, 1);
  book->view = view;
  book->is_ods = ods;
  if (!book_refresh(book)) {
    workbook_finalize(book);
    return NULL;
  }
  return book;
}

/* --------------------------------------------------- file writing */

static int write_output(WorkbookView *view, GsfOutput *output, const char *format) {
  GOFileSaver *saver = go_file_saver_for_id(format);
  if (!saver) {
    return 0;
  }
  GOIOContext *io = go_io_context_new(gnm_context);
  workbook_view_save_to_output(view, saver, output, io);
  int ok = !go_io_error_occurred(io);
  g_object_unref(io);
  return ok;
}

static FILE *private_temporary(const char *path, char **temporary) {
  *temporary = g_strdup_printf("%s.tmp-XXXXXX", path);
  int fd = g_mkstemp(*temporary);
  if (fd < 0) {
    g_clear_pointer(temporary, g_free);
    return NULL;
  }
  FILE *file = fchmod(fd, 0600) == 0 ? fdopen(fd, "wb") : NULL;
  if (!file) {
    close(fd);
    g_unlink(*temporary);
    g_clear_pointer(temporary, g_free);
  }
  return file;
}

static GsfOutput *temporary_output(const char *path, int private_save,
                                   char **temporary) {
  if (private_save) {
    FILE *file = private_temporary(path, temporary);
    if (!file) {
      return NULL;
    }
    GsfOutput *output = gsf_output_stdio_new_FILE(*temporary, file, FALSE);
    if (!output) {
      fclose(file);
    }
    return output;
  }

  *temporary = g_strdup_printf("%s.tmp-%d", path, (int)getpid());
  GError *error = NULL;
  GsfOutput *output = *temporary ? gsf_output_stdio_new(*temporary, &error) : NULL;
  g_clear_error(&error);
  return output;
}

static int write_bytes_atomic(const char *path, const guint8 *bytes, gsize length,
                              int private_save) {
  char *temporary = NULL;
  FILE *file;
  if (private_save) {
    file = private_temporary(path, &temporary);
  } else {
    temporary = g_strdup_printf("%s.tmp-%d", path, (int)getpid());
    file = temporary ? fopen(temporary, "wb") : NULL;
  }
  if (!temporary) {
    return 0;
  }
  int ok = 0;
  if (file) {
    ok = length == 0 || fwrite(bytes, 1, length, file) == length;
    if (fclose(file) != 0) {
      ok = 0;
    }
    if (ok) {
      ok = g_rename(temporary, path) == 0;
    }
  }
  if (!ok) {
    g_unlink(temporary);
  }
  g_free(temporary);
  return ok;
}

/* The first sheet as CSV text in a memory output, or NULL on failure. */
static GsfOutput *first_sheet_csv(GnmBook *book) {
  GsfOutput *output = gsf_output_memory_new();
  if (!output) {
    return NULL;
  }
  Sheet *previous = wb_view_cur_sheet(book->view);
  wb_view_sheet_focus(book->view,
                      workbook_sheet_by_index(wb_view_get_workbook(book->view), 0));
  int ok = write_output(book->view, output, "Gnumeric_stf:stf_csv");
  wb_view_sheet_focus(book->view, previous);
  if (!ok) {
    g_object_unref(output);
    return NULL;
  }
  return output;
}

static int book_save(GnmBook *book, const char *path, int private_save) {
  int ods = extension_is(path, ".ods");
  int csv = extension_is(path, ".csv");
  int ok = 0;
  if (ods) {
    GsfOutput *output = gsf_output_memory_new();
    if (output) {
      /* The focused sheet order and print setup persist through the
         memory round trip; the archive is repacked with formats. */
      if (write_output(book->view, output, "Gnumeric_OpenCalc:odf")) {
        char *temporary = NULL;
        GsfOutput *saved = temporary_output(path, private_save, &temporary);
        if (saved) {
          ok = ods_repack(gsf_output_memory_get_bytes(GSF_OUTPUT_MEMORY(output)),
                          gsf_output_size(output), saved, book);
          if (!gsf_output_is_closed(saved)) {
            if (!gsf_output_close(saved)) {
              ok = 0;
            }
          }
          g_object_unref(saved);
          if (ok) {
            ok = g_rename(temporary, path) == 0;
          }
        }
        if (!ok) {
          if (temporary) {
            g_unlink(temporary);
          }
        }
        g_free(temporary);
      }
      g_object_unref(output);
    }
  } else if (csv) {
    GsfOutput *output = first_sheet_csv(book);
    if (output) {
      ok = write_bytes_atomic(path,
                              gsf_output_memory_get_bytes(GSF_OUTPUT_MEMORY(output)),
                              gsf_output_size(output), private_save);
      g_object_unref(output);
    }
  } else {
    char *temporary = NULL;
    GsfOutput *saved = temporary_output(path, private_save, &temporary);
    if (saved) {
      const char *format =
          extension_is(path, ".xlsx") ? "Gnumeric_Excel:xlsx2" : "Gnumeric_XmlIO:sax";
      ok = write_output(book->view, saved, format);
      if (!gsf_output_is_closed(saved)) {
        if (!gsf_output_close(saved)) {
          ok = 0;
        }
      }
      g_object_unref(saved);
      if (ok) {
        ok = g_rename(temporary, path) == 0;
      }
    }
    if (!ok) {
      if (temporary) {
        g_unlink(temporary);
      }
    }
    g_free(temporary);
  }
  if (ok) {
    mark_changed(book);
  }
  return ok;
}

/* --------------------------------------------------- cell access */

/* The formula bar and in-cell editor show the full real value. Unlike
   gnm_cell_get_entered_text, which formats literal numbers with the cell
   number format, gnm_cell_get_text_for_editing returns a full-precision
   general number, a percent as value*100 with a percent sign, dates with
   their time when present and formulas verbatim. The returned text already
   includes the apostrophe needed to re-enter a quoted literal. */
static char *cell_edit_text(GnmCell const *cell) {
  gboolean quoted = FALSE;
  int cursor = 0;
  return gnm_cell_get_text_for_editing(cell, &quoted, &cursor);
}

static char *book_cell_text(GnmBook *book, int index, int row, int column) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || row < 0 || column < 0) {
    return NULL;
  }
  GnmCell *cell = sheet_cell_get(sheet, column, row);
  if (!cell) {
    return NULL;
  }
  return cell_edit_text(cell);
}

/* General numbers take Workbook's grid rule instead of as many digits as
   fit the column; explicit number formats are kept. This only affects
   the displayed text, never the stored value. */
static void round_for_display(char *text, size_t cap) {
  if (!strchr(text, '.') && !strchr(text, 'e') && !strchr(text, 'E')) {
    return;
  }
  char *end = NULL;
  double value = g_ascii_strtod(text, &end);
  if (!end || end == text) {
    return;
  }
  double magnitude = value < 0 ? -value : value;
  if (magnitude >= 0.01) {
    g_snprintf(text, cap, "%.2f", value);
  } else if (magnitude > 0) {
    g_snprintf(text, cap, "%.2g", value);
  }
}

static char *book_cell_display(GnmBook *book, int index, int row, int column) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || row < 0 || column < 0) {
    return NULL;
  }
  GnmCell *cell = sheet_cell_get(sheet, column, row);
  if (!cell) {
    return NULL;
  }
  GnmValue const *value = gnm_cell_get_value(cell);
  if (value && value_type_of(value) == VALUE_FLOAT &&
      go_format_is_general(gnm_cell_get_format(cell))) {
    char text[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(text, sizeof text, "%.15g", value_get_as_float(value));
    size_t length = strlen(text);
    int point = strchr(text, '.') != NULL;
    int exponent = strchr(text, 'e') != NULL || strchr(text, 'E') != NULL;
    if (point && !exponent) {
      while (length > 0 && text[length - 1] == '0') {
        length--;
      }
      if (length > 0 && text[length - 1] == '.') {
        length--;
      }
      text[length] = 0;
    }
    round_for_display(text, sizeof text);
    return g_strdup(text);
  }
  char *text = gnm_cell_get_rendered_text(cell);
  if (!text) {
    return NULL;
  }
  /* Optional decimal placeholders can leave an otherwise empty dot. */
  size_t length = strlen(text);
  if (length > 0 && text[length - 1] == '.') {
    GOFormat const *format = gnm_cell_get_format(cell);
    const char *pattern = format ? go_format_as_XL(format) : NULL;
    size_t digits = pattern ? strlen(pattern) : 0;
    if (digits > 0 && pattern[digits - 1] == '#') {
      text[length - 1] = 0;
    }
  }
  return text;
}

static int book_set_cell(GnmBook *book, int index, int row, int column,
                         const char *text) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || row < 0 || row >= WB_MAX_ROWS || column < 0 || column >= WB_MAX_COLS) {
    return 0;
  }
  GnmCell *cell = sheet_cell_get(sheet, column, row);
  /* Match Gnumeric: an array cannot be changed one constituent cell at
     a time. */
  if (cell && gnm_cell_is_nonsingleton_array(cell)) {
    return 0;
  }
  if (!text || !text[0]) {
    if (cell) {
      sheet_cell_remove(sheet, cell, FALSE, TRUE);
    }
  } else {
    cell = sheet_cell_fetch(sheet, column, row);
    if (!cell) {
      return 0;
    }
    sheet_cell_set_text(cell, text, NULL);
  }
  return book_refresh_cell_change(book, index);
}

/* Resolve direct inputs before relocation loses the distinction between
   a deleted reference and an existing error. Let Gnumeric clip partial ranges. */
typedef struct {
  Sheet *sheet;
  int at, count, rows;
  GnmEvalPos pos;
} FormulaDeletion;

static int deleted_input(const GnmExpr *arg, const FormulaDeletion *edit) {
  if (GNM_EXPR_GET_OPER(arg) != GNM_EXPR_OP_CELLREF &&
      GNM_EXPR_GET_OPER(arg) != GNM_EXPR_OP_CONSTANT) {
    return 0;
  }
  GnmValue *value = gnm_expr_get_range(arg);
  if (!value) {
    return 0;
  }
  Sheet *first, *last;
  GnmRange range;
  gnm_rangeref_normalize(&value->v_range.cell, &edit->pos, &first, &last, &range);
  value_release(value);
  int low = edit->rows ? range.start.row : range.start.col;
  int high = edit->rows ? range.end.row : range.end.col;
  return first == edit->sheet && last == edit->sheet && low >= edit->at &&
         high - edit->at < edit->count;
}

static const GnmExpr *adjust_inputs(const GnmExpr *expr, GnmExprWalk *walk);

static const GnmExpr *empty_operand(GnmExprOp op) {
  return gnm_expr_new_constant(op == GNM_EXPR_OP_CAT ? value_new_string("")
                                                     : value_new_int(0));
}

static const GnmExpr *adjust_child(const GnmExpr *child, GnmExprWalk *walk) {
  const GnmExpr *next = gnm_expr_walk(child, adjust_inputs, walk->user);
  return next ? next : gnm_expr_copy(child);
}

static const GnmExpr *adjust_inputs(const GnmExpr *expr, GnmExprWalk *walk) {
  GnmExprOp op = GNM_EXPR_GET_OPER(expr);
  if (op == GNM_EXPR_OP_ADD || op == GNM_EXPR_OP_SUB || op == GNM_EXPR_OP_CAT) {
    const GnmExpr *a = expr->binary.value_a, *b = expr->binary.value_b;
    int left = deleted_input(a, walk->user), right = deleted_input(b, walk->user);
    if (!left && !right) {
      return NULL;
    }
    const GnmExpr *lhs = left ? empty_operand(op) : adjust_child(a, walk);
    const GnmExpr *rhs = right ? empty_operand(op) : adjust_child(b, walk);
    return gnm_expr_new_binary(lhs, op, rhs);
  }
  if (op != GNM_EXPR_OP_FUNCALL) {
    return NULL;
  }
  enum FormulaInput kind =
      formula_input_kind(gnm_func_get_name(expr->func.func, FALSE));
  if (kind == REQUIRED_INPUT) {
    return NULL;
  }
  for (int i = 0; i < expr->func.argc; ++i) {
    if (!deleted_input(expr->func.argv[i], walk->user)) {
      continue;
    }
    GnmExprList *args = NULL;
    for (int j = expr->func.argc - 1; j >= 0; --j) {
      const GnmExpr *arg = expr->func.argv[j];
      if (!deleted_input(arg, walk->user)) {
        args = gnm_expr_list_prepend(args, adjust_child(arg, walk));
      } else if (kind == SUM_INPUT) {
        args = gnm_expr_list_prepend(args, gnm_expr_new_constant(value_new_int(0)));
      }
    }
    if (!args && kind == LIST_INPUT) {
      /* Keep the missing-data error when no observation survives. */
      args = gnm_expr_list_prepend(args, gnm_expr_copy(expr->func.argv[0]));
    }
    return gnm_expr_new_funcall(expr->func.func, args);
  }
  return NULL;
}

typedef struct {
  GnmCell *cell;
  const GnmExprTop *original;
} FormulaUndo;

static void prepare_formulas(GnmBook *book, FormulaDeletion *edit, GArray *undo) {
  for (int index = 0; index < book->sheet_count; ++index) {
    GPtrArray *cells = sheet_cells(book_sheet(book, index), NULL);
    for (guint i = 0; i < cells->len; ++i) {
      GnmCell *cell = g_ptr_array_index(cells, i);
      if (!gnm_cell_has_expr(cell) || gnm_cell_is_array(cell)) {
        continue;
      }
      eval_pos_init_cell(&edit->pos, cell);
      const GnmExpr *next = gnm_expr_walk(cell->base.texpr->expr, adjust_inputs, edit);
      if (next) {
        FormulaUndo saved = {cell, gnm_expr_top_ref(cell->base.texpr)};
        g_array_append_val(undo, saved);
        const GnmExprTop *top = gnm_expr_top_new(next);
        sheet_cell_set_expr(cell, top);
        gnm_expr_top_unref(top);
      }
    }
    g_ptr_array_free(cells, TRUE);
  }
}

static int book_edit_structure(GnmBook *book, int index, int at, int count, int rows,
                               int insert) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || at < 0 || count < 1) {
    return 0;
  }
  GArray *undo = NULL;
  if (!insert) {
    FormulaDeletion edit = {.sheet = sheet, .at = at, .count = count, .rows = rows};
    undo = g_array_new(FALSE, FALSE, sizeof(FormulaUndo));
    prepare_formulas(book, &edit, undo);
  }
  /* libspreadsheet 1.12 returns FALSE for these shifts on success, TRUE
     on failure; mirror the legacy mapping instead of the header docs. */
  int result;
  if (rows) {
    if (insert) {
      result = sheet_insert_rows(sheet, at, count, NULL, gnm_context);
    } else {
      result = sheet_delete_rows(sheet, at, count, NULL, gnm_context);
    }
  } else {
    if (insert) {
      result = sheet_insert_cols(sheet, at, count, NULL, gnm_context);
    } else {
      result = sheet_delete_cols(sheet, at, count, NULL, gnm_context);
    }
  }
  if (undo) {
    for (guint i = 0; i < undo->len; ++i) {
      FormulaUndo saved = g_array_index(undo, FormulaUndo, i);
      if (result) {
        sheet_cell_set_expr(saved.cell, saved.original);
      }
      gnm_expr_top_unref(saved.original);
    }
    g_array_free(undo, TRUE);
  }
  if (result) {
    return 0;
  }
  return book_refresh(book);
}

static int book_row_hidden(GnmBook *book, int index, int row) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || row < 0 || row >= WB_MAX_ROWS) {
    return 0;
  }
  return sheet_row_is_hidden(sheet, row);
}

static int book_col_hidden(GnmBook *book, int index, int column) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || column < 0 || column >= WB_MAX_COLS) {
    return 0;
  }
  return sheet_col_is_hidden(sheet, column);
}

static int book_set_rows_hidden(GnmBook *book, int index, int first, int last,
                                int hidden) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return 0;
  }
  /* colrow_set_visibility takes the wanted visibility; rows are FALSE
     in its is_cols flag. */
  colrow_set_visibility(sheet, FALSE, hidden ? FALSE : TRUE, first, last);
  return book_refresh(book);
}

static double book_col_width(GnmBook *book, int index, int column) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || column < 0 || column >= WB_MAX_COLS) {
    return 0;
  }
  ColRowInfo const *info = sheet_col_get_info(sheet, column);
  if (!info || !info->visible || info->size_pixels <= 0) {
    return 0;
  }
  /* Respect explicit column widths (hard_size) and ODS column styles,
     while keeping Workbook's default column width for unstyled
     Gnumeric sheets. */
  if (!info->hard_size && !book->is_ods) {
    return 0;
  }
  return info->size_pixels;
}

static double book_row_height(GnmBook *book, int index, int row) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || row < 0 || row >= WB_MAX_ROWS) {
    return 0;
  }
  ColRowInfo const *info = sheet_row_get_info(sheet, row);
  if (!info || !info->visible || info->size_pixels <= 0) {
    return 0;
  }
  /* Respect explicit row heights (hard_size) and tall ODS rows; default
     body rows keep Workbook's comfortable 22px row height. */
  if (!info->hard_size && (!book->is_ods || info->size_pixels <= 22)) {
    return 0;
  }
  return info->size_pixels;
}

static double book_col_distance_pts(GnmBook *book, int index, int from, int to) {
  Sheet *sheet = book_sheet(book, index);
  return sheet ? sheet_col_get_distance_pts(sheet, from, to) : 0;
}

static double book_row_distance_pts(GnmBook *book, int index, int from, int to) {
  Sheet *sheet = book_sheet(book, index);
  return sheet ? sheet_row_get_distance_pts(sheet, from, to) : 0;
}

static int book_cell_merge(GnmBook *book, int index, int row, int column,
                           int *out_start_row, int *out_start_col, int *out_end_row,
                           int *out_end_col) {
  if (row < 0 || column < 0 || row >= WB_MAX_ROWS || column >= WB_MAX_COLS) {
    return 0;
  }
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return 0;
  }
  GnmCellPos position;
  position.col = column;
  position.row = row;
  GnmRange const *found = gnm_sheet_merge_contains_pos(sheet, &position);
  if (!found) {
    return 0;
  }
  *out_start_row = found->start.row;
  *out_start_col = found->start.col;
  *out_end_row = found->end.row;
  *out_end_col = found->end.col;
  return 1;
}

/* --------------------------------------------------- styles */

static void border_read(GnmStyle const *style, GnmStyleElement element, guint32 *rgba,
                        int *width) {
  *rgba = 0;
  *width = 0;
  GnmBorder const *border = gnm_style_get_border(style, element);
  if (!border || border->line_type <= 0) {
    return;
  }
  int t = (int)border->line_type;
  *width = (t == 2 || t == 5 || t == 6 || t == 8 || t == 10 || t == 12) ? 2 : 1;
  if (border->color && !border->color->is_auto) {
    *rgba = border->color->go_color;
  } else {
    *rgba = 0x000000ff;
  }
}

static int book_sheet_tab_color(GnmBook *book, int index, guint32 *bg, guint32 *fg,
                                int *has_bg, int *has_fg) {
  *bg = 0;
  *fg = 0;
  *has_bg = 0;
  *has_fg = 0;
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return 0;
  }
  GnmColor *back = NULL;
  GnmColor *ink = NULL;
  g_object_get(sheet, "tab-background", &back, "tab-foreground", &ink, NULL);
  if (back) {
    if (!back->is_auto) {
      *bg = back->go_color;
      *has_bg = 1;
    }
    style_color_unref(back);
  }
  if (ink) {
    if (!ink->is_auto) {
      *fg = ink->go_color;
      *has_fg = 1;
    }
    style_color_unref(ink);
  }
  return *has_bg || *has_fg;
}

/* Cell style with conditional formats overlaid; colors pack as 0xRRGGBBAA. */
static int book_cell_style(GnmBook *book, int index, int row, int column,
                           guint32 *bg_rgba, guint32 *fg_rgba, int *has_bg, int *has_fg,
                           int *bold, int *italic, int *underline, int *align_h,
                           int *wrap, double *font_size, char *font_name,
                           size_t font_name_cap, guint32 *border_rgba,
                           int *border_width) {
  if (row < 0 || column < 0 || row >= WB_MAX_ROWS || column >= WB_MAX_COLS) {
    return 0;
  }
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return 0;
  }
  GnmStyle const *style = sheet_style_get(sheet, column, row);
  if (!style) {
    return 0;
  }
  GnmStyle const *active = style;
  GPtrArray *overlay = NULL;
  GnmStyleConditions const *conditions = gnm_style_get_conditions(style);
  if (conditions) {
    GnmEvalPos ep;
    memset(&ep, 0, sizeof ep);
    ep.eval.col = column;
    ep.eval.row = row;
    ep.sheet = sheet;
    ep.dep = NULL;
    ep.array_texpr = NULL;
    int matched = gnm_style_conditions_eval(conditions, &ep);
    if (matched >= 0) {
      overlay = gnm_style_conditions_overlay(conditions, style);
      if (overlay && (guint)matched < overlay->len &&
          g_ptr_array_index(overlay, matched)) {
        active = g_ptr_array_index(overlay, matched);
      }
    }
  }
  if (gnm_style_get_pattern(active) > 0) {
    GnmColor const *back = gnm_style_get_back_color(active);
    if (back && !back->is_auto) {
      *bg_rgba = back->go_color;
      *has_bg = 1;
    }
  }
  GnmColor const *ink = gnm_style_get_font_color(active);
  if (ink && !ink->is_auto) {
    *fg_rgba = ink->go_color;
    *has_fg = 1;
  }
  /* Number-format color overrides (e.g. [Red] for negative values). */
  GnmCell *cell = sheet_cell_get(sheet, column, row);
  if (cell) {
    GOColor rc = gnm_cell_get_render_color(cell);
    if (rc != 0 && rc != 0x000000ff) {
      *fg_rgba = rc;
      *has_fg = 1;
    }
  }
  *bold = gnm_style_get_font_bold(active);
  *italic = gnm_style_get_font_italic(active);
  *underline = gnm_style_get_font_uline(active) != UNDERLINE_NONE;
  *align_h = (int)gnm_style_get_align_h(active);
  *wrap = gnm_style_get_wrap_text(active);
  *font_size = gnm_style_get_font_size(active);
  const char *name = gnm_style_get_font_name(active);
  if (name) {
    g_strlcpy(font_name, name, font_name_cap);
  } else {
    font_name[0] = 0;
  }
  /* MSTYLE_BORDER_TOP=2, BOTTOM=3, LEFT=4, RIGHT=5 */
  border_read(active, MSTYLE_BORDER_TOP, &border_rgba[0], &border_width[0]);
  border_read(active, MSTYLE_BORDER_BOTTOM, &border_rgba[1], &border_width[1]);
  border_read(active, MSTYLE_BORDER_LEFT, &border_rgba[2], &border_width[2]);
  border_read(active, MSTYLE_BORDER_RIGHT, &border_rgba[3], &border_width[3]);
  if (overlay) {
    g_ptr_array_unref(overlay);
  }
  return 1;
}

/* Style one rectangular region. Colors pack as 0xRRGGBBAA; zero leaves
   the element at its default. Existing elements are kept, the way
   imported styles survive. */
static int book_style_range(GnmBook *book, int index, int start_row, int start_col,
                            int end_row, int end_col, guint32 back_rgba,
                            guint32 ink_rgba, int bold) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || start_row < 0 || start_col < 0 || end_row < start_row ||
      end_col < start_col || end_row >= WB_MAX_ROWS || end_col >= WB_MAX_COLS) {
    return 0;
  }
  GnmStyle *style = gnm_style_new();
  if (!style) {
    return 0;
  }
  if (back_rgba) {
    /* A background shows only with a solid pattern on top of it. */
    gnm_style_set_back_color(style, gnm_color_new_go(back_rgba));
    gnm_style_set_pattern(style, 1);
  }
  if (ink_rgba) {
    gnm_style_set_font_color(style, gnm_color_new_go(ink_rgba));
  }
  if (bold) {
    gnm_style_set_font_bold(style, TRUE);
  }
  GnmRange range;
  range.start.col = start_col;
  range.start.row = start_row;
  range.end.col = end_col;
  range.end.row = end_row;
  sheet_style_apply_range(sheet, &range, style);
  mark_changed(book);
  return 1;
}

/* Apply only the requested style element; keep existing formulas and
   other styles. */
static int book_format_range(GnmBook *book, int index, int r0, int c0, int r1, int c1,
                             int command) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || r0 < 0 || c0 < 0 || r1 < r0 || c1 < c0 || r1 >= WB_MAX_ROWS ||
      c1 >= WB_MAX_COLS) {
    return 0;
  }
  int valid =
      command == 500 || command == 501 || command == 502 || command == 503 ||
      command == 504 || (command >= 510 && command <= 518) ||
      (command >= 520 && command <= 528) || (command >= 530 && command <= 535) ||
      (command >= 540 && command <= 545) || (command >= 550 && command <= 552) ||
      (command >= 560 && command <= 564) || (command >= 570 && command <= 575) ||
      (command >= 580 && command <= 584);
  if (!valid) {
    return 0;
  }
  int bold = 0;
  int italic = 0;
  int underline = 0;
  int align = 0;
  int has_bg = 0;
  int has_fg = 0;
  int dummy[4] = {0, 0, 0, 0};
  guint32 colors[4] = {0, 0, 0, 0};
  char name[128];
  name[0] = 0;
  double size = 10;
  book_cell_style(book, index, r0, c0, &colors[0], &colors[1], &has_bg, &has_fg, &bold,
                  &italic, &underline, &align, dummy, &size, name, sizeof name, colors,
                  dummy);
  if (command == 513 || command == 514) {
    GnmRange merge;
    merge.start.row = r0;
    merge.start.col = c0;
    merge.end.row = r1;
    merge.end.col = c1;
    if (command == 513) {
      /* A single cell has nothing to merge; clear wipes the covered cells. */
      if (r0 == r1 && c0 == c1) {
        return 0;
      }
      /* gnm_sheet_merge_add reports TRUE on failure. */
      if (gnm_sheet_merge_add(sheet, &merge, TRUE, NULL)) {
        return 0;
      }
    } else {
      GSList *overlaps = gnm_sheet_merge_get_overlap(sheet, &merge);
      if (!overlaps) {
        return 0;
      }
      for (GSList *node = overlaps; node; node = node->next) {
        gnm_sheet_merge_remove(sheet, (GnmRange const *)node->data);
      }
      g_slist_free(overlaps);
    }
    mark_changed(book);
    return 1;
  }
  GnmStyle *style = gnm_style_new();
  if (!style) {
    return 0;
  }
  GnmStyle const *base = sheet_style_get(sheet, c0, r0);
  if (command == 500) {
    gnm_style_set_font_bold(style, !bold);
  } else if (command == 501) {
    gnm_style_set_font_italic(style, !italic);
  } else if (command == 502) {
    gnm_style_set_font_uline(style, underline ? UNDERLINE_NONE : UNDERLINE_SINGLE);
  } else if (command >= 510 && command <= 512) {
    static const int alignments[3] = {2, 8, 4};
    gnm_style_set_align_h(style, (GnmHAlign)alignments[command - 510]);
  } else if (command == 515 || command == 516) {
    int next = gnm_style_get_indent(base) + (command == 515 ? -1 : 1);
    gnm_style_set_indent(style, CLAMP(next, 0, 15));
    gnm_style_set_align_h(style, GNM_HALIGN_LEFT);
  } else if (command == 517) {
    gnm_style_set_wrap_text(style, !gnm_style_get_wrap_text(base));
  } else if (command == 518) {
    gnm_style_set_align_h(style, align == GNM_HALIGN_CENTER_ACROSS_SELECTION
                                     ? GNM_HALIGN_GENERAL
                                     : GNM_HALIGN_CENTER_ACROSS_SELECTION);
  } else if (command == 527 || command == 528) {
    GOFormat const *old = gnm_style_get_format(base);
    if (go_format_is_general(old)) {
      gnm_style_set_format_text(style, command == 527 ? "0.0" : "0");
    } else {
      GOFormat *next =
          command == 527 ? go_format_inc_precision(old) : go_format_dec_precision(old);
      if (!next) {
        gnm_style_unref(style);
        return 0;
      }
      gnm_style_set_format(style, next);
      go_format_unref(next);
    }
  } else if (command >= 570 && command <= 575) {
    for (int side = 0; side < 4; side++) {
      if (command <= 571 || command == 572 + side) {
        GnmBorder *border =
            command == 570
                ? NULL
                : gnm_style_border_fetch(GNM_STYLE_BORDER_THIN,
                                         gnm_color_new_go(0x243449ff),
                                         side < 2 ? GNM_STYLE_BORDER_HORIZONTAL
                                                  : GNM_STYLE_BORDER_VERTICAL);
        gnm_style_set_border(style, (GnmStyleElement)(MSTYLE_BORDER_TOP + side),
                             border);
      }
    }
  } else if (command >= 580 && command <= 582) {
    static const GnmVAlign values[] = {GNM_VALIGN_TOP, GNM_VALIGN_CENTER,
                                       GNM_VALIGN_BOTTOM};
    gnm_style_set_align_v(style, values[command - 580]);
  } else if (command == 583 || command == 584) {
    GOFontScript target = command == 583 ? GO_FONT_SCRIPT_SUPER : GO_FONT_SCRIPT_SUB;
    gnm_style_set_font_script(style, gnm_style_get_font_script(base) == target
                                         ? GO_FONT_SCRIPT_STANDARD
                                         : target);
  } else if (command == 503 || command == 504) {
    double next = size < 6 ? 10 : size;
    next += command == 503 ? 2.0 : -2.0;
    next = next < 6 ? 6 : next;
    next = next > 72 ? 72 : next;
    gnm_style_set_font_size(style, next);
  } else if (command >= 560 && command <= 564) {
    static const double sizes[5] = {10, 12, 14, 18, 24};
    gnm_style_set_font_size(style, sizes[command - 560]);
  } else if (command >= 520 && command <= 524) {
    static const char *const formats[5] = {"General", "0.00", "$#,##0.00", "0.00%",
                                           "yyyy-mm-dd"};
    gnm_style_set_format_text(style, formats[command - 520]);
  } else if (command == 525 || command == 526) {
    gnm_style_set_format_text(style,
                              command == 525 ? "#,##0.00" : "yyyy-mm-dd hh:mm:ss");
  } else if (command >= 550 && command <= 552) {
    static const char *const fonts[3] = {"Noto Sans", "Noto Serif", "DejaVu Sans Mono"};
    gnm_style_set_font_name(style, fonts[command - 550]);
  } else if (command >= 530 && command <= 535) {
    static const guint32 inks[6] = {0x000000ff, 0xc62828ff, 0x168a42ff,
                                    0x2457d6ff, 0xffffffff, 0x843bb5ff};
    gnm_style_set_font_color(style, gnm_color_new_go(inks[command - 530]));
  } else if (command >= 540 && command <= 545) {
    static const guint32 backs[6] = {0xffffffff, 0xffec99ff, 0xb8e8c4ff,
                                     0xb9d8ffff, 0xdac5f4ff, 0xf7c8c8ff};
    gnm_style_set_back_color(style, gnm_color_new_go(backs[command - 540]));
    gnm_style_set_pattern(style, command == 540 ? 0 : 1);
  }
  GnmRange range;
  range.start.row = r0;
  range.start.col = c0;
  range.end.row = r1;
  range.end.col = c1;
  sheet_style_apply_range(sheet, &range, style);
  /* Number formats render lazily; drop the old rendered text. */
  sheet_range_unrender(sheet, &range);
  mark_changed(book);
  return 1;
}

/* --------------------------------------------------- charts */

static GSList *book_chart_list(GnmBook *book, int index, Sheet **sheet) {
  *sheet = book_sheet(book, index);
  if (!*sheet) {
    return NULL;
  }
  return sheet_objects_get(*sheet, NULL, sheet_object_graph_get_type());
}

static int book_chart_count(GnmBook *book, int index) {
  Sheet *sheet = NULL;
  GSList *list = book_chart_list(book, index, &sheet);
  int count = g_slist_length(list);
  if (list) {
    g_slist_free(list);
  }
  return count;
}

static SheetObject *book_chart_object(GnmBook *book, int index, int chart_index,
                                      Sheet **sheet) {
  GSList *list = book_chart_list(book, index, sheet);
  SheetObject *found = NULL;
  int at = 0;
  for (GSList *node = list; node; node = node->next, at++) {
    if (at == chart_index) {
      found = node->data;
      break;
    }
  }
  if (list) {
    g_slist_free(list);
  }
  return found;
}

static int book_chart_bounds(GnmBook *book, int index, int chart_index,
                             double *points) {
  Sheet *sheet = NULL;
  SheetObject *object = book_chart_object(book, index, chart_index, &sheet);
  if (!object || !sheet) {
    return 0;
  }
  SheetObjectAnchor const *anchor = sheet_object_get_anchor(object);
  if (!anchor) {
    return 0;
  }
  sheet_object_anchor_to_pts(anchor, sheet, points);
  return 1;
}

/* ZX resources are immutable and live as long as their runtime. Keep only
   recent handles in the owning book. After an edit (including undo), reuse
   one only if rendering the new revision produces exactly the same PNG. */
static int chart_cache_find(ZxRuntime *r, GnmBook *book, GnmChartCache key,
                            const GByteArray *png, ZxValue *result) {
  for (int i = 0; i < book->chart_count; i++) {
    GnmChartCache entry = book->charts[i];
    if (entry.sheet != key.sheet || entry.chart != key.chart ||
        entry.width != key.width || entry.height != key.height) {
      continue;
    }
    if (png) {
      const ZxResource *old = &r->program.resources[entry.resource];
      if (old->length != png->len || memcmp(old->bytes, png->data, png->len)) {
        continue;
      }
    } else if (entry.revision != book->revision) {
      continue;
    }
    entry.revision = book->revision;
    memmove(book->charts + 1, book->charts, i * sizeof entry);
    book->charts[0] = entry;
    *result = zx_resource(r, entry.resource);
    return 1;
  }
  return 0;
}

static cairo_status_t png_write(void *closure, const unsigned char *data,
                                unsigned int length) {
  GByteArray *buffer = closure;
  g_byte_array_append(buffer, data, length);
  return CAIRO_STATUS_SUCCESS;
}

/* Render the chart into a PNG image resource. Width clamps keep the
   editor's cache bounded; the resource is reused while unchanged. */
static int book_chart_png(ZxRuntime *r, GnmBook *book, int index, int chart_index,
                          int width, int height, ZxValue *result) {
  if (width < 80) {
    width = 80;
  }
  if (width > 1280) {
    width = 1280;
  }
  if (height < 60) {
    height = 60;
  }
  if (height > 960) {
    height = 960;
  }
  GnmChartCache key = {index, chart_index, width, height, book->revision, 0};
  if (chart_cache_find(r, book, key, NULL, result)) {
    return 1;
  }
  Sheet *sheet = NULL;
  SheetObject *object = book_chart_object(book, index, chart_index, &sheet);
  if (!object || !sheet) {
    return 0;
  }
  GogGraph *graph = sheet_object_graph_get_gog(object);
  if (!graph) {
    return 0;
  }
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
  cairo_paint(cr);
  gog_graph_render_to_cairo(graph, cr, (double)width, (double)height);
  cairo_destroy(cr);
  GByteArray *buffer = g_byte_array_new();
  cairo_status_t status = cairo_surface_write_to_png_stream(surface, png_write, buffer);
  cairo_surface_destroy(surface);
  if (status != CAIRO_STATUS_SUCCESS) {
    g_byte_array_unref(buffer);
    return 0;
  }
  if (chart_cache_find(r, book, key, buffer, result)) {
    g_byte_array_unref(buffer);
    return 1;
  }
  size_t length = buffer->len;
  unsigned char *bytes = g_byte_array_free(buffer, FALSE);
  key.resource = zx_resource_append(r, "image/png", bytes, length);
  if (!book->charts) {
    book->charts = g_new(GnmChartCache, CHART_CACHE_LIMIT);
  }
  if (book->chart_count < CHART_CACHE_LIMIT) {
    book->chart_count++;
  }
  memmove(book->charts + 1, book->charts, (book->chart_count - 1) * sizeof key);
  book->charts[0] = key;
  *result = zx_resource(r, key.resource);
  return 1;
}

/* --------------------------------------------------- clipboard */

/* Native cell regions snapshot contents and complete styles at copy
   time. PASTE_ALL_CELL: contents, formats, comments and cell objects,
   without column widths. */
static GnmClipboard *book_copy_range(GnmBook *book, int index, int r0, int c0, int r1,
                                     int c1) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || r0 < 0 || c0 < 0 || r1 < r0 || c1 < c0 || r1 >= WB_MAX_ROWS ||
      c1 >= WB_MAX_COLS) {
    return NULL;
  }
  GnmRange range;
  range.start.col = c0;
  range.start.row = r0;
  range.end.col = c1;
  range.end.row = r1;
  GnmCellRegion *region = clipboard_copy_range(sheet, &range);
  if (!region) {
    return NULL;
  }
  GnmClipboard *copy = g_new0(GnmClipboard, 1);
  copy->region = region;
  copy->view = g_object_ref(book->view);
  copy->sheet = g_object_ref(sheet);
  copy->rows = r1 - r0 + 1;
  copy->columns = c1 - c0 + 1;
  return copy;
}

static int book_paste_range(GnmBook *book, int index, int row, int column,
                            GnmClipboard *copy) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || !copy || !copy->region || row < 0 || column < 0 ||
      row + copy->rows > WB_MAX_ROWS || column + copy->columns > WB_MAX_COLS) {
    return 0;
  }
  GnmPasteTarget target;
  target.sheet = sheet;
  target.range.start.col = column;
  target.range.start.row = row;
  target.range.end.col = column + copy->columns - 1;
  target.range.end.row = row + copy->rows - 1;
  target.paste_flags = PASTE_ALL_CELL;
  /* clipboard_paste_region also reports success as FALSE in 1.12. */
  if (clipboard_paste_region(copy->region, &target, gnm_context) != 0) {
    return 0;
  }
  return book_refresh(book);
}

/* --------------------------------------------------- undo snapshots */

/* A snapshot serializes the whole document with its URI, so restoring
   keeps relative workbook links working. */
static GnmSnapshot *book_snapshot(GnmBook *book) {
  GsfOutput *output = gsf_output_memory_new();
  if (!output) {
    return NULL;
  }
  if (!write_output(book->view, output, "Gnumeric_XmlIO:sax")) {
    g_object_unref(output);
    return NULL;
  }
  /* Undo retains many snapshots. Drop the serialization stream and its
     spare growth capacity once each snapshot has been serialized. */
  gsf_off_t length = gsf_output_size(output);
  const guint8 *bytes = gsf_output_memory_get_bytes(GSF_OUTPUT_MEMORY(output));
  if (!bytes || length <= 0 || (guint64)length > G_MAXSIZE) {
    g_object_unref(output);
    return NULL;
  }
  GnmSnapshot *snapshot = g_new0(GnmSnapshot, 1);
  snapshot->length = (gsize)length;
  snapshot->bytes = g_memdup2(bytes, snapshot->length);
  g_object_unref(output);
  Workbook *workbook = wb_view_get_workbook(book->view);
  const char *uri = go_doc_get_uri(GO_DOC(workbook));
  snapshot->uri = uri ? g_strdup(uri) : NULL;
  unsigned cells = 0;
  unsigned count = workbook_sheet_count(workbook);
  for (unsigned index = 0; index < count; index++) {
    cells += sheet_cells_count(workbook_sheet_by_index(workbook, (int)index));
  }
  snapshot->cells = (int)cells;
  return snapshot;
}

static int book_restore_snapshot(GnmBook *book, GnmSnapshot *snapshot) {
  if (!snapshot || !snapshot->bytes || !snapshot->length) {
    return 0;
  }
  WorkbookView *view =
      read_document(snapshot->bytes, snapshot->length, snapshot->uri, OPEN_GNUMERIC);
  if (!view) {
    return 0;
  }
  g_object_unref(book->view);
  book->view = view;
  return book_refresh(book);
}

/* --------------------------------------------------- sheets */

static int sheet_name_available(Workbook *wb, Sheet *current, const char *name) {
  if (!name || !*name || !g_utf8_validate(name, -1, NULL) ||
      g_utf8_strlen(name, -1) > 31 || strpbrk(name, "[]:*?/\\")) {
    return 0;
  }
  Sheet *existing = workbook_sheet_by_name(wb, name);
  return !existing || existing == current;
}

static int sheets_changed(GnmBook *book) {
  return book_refresh(book);
}

static int book_add_sheet(GnmBook *book, const char *name) {
  if (!book->view) {
    return 0;
  }
  Workbook *workbook = wb_view_get_workbook(book->view);
  if (!sheet_name_available(workbook, NULL, name)) {
    return 0;
  }
  Sheet *added = workbook_sheet_add(workbook, -1, 256, 65536);
  if (!added) {
    return 0;
  }
  g_object_set(added, "name", name, NULL);
  return sheets_changed(book);
}

static int book_sheet_visible(GnmBook *book, int index) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return 1;
  }
  int visibility = 0;
  g_object_get(sheet, "visibility", &visibility, NULL);
  return visibility == 0;
}

static int another_visible_sheet(GnmBook *book, int index) {
  for (int i = 0; i < book->sheet_count; i++) {
    if (i != index && book_sheet_visible(book, i)) {
      return 1;
    }
  }
  return 0;
}

static int book_set_sheet_visible(GnmBook *book, int index, int visible) {
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || (!visible && !another_visible_sheet(book, index))) {
    return 0;
  }
  g_object_set(sheet, "visibility", visible ? 0 : 1, NULL);
  book->revision++;
  return 1;
}

/* --------------------------------------------------- methods */

static ZxValue method_free(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "free");
  if (!book->closed) {
    workbook_release(book);
  }
  return zx_null();
}

static ZxValue method_is_ods(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                             size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "isOds");
  return zx_boolean(book->is_ods);
}

static ZxValue method_revision(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                               size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "revision");
  return zx_number((double)book->revision);
}

static ZxValue method_sheet_count(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                  size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "sheetCount");
  return zx_number(book->sheet_count);
}

static ZxValue method_sheet_name(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "sheetName");
  int index = (int)zx_check_number(args, count, 1, "sheetName");
  if (index < 0 || index >= book->sheet_count) {
    return zx_utf8(r, "");
  }
  return zx_utf8(r, book->sheets[index].name ? book->sheets[index].name : "");
}

static ZxValue method_sheet_visible(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                    size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "sheetVisible");
  int index = (int)zx_check_number(args, count, 1, "sheetVisible");
  return zx_boolean(book_sheet_visible(book, index));
}

static ZxValue method_set_sheet_visible(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                        size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "setSheetVisible");
  int index = (int)zx_check_number(args, count, 1, "setSheetVisible");
  if (count < 3) {
    zx_error("setSheetVisible needs two arguments");
  }
  int visible = zx_truth(args[2]);
  return zx_boolean(book_set_sheet_visible(book, index, visible));
}

static ZxValue method_add_sheet(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "addSheet");
  char *name = zx_check_string(r, args, count, 1, NULL, "addSheet");
  int ok = book_add_sheet(book, name);
  free(name);
  return zx_boolean(ok);
}

static ZxValue named_sheet_change(ZxRuntime *r, const ZxValue *args, size_t count,
                                  int duplicate) {
  const char *op = duplicate ? "duplicateSheet" : "renameSheet";
  GnmBook *book = check_book(args, count, op);
  int index = (int)zx_check_number(args, count, 1, op);
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return zx_boolean(0);
  }
  Workbook *wb = wb_view_get_workbook(book->view);
  char *name = zx_check_string(r, args, count, 2, NULL, op);
  if (!sheet_name_available(wb, duplicate ? NULL : sheet, name)) {
    free(name);
    return zx_boolean(0);
  }
  if (duplicate) {
    sheet = sheet_dup(sheet);
    if (!sheet) {
      free(name);
      return zx_boolean(0);
    }
    workbook_sheet_attach_at_pos(wb, sheet, index + 1);
    g_object_set(sheet, "visibility", GNM_SHEET_VISIBILITY_VISIBLE, NULL);
  }
  g_object_set(sheet, "name", name, NULL);
  free(name);
  return zx_boolean(sheets_changed(book));
}

static ZxValue method_rename_sheet(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)fn;
  return named_sheet_change(r, args, count, 0);
}

static ZxValue method_duplicate_sheet(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                      size_t count) {
  (void)fn;
  return named_sheet_change(r, args, count, 1);
}

static ZxValue method_move_sheet(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "moveSheet");
  int index = (int)zx_check_number(args, count, 1, "moveSheet");
  int dest = (int)zx_check_number(args, count, 2, "moveSheet");
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || dest < 0 || dest >= book->sheet_count) {
    return zx_boolean(0);
  }
  workbook_sheet_move(sheet, dest - index);
  return zx_boolean(sheets_changed(book));
}

static ZxValue method_delete_sheet(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "deleteSheet");
  int index = (int)zx_check_number(args, count, 1, "deleteSheet");
  Sheet *sheet = book_sheet(book, index);
  if (!sheet || !another_visible_sheet(book, index)) {
    return zx_boolean(0);
  }
  workbook_sheet_delete(sheet);
  return zx_boolean(sheets_changed(book));
}

static ZxValue method_set_tab_color(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                    size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "setSheetTabColor");
  int index = (int)zx_check_number(args, count, 1, "setSheetTabColor");
  guint32 rgba = (guint32)zx_check_number(args, count, 2, "setSheetTabColor");
  Sheet *sheet = book_sheet(book, index);
  if (!sheet) {
    return zx_boolean(0);
  }
  GnmColor *color = rgba ? gnm_color_new_go(rgba) : NULL;
  g_object_set(sheet, "tab-background", color, "tab-foreground", NULL, NULL);
  if (color) {
    style_color_unref(color);
  }
  book->revision++;
  return zx_boolean(1);
}

static ZxValue method_rows(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "rows");
  int index = (int)zx_check_number(args, count, 1, "rows");
  if (index < 0 || index >= book->sheet_count || book->sheets[index].max_row < 0) {
    return zx_number(1);
  }
  return zx_number(book->sheets[index].max_row + 1);
}

static ZxValue method_columns(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                              size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "columns");
  int index = (int)zx_check_number(args, count, 1, "columns");
  if (index < 0 || index >= book->sheet_count || book->sheets[index].max_col < 0) {
    return zx_number(1);
  }
  return zx_number(book->sheets[index].max_col + 1);
}

static ZxValue method_cell_count(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "cellCount");
  Workbook *workbook = wb_view_get_workbook(book->view);
  unsigned cells = 0;
  unsigned sheets = workbook_sheet_count(workbook);
  for (unsigned index = 0; index < sheets; index++) {
    cells += sheet_cells_count(workbook_sheet_by_index(workbook, (int)index));
  }
  return zx_number((double)cells);
}

static ZxValue method_cell_text(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "cellText");
  int sheet = (int)zx_check_number(args, count, 1, "cellText");
  int row = (int)zx_check_number(args, count, 2, "cellText");
  int column = (int)zx_check_number(args, count, 3, "cellText");
  char *text = book_cell_text(book, sheet, row, column);
  if (!text) {
    return zx_utf8(r, "");
  }
  ZxValue result = zx_utf8(r, text);
  g_free(text);
  return result;
}

static ZxValue method_cell_display(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "cellDisplay");
  int sheet = (int)zx_check_number(args, count, 1, "cellDisplay");
  int row = (int)zx_check_number(args, count, 2, "cellDisplay");
  int column = (int)zx_check_number(args, count, 3, "cellDisplay");
  char *text = book_cell_display(book, sheet, row, column);
  if (!text) {
    return zx_utf8(r, "");
  }
  ZxValue result = zx_utf8(r, text);
  g_free(text);
  return result;
}

static ZxValue method_set_cell(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                               size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "setCell");
  int sheet = (int)zx_check_number(args, count, 1, "setCell");
  int row = (int)zx_check_number(args, count, 2, "setCell");
  int column = (int)zx_check_number(args, count, 3, "setCell");
  char *text = zx_check_string(r, args, count, 4, NULL, "setCell");
  int ok = book_set_cell(book, sheet, row, column, text);
  free(text);
  return zx_boolean(ok);
}

static ZxValue method_evaluate(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                               size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "evaluate");
  if (book->view) {
    workbook_recalc_all(wb_view_get_workbook(book->view));
    book_refresh(book);
  }
  return zx_null();
}

static ZxValue method_evaluate_changed(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                       size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "evaluateChanged");
  int sheet = (int)zx_check_number(args, count, 1, "evaluateChanged");
  if (book->view) {
    book_refresh_cell_change(book, sheet);
  }
  return zx_null();
}

static ZxValue method_edit_structure(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                     size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "editStructure");
  int sheet = (int)zx_check_number(args, count, 1, "editStructure");
  int at = (int)zx_check_number(args, count, 2, "editStructure");
  int amount = (int)zx_check_number(args, count, 3, "editStructure");
  if (count < 6) {
    zx_error("editStructure needs five arguments");
  }
  int rows = zx_truth(args[4]);
  int insert = zx_truth(args[5]);
  return zx_boolean(book_edit_structure(book, sheet, at, amount, rows, insert));
}

static ZxValue method_row_hidden(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "rowHidden");
  int sheet = (int)zx_check_number(args, count, 1, "rowHidden");
  int row = (int)zx_check_number(args, count, 2, "rowHidden");
  return zx_boolean(book_row_hidden(book, sheet, row));
}

static ZxValue method_col_hidden(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "colHidden");
  int sheet = (int)zx_check_number(args, count, 1, "colHidden");
  int column = (int)zx_check_number(args, count, 2, "colHidden");
  return zx_boolean(book_col_hidden(book, sheet, column));
}

static ZxValue method_set_rows_hidden(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                      size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "setRowsHidden");
  int sheet = (int)zx_check_number(args, count, 1, "setRowsHidden");
  int first = (int)zx_check_number(args, count, 2, "setRowsHidden");
  int last = (int)zx_check_number(args, count, 3, "setRowsHidden");
  if (count < 5) {
    zx_error("setRowsHidden needs four arguments");
  }
  int hidden = zx_truth(args[4]);
  return zx_boolean(book_set_rows_hidden(book, sheet, first, last, hidden));
}

static ZxValue method_col_width(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "colWidth");
  int sheet = (int)zx_check_number(args, count, 1, "colWidth");
  int column = (int)zx_check_number(args, count, 2, "colWidth");
  return zx_number(book_col_width(book, sheet, column));
}

static ZxValue method_row_height(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "rowHeight");
  int sheet = (int)zx_check_number(args, count, 1, "rowHeight");
  int row = (int)zx_check_number(args, count, 2, "rowHeight");
  return zx_number(book_row_height(book, sheet, row));
}

static ZxValue method_col_distance(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "colDistancePts");
  int sheet = (int)zx_check_number(args, count, 1, "colDistancePts");
  int from = (int)zx_check_number(args, count, 2, "colDistancePts");
  int to = (int)zx_check_number(args, count, 3, "colDistancePts");
  return zx_number(book_col_distance_pts(book, sheet, from, to));
}

static ZxValue method_row_distance(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "rowDistancePts");
  int sheet = (int)zx_check_number(args, count, 1, "rowDistancePts");
  int from = (int)zx_check_number(args, count, 2, "rowDistancePts");
  int to = (int)zx_check_number(args, count, 3, "rowDistancePts");
  return zx_number(book_row_distance_pts(book, sheet, from, to));
}

static ZxValue method_cell_merge(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "cellMerge");
  int sheet = (int)zx_check_number(args, count, 1, "cellMerge");
  int row = (int)zx_check_number(args, count, 2, "cellMerge");
  int column = (int)zx_check_number(args, count, 3, "cellMerge");
  int start_row, start_col, end_row, end_col;
  if (!book_cell_merge(book, sheet, row, column, &start_row, &start_col, &end_row,
                       &end_col)) {
    return zx_null();
  }
  ZxValue keys[] = {zx_utf8(r, "startRow"), zx_utf8(r, "startCol"),
                    zx_utf8(r, "endRow"), zx_utf8(r, "endCol")};
  ZxValue values[] = {zx_number(start_row), zx_number(start_col), zx_number(end_row),
                      zx_number(end_col)};
  return zx_object(r, keys, values, 4);
}

static ZxValue method_cell_style(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "cellStyle");
  int sheet = (int)zx_check_number(args, count, 1, "cellStyle");
  int row = (int)zx_check_number(args, count, 2, "cellStyle");
  int column = (int)zx_check_number(args, count, 3, "cellStyle");
  guint32 bg = 0, fg = 0;
  int has_bg = 0, has_fg = 0, bold = 0, italic = 0, underline = 0, align = 0, wrap = 0;
  double size = 10;
  char name[128] = {0};
  guint32 borders[4] = {0, 0, 0, 0};
  int widths[4] = {0, 0, 0, 0};
  if (!book_cell_style(book, sheet, row, column, &bg, &fg, &has_bg, &has_fg, &bold,
                       &italic, &underline, &align, &wrap, &size, name, sizeof name,
                       borders, widths)) {
    return zx_null();
  }
  GnmStyle const *base = sheet_style_get(book_sheet(book, sheet), column, row);
  ZxValue keys[] = {zx_utf8(r, "bgRgba"),
                    zx_utf8(r, "fgRgba"),
                    zx_utf8(r, "hasBg"),
                    zx_utf8(r, "hasFg"),
                    zx_utf8(r, "bold"),
                    zx_utf8(r, "italic"),
                    zx_utf8(r, "underline"),
                    zx_utf8(r, "alignH"),
                    zx_utf8(r, "wrap"),
                    zx_utf8(r, "fontSize"),
                    zx_utf8(r, "fontName"),
                    zx_utf8(r, "borderTopRgba"),
                    zx_utf8(r, "borderBottomRgba"),
                    zx_utf8(r, "borderLeftRgba"),
                    zx_utf8(r, "borderRightRgba"),
                    zx_utf8(r, "borderTopWidth"),
                    zx_utf8(r, "borderBottomWidth"),
                    zx_utf8(r, "borderLeftWidth"),
                    zx_utf8(r, "borderRightWidth"),
                    zx_utf8(r, "indent"),
                    zx_utf8(r, "alignV"),
                    zx_utf8(r, "script")};
  ZxValue values[] = {zx_number(bg),
                      zx_number(fg),
                      zx_boolean(has_bg != 0),
                      zx_boolean(has_fg != 0),
                      zx_boolean(bold != 0),
                      zx_boolean(italic != 0),
                      zx_boolean(underline != 0),
                      zx_number(align),
                      zx_boolean(wrap != 0),
                      zx_number(size),
                      zx_utf8(r, name),
                      zx_number(borders[0]),
                      zx_number(borders[1]),
                      zx_number(borders[2]),
                      zx_number(borders[3]),
                      zx_number(widths[0]),
                      zx_number(widths[1]),
                      zx_number(widths[2]),
                      zx_number(widths[3]),
                      zx_number(gnm_style_get_indent(base)),
                      zx_number(gnm_style_get_align_v(base)),
                      zx_number(gnm_style_get_font_script(base))};
  return zx_object(r, keys, values, G_N_ELEMENTS(keys));
}

static ZxValue method_style_range(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                  size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "styleRange");
  int sheet = (int)zx_check_number(args, count, 1, "styleRange");
  int r0 = (int)zx_check_number(args, count, 2, "styleRange");
  int c0 = (int)zx_check_number(args, count, 3, "styleRange");
  int r1 = (int)zx_check_number(args, count, 4, "styleRange");
  int c1 = (int)zx_check_number(args, count, 5, "styleRange");
  guint32 back = (guint32)zx_check_number(args, count, 6, "styleRange");
  guint32 ink = (guint32)zx_check_number(args, count, 7, "styleRange");
  if (count < 9) {
    zx_error("styleRange needs eight arguments");
  }
  int bold = zx_truth(args[8]);
  return zx_boolean(book_style_range(book, sheet, r0, c0, r1, c1, back, ink, bold));
}

static ZxValue method_format_range(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "formatRange");
  int sheet = (int)zx_check_number(args, count, 1, "formatRange");
  int r0 = (int)zx_check_number(args, count, 2, "formatRange");
  int c0 = (int)zx_check_number(args, count, 3, "formatRange");
  int r1 = (int)zx_check_number(args, count, 4, "formatRange");
  int c1 = (int)zx_check_number(args, count, 5, "formatRange");
  int command = (int)zx_check_number(args, count, 6, "formatRange");
  return zx_boolean(book_format_range(book, sheet, r0, c0, r1, c1, command));
}

static ZxValue method_sheet_tab_color(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                      size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "sheetTabColor");
  int sheet = (int)zx_check_number(args, count, 1, "sheetTabColor");
  guint32 bg = 0, fg = 0;
  int has_bg = 0, has_fg = 0;
  if (!book_sheet_tab_color(book, sheet, &bg, &fg, &has_bg, &has_fg)) {
    return zx_null();
  }
  ZxValue keys[] = {zx_utf8(r, "bgRgba"), zx_utf8(r, "fgRgba"), zx_utf8(r, "hasBg"),
                    zx_utf8(r, "hasFg")};
  ZxValue values[] = {zx_number(bg), zx_number(fg), zx_boolean(has_bg != 0),
                      zx_boolean(has_fg != 0)};
  return zx_object(r, keys, values, 4);
}

#include "sheet_objects.h"

static ZxValue method_chart_count(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                  size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "chartCount");
  int sheet = (int)zx_check_number(args, count, 1, "chartCount");
  return zx_number(book_chart_count(book, sheet));
}

static ZxValue method_chart_bounds(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "chartBounds");
  int sheet = (int)zx_check_number(args, count, 1, "chartBounds");
  int chart = (int)zx_check_number(args, count, 2, "chartBounds");
  double points[4] = {0, 0, 0, 0};
  if (!book_chart_bounds(book, sheet, chart, points)) {
    return zx_null();
  }
  ZxValue keys[] = {zx_utf8(r, "leftPts"), zx_utf8(r, "topPts"), zx_utf8(r, "rightPts"),
                    zx_utf8(r, "bottomPts")};
  ZxValue values[] = {zx_number(points[0]), zx_number(points[1]), zx_number(points[2]),
                      zx_number(points[3])};
  return zx_object(r, keys, values, 4);
}

static ZxValue method_chart_png(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "chartPng");
  int sheet = (int)zx_check_number(args, count, 1, "chartPng");
  int chart = (int)zx_check_number(args, count, 2, "chartPng");
  int width = (int)zx_check_number(args, count, 3, "chartPng");
  int height = (int)zx_check_number(args, count, 4, "chartPng");
  ZxValue result = zx_null();
  if (!book_chart_png(r, book, sheet, chart, width, height, &result)) {
    return zx_null();
  }
  return result;
}

static ZxValue method_snapshot_release(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                       size_t count) {
  (void)r;
  (void)fn;
  snapshot_release(zx_check_userdata(args, count, 0, &snapshot_class, "release"));
  return zx_null();
}

static ZxValue method_clipboard_release(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                        size_t count) {
  (void)r;
  (void)fn;
  clipboard_release(zx_check_userdata(args, count, 0, &clipboard_class, "release"));
  return zx_null();
}

static ZxValue method_copy_range(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                 size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "copyRange");
  int sheet = (int)zx_check_number(args, count, 1, "copyRange");
  int r0 = (int)zx_check_number(args, count, 2, "copyRange");
  int c0 = (int)zx_check_number(args, count, 3, "copyRange");
  int r1 = (int)zx_check_number(args, count, 4, "copyRange");
  int c1 = (int)zx_check_number(args, count, 5, "copyRange");
  GnmClipboard *copy = book_copy_range(book, sheet, r0, c0, r1, c1);
  if (!copy) {
    return zx_null();
  }
  ZxValue methods = zx_object(r, NULL, NULL, 0);
  bind(r, &methods, "rows", method_clipboard_rows);
  bind(r, &methods, "columns", method_clipboard_columns);
  bind(r, &methods, "release", method_clipboard_release);
  return zx_userdata(r, &clipboard_class, copy, methods);
}

static ZxValue method_paste_range(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                  size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "pasteRange");
  int sheet = (int)zx_check_number(args, count, 1, "pasteRange");
  int row = (int)zx_check_number(args, count, 2, "pasteRange");
  int column = (int)zx_check_number(args, count, 3, "pasteRange");
  GnmClipboard *copy =
      zx_check_userdata(args, count, 4, &clipboard_class, "pasteRange");
  return zx_boolean(book_paste_range(book, sheet, row, column, copy));
}

static ZxValue method_snapshot(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                               size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "snapshot");
  GnmSnapshot *snapshot = book_snapshot(book);
  if (!snapshot) {
    return zx_null();
  }
  ZxValue methods = zx_object(r, NULL, NULL, 0);
  bind(r, &methods, "cells", method_snapshot_cells);
  bind(r, &methods, "uri", method_snapshot_uri);
  bind(r, &methods, "release", method_snapshot_release);
  return zx_userdata(r, &snapshot_class, snapshot, methods);
}

static ZxValue method_restore_snapshot(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                       size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "restore");
  GnmSnapshot *snapshot = zx_check_userdata(args, count, 1, &snapshot_class, "restore");
  return zx_boolean(book_restore_snapshot(book, snapshot));
}

static ZxValue method_snapshot_cells(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                     size_t count) {
  (void)r;
  (void)fn;
  GnmSnapshot *snapshot = zx_check_userdata(args, count, 0, &snapshot_class, "cells");
  return zx_number(snapshot->cells);
}

static ZxValue method_snapshot_uri(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                   size_t count) {
  (void)fn;
  GnmSnapshot *snapshot = zx_check_userdata(args, count, 0, &snapshot_class, "uri");
  return zx_utf8(r, snapshot->uri ? snapshot->uri : "");
}

static ZxValue method_clipboard_rows(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                     size_t count) {
  (void)r;
  (void)fn;
  GnmClipboard *copy = zx_check_userdata(args, count, 0, &clipboard_class, "rows");
  return zx_number(copy->rows);
}

static ZxValue method_clipboard_columns(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                                        size_t count) {
  (void)r;
  (void)fn;
  GnmClipboard *copy = zx_check_userdata(args, count, 0, &clipboard_class, "columns");
  return zx_number(copy->columns);
}

static ZxValue method_save(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)r;
  (void)fn;
  GnmBook *book = check_book(args, count, "save");
  char *path = zx_check_string(r, args, count, 1, NULL, "save");
  int private_save = count > 2 && zx_truth(args[2]);
  int ok = book_save(book, path, private_save);
  free(path);
  return zx_boolean(ok);
}

static ZxValue method_csv_text(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                               size_t count) {
  (void)fn;
  GnmBook *book = check_book(args, count, "csvText");
  GsfOutput *output = first_sheet_csv(book);
  if (!output) {
    return zx_null();
  }
  ZxValue text = zx_utf8_bytes(
      r, (const char *)gsf_output_memory_get_bytes(GSF_OUTPUT_MEMORY(output)),
      (size_t)gsf_output_size(output));
  g_object_unref(output);
  return text;
}

static ZxValue native_open(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                           size_t count) {
  (void)fn;
  char *path = zx_check_string(r, args, count, 0, NULL, "open");
  GnmBook *book = book_open(path);
  free(path);
  if (!book) {
    return zx_null();
  }
  return native_open_build(r, book);
}

static ZxValue native_open_build(ZxRuntime *r, GnmBook *book) {
  ZxValue methods = zx_object(r, NULL, NULL, 0);
  bind(r, &methods, "free", method_free);
  bind(r, &methods, "isOds", method_is_ods);
  bind(r, &methods, "revision", method_revision);
  bind(r, &methods, "sheetCount", method_sheet_count);
  bind(r, &methods, "sheetName", method_sheet_name);
  bind(r, &methods, "sheetVisible", method_sheet_visible);
  bind(r, &methods, "setSheetVisible", method_set_sheet_visible);
  bind(r, &methods, "addSheet", method_add_sheet);
  bind(r, &methods, "renameSheet", method_rename_sheet);
  bind(r, &methods, "duplicateSheet", method_duplicate_sheet);
  bind(r, &methods, "moveSheet", method_move_sheet);
  bind(r, &methods, "deleteSheet", method_delete_sheet);
  bind(r, &methods, "setSheetTabColor", method_set_tab_color);
  bind(r, &methods, "rows", method_rows);
  bind(r, &methods, "columns", method_columns);
  bind(r, &methods, "cellCount", method_cell_count);
  bind(r, &methods, "cellText", method_cell_text);
  bind(r, &methods, "cellDisplay", method_cell_display);
  bind(r, &methods, "setCell", method_set_cell);
  bind(r, &methods, "evaluate", method_evaluate);
  bind(r, &methods, "evaluateChanged", method_evaluate_changed);
  bind(r, &methods, "editStructure", method_edit_structure);
  bind(r, &methods, "rowHidden", method_row_hidden);
  bind(r, &methods, "colHidden", method_col_hidden);
  bind(r, &methods, "setRowsHidden", method_set_rows_hidden);
  bind(r, &methods, "colWidth", method_col_width);
  bind(r, &methods, "rowHeight", method_row_height);
  bind(r, &methods, "colDistancePts", method_col_distance);
  bind(r, &methods, "rowDistancePts", method_row_distance);
  bind(r, &methods, "cellMerge", method_cell_merge);
  bind(r, &methods, "cellStyle", method_cell_style);
  bind(r, &methods, "styleRange", method_style_range);
  bind(r, &methods, "formatRange", method_format_range);
  bind(r, &methods, "sheetTabColor", method_sheet_tab_color);
  bind(r, &methods, "getObjects", method_get_objects);
  bind(r, &methods, "setObjects", method_set_objects);
  bind(r, &methods, "chartCount", method_chart_count);
  bind(r, &methods, "chartBounds", method_chart_bounds);
  bind(r, &methods, "chartPng", method_chart_png);
  bind(r, &methods, "copyRange", method_copy_range);
  bind(r, &methods, "pasteRange", method_paste_range);
  bind(r, &methods, "snapshot", method_snapshot);
  bind(r, &methods, "restore", method_restore_snapshot);
  bind(r, &methods, "save", method_save);
  bind(r, &methods, "csvText", method_csv_text);
  return zx_userdata(r, &workbook_class, book, methods);
}

static ZxValue native_create(ZxRuntime *r, ZxValue fn, const ZxValue *args,
                             size_t count) {
  (void)r;
  (void)fn;
  (void)args;
  (void)count;
  if (!ensure_gnumeric()) {
    return zx_null();
  }
  Workbook *workbook = workbook_new();
  if (!workbook) {
    return zx_null();
  }
  WorkbookView *view = workbook_view_new(workbook);
  if (!view) {
    g_object_unref(workbook);
    return zx_null();
  }
  /* workbook_view_new owns the workbook. */
  Sheet *sheet = workbook_sheet_add(workbook, -1, 256, 65536);
  if (!sheet) {
    g_object_unref(view);
    return zx_null();
  }
  GnmBook *book = g_new0(GnmBook, 1);
  book->view = view;
  book->is_ods = 0;
  if (!book_refresh(book)) {
    workbook_finalize(book);
    return zx_null();
  }
  return native_open_build(r, book);
}

void zx_gnumeric_register_dialogs(ZxRuntime *runtime);

void zx_gnumeric_register(ZxRuntime *r, void *host) {
  (void)host;
  zx_gnumeric_register_dialogs(r);
  zx_register_native(r, "gnumeric.open", native_open);
  zx_register_native(r, "gnumeric.create", native_create);
}
