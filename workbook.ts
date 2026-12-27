// Typed Workbook document surface backed by the Gnumeric library.

// The built-in engine implements the same interface for new workbooks and
// CSV, so the editor only swaps implementations. Positions are zero based;
// rows(sheet)/columns(sheet) report the used extent (at least 1). Colors
// pack as 0xRRGGBBAA, matching the editor.

const openBinding = native("gnumeric.open") as (path: string) => unknown;
const createBinding = native("gnumeric.create") as () => unknown;

export interface MergeRange {
  startRow: number;
  startCol: number;
  endRow: number;
  endCol: number;
}

export interface CellStyle {
  bgRgba: number;
  fgRgba: number;
  hasBg: boolean;
  hasFg: boolean;
  bold: boolean;
  italic: boolean;
  underline: boolean;
  alignH: number;
  alignV?: number;
  indent?: number;
  script?: number;
  wrap: boolean;
  fontSize: number;
  fontName: string;
  borderTopRgba: number;
  borderBottomRgba: number;
  borderLeftRgba: number;
  borderRightRgba: number;
  borderTopWidth: number;
  borderBottomWidth: number;
  borderLeftWidth: number;
  borderRightWidth: number;
}

export interface TabColor {
  bgRgba: number;
  fgRgba: number;
  hasBg: boolean;
  hasFg: boolean;
}

export interface ChartBounds {
  leftPts: number;
  topPts: number;
  rightPts: number;
  bottomPts: number;
}

export interface Clipboard {
  release?: () => void;
  rows: () => number;
  columns: () => number;
}

export interface Snapshot {
  release?: () => void;
  cells: () => number;
  uri: () => string;
}

export interface Workbook {
  free: () => void;
  isOds: () => boolean;
  revision: () => number;
  sheetCount: () => number;
  sheetName: (index: number) => string;
  sheetVisible: (index: number) => boolean;
  setSheetVisible: (index: number, visible: boolean) => boolean;
  addSheet: (name: string) => boolean;
  renameSheet: (index: number, name: string) => boolean;
  /** Insert a visible, independent copy immediately after the source. */
  duplicateSheet: (index: number, name: string) => boolean;
  /** Destination is the final zero-based workbook index. */
  moveSheet: (index: number, destination: number) => boolean;
  deleteSheet: (index: number) => boolean;
  /** Set the tab background, or pass zero for automatic colors. */
  setSheetTabColor: (index: number, rgba: number) => boolean;
  rows: (sheet: number) => number;
  columns: (sheet: number) => number;
  cellCount: () => number;
  /** Editing text: full-precision values, percent as value*100 with %, */
  /** dates with their time when present, formulas verbatim. */
  cellText: (sheet: number, row: number, column: number) => string;
  /** Grid text with the General-number grid rule; display only. */
  cellDisplay: (sheet: number, row: number, column: number) => string;
  setCell: (sheet: number, row: number, column: number, text: string) => boolean;
  evaluate: () => void;
  evaluateChanged: (sheet: number) => void;
  editStructure: (
    sheet: number,
    at: number,
    count: number,
    rows: boolean,
    insert: boolean
  ) => boolean;
  rowHidden: (sheet: number, row: number) => boolean;
  colHidden: (sheet: number, column: number) => boolean;
  setRowsHidden: (
    sheet: number,
    first: number,
    last: number,
    hidden: boolean
  ) => boolean;
  /** Zero means the document uses the default width. */
  colWidth: (sheet: number, column: number) => number;
  rowHeight: (sheet: number, row: number) => number;
  colDistancePts: (sheet: number, from: number, to: number) => number;
  rowDistancePts: (sheet: number, from: number, to: number) => number;
  cellMerge: (sheet: number, row: number, column: number) => MergeRange | null;
  cellStyle: (sheet: number, row: number, column: number) => CellStyle | null;
  styleRange: (
    sheet: number,
    r0: number,
    c0: number,
    r1: number,
    c1: number,
    backRgba: number,
    inkRgba: number,
    bold: boolean
  ) => boolean;
  formatRange: (
    sheet: number,
    r0: number,
    c0: number,
    r1: number,
    c1: number,
    command: number
  ) => boolean;
  sheetTabColor: (sheet: number) => TabColor | null;
  chartCount: (sheet: number) => number;
  chartBounds: (sheet: number, chart: number) => ChartBounds | null;
  /** A cached PNG image resource for the chart at the given pixel size. */
  chartPng: (
    sheet: number,
    chart: number,
    width: number,
    height: number
  ) => ImageHandleLike | null;
  copyRange: (
    sheet: number,
    r0: number,
    c0: number,
    r1: number,
    c1: number
  ) => Clipboard | null;
  pasteRange: (
    sheet: number,
    row: number,
    column: number,
    clipboard: Clipboard
  ) => boolean;
  snapshot: () => Snapshot | null;
  restore: (snapshot: Snapshot) => boolean;
  /** Chooses format by extension. A private save replaces the file with mode 0600. */
  save: (path: string, privateSave?: boolean) => boolean;
  /** The first sheet as CSV text; null when it cannot be written. */
  csvText: () => string | null;
}

export interface ImageHandleLike {
  readonly __ziranResource: number;
  readonly mime: string;
}

interface Handle {
  [method: string]: unknown;
}

/** Opens .gnumeric, .ods, .xlsx, .csv and zip documents; null when unreadable. */
export function openWorkbook(path: string): Workbook | null {
  const handle = openBinding(path) as Handle | null;
  return handle ? (handle as unknown as Workbook) : null;
}

/** Creates an empty workbook with one sheet. */
export function createWorkbook(): Workbook | null {
  const handle = createBinding() as Handle | null;
  return handle ? (handle as unknown as Workbook) : null;
}
