package com.ziran.modules;

import android.content.Context;
import android.util.AtomicFile;
import android.util.Xml;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.text.NumberFormat;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Iterator;
import java.util.Locale;
import java.util.TimeZone;
import java.util.zip.GZIPInputStream;
import java.util.zip.GZIPOutputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.json.JSONArray;
import org.json.JSONObject;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlSerializer;

/** Android XML, archive and locale interfaces for the portable document engine. */
public final class WorkbookFiles {
    private static final String GNM = "http://www.gnumeric.org/v10.dtd";
    private final File root;
    public WorkbookFiles(Context context) {
        root = context.getFilesDir();
    }
    public void close() {
    }
    public String call(String request) {
        try {
            JSONObject q = new JSONObject(request);
            String op = q.getString("op");
            if (op.equals("format"))
                return format(q);
            File file = new File(q.getString("path")).getCanonicalFile();
            if (!file.getPath().startsWith(root.getCanonicalPath() + File.separator))
                return null;
            if (op.equals("export")) {
                write(file, q.getJSONArray("sheets"));
                return "ok";
            }
            if (op.equals("import"))
                return read(file).toString();
        } catch (Exception failure) {
            return null;
        }
        return null;
    }
    private static String format(JSONObject q) throws Exception {
        double n = q.getDouble("value");
        int type = q.getInt("format"),
            digits = Math.min(15, Math.max(0, q.optInt("digits", 2)));
        if (type == 524 || type == 526) {
            SimpleDateFormat f = new SimpleDateFormat(
                type == 524 ? "yyyy-MM-dd" : "yyyy-MM-dd HH:mm:ss", Locale.US);
            f.setTimeZone(TimeZone.getTimeZone("UTC"));
            return f.format(new Date(Math.round((n - 25569) * 86400000.0)));
        }
        NumberFormat f = type == 522 ? NumberFormat.getCurrencyInstance(Locale.US)
            : type == 523            ? NumberFormat.getPercentInstance(Locale.US)
                                     : NumberFormat.getNumberInstance(Locale.US);
        f.setGroupingUsed(type == 522 || type == 525);
        f.setMinimumFractionDigits(digits);
        f.setMaximumFractionDigits(digits);
        return f.format(n);
    }
    private static void write(File file, JSONArray sheets) throws Exception {
        AtomicFile output = new AtomicFile(file);
        FileOutputStream stream = output.startWrite();
        try {
            GZIPOutputStream gzip = new GZIPOutputStream(stream);
            XmlSerializer xml = Xml.newSerializer();
            xml.setOutput(gzip, "UTF-8");
            xml.startDocument("UTF-8", true);
            xml.setPrefix("gnm", GNM);
            xml.startTag(GNM, "Workbook").startTag(GNM, "SheetNameIndex");
            for (int i = 0; i < sheets.length(); i++) {
                xml.startTag(GNM, "SheetName")
                    .text(sheets.getJSONObject(i).getString("name"))
                    .endTag(GNM, "SheetName");
            }
            xml.endTag(GNM, "SheetNameIndex").startTag(GNM, "Sheets");
            for (int i = 0; i < sheets.length(); i++) {
                JSONObject sheet = sheets.getJSONObject(i),
                           cells = sheet.getJSONObject("cells");
                xml.startTag(GNM, "Sheet")
                    .attribute(null, "Visibility",
                        sheet.optBoolean("visible", true)
                            ? "GNM_SHEET_VISIBILITY_VISIBLE"
                            : "GNM_SHEET_VISIBILITY_HIDDEN");
                xml.startTag(GNM, "Name")
                    .text(sheet.getString("name"))
                    .endTag(GNM, "Name");
                xml.startTag(GNM, "Cells");
                for (Iterator<String> keys = cells.keys(); keys.hasNext();) {
                    JSONObject cell = cells.optJSONObject(keys.next());
                    if (cell == null)
                        continue;
                    String text = cell.getString("text");
                    xml.startTag(GNM, "Cell")
                        .attribute(null, "Row", cell.getString("row"))
                        .attribute(null, "Col", cell.getString("column"));
                    if (!text.startsWith("=")) {
                        String type = "60";
                        if (text.startsWith("'")) {
                            text = text.substring(1);
                        } else if ("true".equalsIgnoreCase(text) || "false".equalsIgnoreCase(text)) {
                            type = "20";
                            text = text.toUpperCase(Locale.ROOT);
                        } else try {
                            double n = Double.parseDouble(text);
                            if (!Double.isNaN(n) && !Double.isInfinite(n))
                                type = "40";
                        } catch (NumberFormatException ignored) {
                        }
                        xml.attribute(null, "ValueType", type);
                    }
                    xml.text(text).endTag(GNM, "Cell");
                }
                xml.endTag(GNM, "Cells").endTag(GNM, "Sheet");
            }
            xml.endTag(GNM, "Sheets").endTag(GNM, "Workbook");
            xml.endDocument();
            gzip.finish();
            output.finishWrite(stream);
        } catch (Exception failure) {
            output.failWrite(stream);
            throw failure;
        }
    }
    private static JSONArray read(File file) throws Exception {
        if (file.getName().endsWith(".ods")) {
            try (ZipFile zip = new ZipFile(file)) {
                ZipEntry entry = zip.getEntry("content.xml");
                if (entry == null || entry.getSize() > 16777216)
                    throw new IOException();
                try (InputStream stream = zip.getInputStream(entry)) {
                    return parse(stream, true);
                }
            }
        }
        try (BufferedInputStream raw =
                 new BufferedInputStream(new FileInputStream(file))) {
            raw.mark(2);
            boolean zipped = raw.read() == 31 && raw.read() == 139;
            raw.reset();
            try (InputStream stream = zipped ? new GZIPInputStream(raw) : raw) {
                return parse(stream, false);
            }
        }
    }
    private static String attribute(XmlPullParser xml, String name) {
        for (int i = 0; i < xml.getAttributeCount(); i++)
            if (name.equals(xml.getAttributeName(i)))
                return xml.getAttributeValue(i);
        return null;
    }
    private static boolean literalNeedsQuote(String text) {
        if (text.startsWith("=") || text.startsWith("'") || "true".equalsIgnoreCase(text)
            || "false".equalsIgnoreCase(text))
            return true;
        try {
            return Double.isFinite(Double.parseDouble(text));
        } catch (NumberFormatException ignored) {
            return false;
        }
    }
    private static int repeat(XmlPullParser xml, String name) throws IOException {
        String raw = attribute(xml, name);
        int count = raw == null ? 1 : Integer.parseInt(raw);
        if (count <= 0 || count > 16777216)
            throw new IOException();
        return count;
    }
    private static JSONArray parse(InputStream stream, boolean ods) throws Exception {
        XmlPullParser xml = Xml.newPullParser();
        xml.setFeature(XmlPullParser.FEATURE_PROCESS_NAMESPACES, true);
        xml.setInput(new FilterInputStream(stream) {
            private int left = 16777216;
            public int read() throws IOException {
                if (--left < 0)
                    throw new IOException();
                return super.read();
            }
            public int read(byte[] data, int offset, int size) throws IOException {
                int count = super.read(data, offset, size);
                if (count > 0 && (left -= count) < 0)
                    throw new IOException();
                return count;
            }
        }, null);
        JSONArray sheets = new JSONArray();
        JSONObject sheet = null, cells = null, expressions = null;
        int sheetDepth = 0;
        int row = 0, col = 0, rows = 1, columns = 1, count = 0;
        String sheetTag = ods ? "table" : "Sheet";
        StringBuilder paragraph = null;
        String value = null;
        for (int event = xml.next(); event != XmlPullParser.END_DOCUMENT;
            event = xml.next()) {
            String tag = xml.getName();
            if (event == XmlPullParser.START_TAG && sheetTag.equals(tag)) {
                if (sheets.length() >= 64 || sheet != null)
                    throw new IOException();
                cells = new JSONObject();
                expressions = new JSONObject();
                sheetDepth = xml.getDepth();
                String name = ods ? attribute(xml, "name") : null;
                sheet = new JSONObject()
                            .put("name",
                                name == null ? "Sheet" + (sheets.length() + 1) : name)
                            .put("cells", cells)
                            .put("hidden", new JSONObject())
                            .put("visible",
                                !"GNM_SHEET_VISIBILITY_HIDDEN".equals(
                                    attribute(xml, "Visibility")));
                sheets.put(sheet);
                row = 0;
            } else if (sheet == null)
                continue;
            else if (event == XmlPullParser.END_TAG && sheetTag.equals(tag))
                sheet = null;
            else if (!ods && event == XmlPullParser.START_TAG && xml.getDepth() == sheetDepth + 1
                && "Name".equals(tag))
                sheet.put("name", xml.nextText());
            else if (!ods && event == XmlPullParser.START_TAG && "Cell".equals(tag)) {
                row = Integer.parseInt(attribute(xml, "Row"));
                col = Integer.parseInt(attribute(xml, "Col"));
                if (++count > 100000)
                    throw new IOException();
                String id = attribute(xml, "ExprID");
                String type = attribute(xml, "ValueType");
                String text = xml.nextText();
                if ("60".equals(type) && literalNeedsQuote(text))
                    text = "'" + text;
                put(cells, row, col, text);
                if (id != null && !id.isEmpty()) {
                    JSONObject cell = cells.getJSONObject(Long.toString((long) row * 16384 + col));
                    if (!text.isEmpty()) {
                        expressions.put(id, cell);
                    } else {
                        JSONObject origin = expressions.getJSONObject(id);
                        cell.put("shared", new JSONObject().put("text", origin.getString("text"))
                            .put("rows", row - origin.getInt("row"))
                            .put("columns", col - origin.getInt("column")));
                    }
                }
            } else if (ods && event == XmlPullParser.START_TAG
                && "table-row".equals(tag)) {
                col = 0;
                rows = repeat(xml, "number-rows-repeated");
            } else if (ods && event == XmlPullParser.END_TAG && "table-row".equals(tag))
                row += rows;
            else if (ods && event == XmlPullParser.START_TAG
                && "covered-table-cell".equals(tag))
                col += repeat(xml, "number-columns-repeated");
            else if (ods && event == XmlPullParser.START_TAG
                && "table-cell".equals(tag)) {
                columns = repeat(xml, "number-columns-repeated");
                value = attribute(xml, "formula");
                if (value != null)
                    value = value.replaceFirst("^[^=]*=", "=")
                                .replace("[.", "")
                                .replace("]:.[", ":")
                                .replace(":.", ":")
                                .replace("]", "")
                                .replace(';', ',');
                else
                    value = attribute(xml, "value");
                paragraph = new StringBuilder();
            } else if (ods && paragraph != null && event == XmlPullParser.TEXT)
                paragraph.append(xml.getText());
            else if (ods && event == XmlPullParser.END_TAG
                && "table-cell".equals(tag)) {
                if (value == null)
                    value = paragraph.toString();
                if (!value.isEmpty()) {
                    if ((long) rows * columns > 100000 - count)
                        throw new IOException();
                    for (int i = 0; i < rows; i++)
                        for (int j = 0; j < columns; j++)
                            put(cells, row + i, col + j, value);
                    count += rows * columns;
                }
                col += columns;
                paragraph = null;
            }
        }
        if (sheets.length() == 0)
            throw new IOException();
        return sheets;
    }
    private static void put(JSONObject cells, int row, int column, String text)
        throws Exception {
        if (row < 0 || row >= 16777216 || column < 0 || column >= 16384)
            throw new IOException();
        cells.put(Long.toString((long) row * 16384 + column),
            new JSONObject().put("row", row).put("column", column).put("text", text));
    }
}
