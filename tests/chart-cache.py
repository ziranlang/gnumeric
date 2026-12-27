"""Render two equally sized charts through libspreadsheet and the actual ZX resources."""
from io import BytesIO
from pathlib import Path
import os
import subprocess
import sys
import tempfile
from xml.etree import ElementTree as ET
from zipfile import ZipFile

from openpyxl import Workbook
from openpyxl.chart import BarChart, Reference
from openpyxl.drawing.spreadsheet_drawing import AnchorMarker, TwoCellAnchor


def generate(path):
    book = Workbook()
    sheet = book.active
    sheet.title = 'First'
    for row in [(17, 29), (1, 6), (2, 2), (3, 7), (4, 3)]:
        sheet.append(row)
    for col in (1, 2):
        chart = BarChart()
        chart.add_data(Reference(sheet, min_col=col, min_row=2, max_row=5))
        start = 7 * col
        chart.anchor = TwoCellAnchor(_from=AnchorMarker(col=start, row=2),
                                     to=AnchorMarker(col=start+6, row=12))
        sheet.add_chart(chart)
    raw = BytesIO()
    book.save(raw)
    # libspreadsheet 1.12.57 expects drawing namespaces at the XML root.
    with ZipFile(raw) as src, ZipFile(path, 'w') as dest:
        for part in src.infolist():
            data = src.read(part)
            if part.filename.startswith(('xl/drawings/', 'xl/charts/')) and part.filename.endswith('.xml'):
                data = ET.tostring(ET.fromstring(data))
            dest.writestr(part, data)


os.chdir(Path(__file__).resolve().parent.parent)
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    generate(tmp/'charts.xlsx')
    os.environ['PKG_CONFIG_PATH'] = subprocess.check_output(
        ['sh', '../../tools/native-env', '--print-pkg-config-path'], text=True).strip()
    flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'libspreadsheet-1.12',
                                     'libgsf-1', 'gtk+-3.0', 'librsvg-2.0'], text=True).split()
    sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if '--sanitize' in sys.argv else []
    subprocess.run(['clang', '-O1', *sanitize, '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                    '-I.', '-I../../src', str(Path(__file__).with_suffix('.c')), '../../src/zx/context.c',
                    '../../build/libzx.a', *flags, '-lm', '-o', tmp/'check'], check=True)
    subprocess.run([tmp/'check', tmp/'charts.xlsx'], env=dict(os.environ, HOME=directory), check=True)
