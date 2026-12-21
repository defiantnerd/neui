package org.neui.test.peer;

import android.database.Cursor;
import android.database.MatrixCursor;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract.Document;
import android.provider.DocumentsContract.Root;
import android.provider.DocumentsProvider;
import android.util.Log;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;

/**
 * A document provider for the Android Stage 7 harness (AppHarness.java), in an
 * app of its own (org.neui.tests.peer) - the system document picker lists its
 * root "neui test docs", and the client's file dialogs open and save there.
 * One flat directory, document id = file name. Seeded with two documents whose
 * bytes the harness knows: "Grüße 1.bin" (pattern seed 3, 70001 bytes) and
 * "notes.txt". The broadcast receiver {@link Reset} (the shell cannot reach
 * a provider guarded by MANAGE_DOCUMENTS) puts it back to that state:
 * `am broadcast -n 'org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset'` (quoted for the
 * device's shell).
 */
public final class PeerDocs extends DocumentsProvider {
  static final String TAG = "neui-peer";
  public static final String AUTHORITY = "org.neui.tests.peer.docs";
  static final String ROOT_DOC = "root";
  public static final String SEED_BIN = "Grüße 1.bin";
  static final String SEED_TXT = "notes.txt";
  /** Dragged into the client by PeerDragActivity and never offered to a picker step: no grant but the drop's. */
  public static final String SEED_DROP = "drop only.bin";
  /** Mode "wt" refused (a FileNotFoundException), as some providers do: set by the Reset broadcast's "refuse_wt". */
  static volatile boolean refuseWt;
  /** Every open for writing refused (FileNotFoundException): the Reset broadcast's "refuse_write". */
  static volatile boolean refuseWrite;

  private static final String[] ROOT_COLS = { Root.COLUMN_ROOT_ID, Root.COLUMN_FLAGS, Root.COLUMN_TITLE,
                                              Root.COLUMN_DOCUMENT_ID, Root.COLUMN_ICON, Root.COLUMN_MIME_TYPES };
  private static final String[] DOC_COLS = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME,
                                             Document.COLUMN_MIME_TYPE, Document.COLUMN_FLAGS,
                                             Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED };

  /** The harness's byte pattern (app_client.cpp has the same). */
  public static byte[] pattern(int seed, int len) {
    byte[] b = new byte[len];
    for (int i = 0; i < len; ++i) b[i] = (byte) (((i * 131) + ((i >>> 8) * 7) + seed) ^ (i >>> 3));
    return b;
  }

  /** Puts the documents back to their seeded state (its own process). */
  public static final class Reset extends android.content.BroadcastReceiver {
    @Override public void onReceive(android.content.Context c, android.content.Intent i) {
      refuseWt = i.getBooleanExtra("refuse_wt", false);
      refuseWrite = i.getBooleanExtra("refuse_write", false);
      Log.i(TAG, "refuse wt " + refuseWt + ", refuse write " + refuseWrite);
      if (i.getBooleanExtra("flags_only", false)) { setResultCode(1); return; }
      seed(c, true);
      c.getContentResolver().notifyChange(
          android.provider.DocumentsContract.buildChildDocumentsUri(AUTHORITY, ROOT_DOC), null);
      Log.i(TAG, "reset");
      setResultCode(1);
    }
  }

  private static File dir(android.content.Context c) {
    File d = new File(c.getFilesDir(), "docs");
    if (!d.isDirectory()) d.mkdirs();
    return d;
  }

  private File dir() { return dir(getContext()); }

  private void seed(boolean force) { seed(getContext(), force); }

  static void seed(android.content.Context c, boolean force) {
    File d = dir(c);
    if (force) {
      File[] all = d.listFiles();
      if (all != null) for (File f : all) f.delete();
    }
    write(new File(d, SEED_BIN), pattern(3, 70001));
    write(new File(d, SEED_TXT), "hello neui\n".getBytes(java.nio.charset.StandardCharsets.UTF_8));
    write(new File(d, SEED_DROP), pattern(5, 4097));
  }

  private static void write(File f, byte[] b) {
    try (FileOutputStream o = new FileOutputStream(f)) {
      o.write(b);
    } catch (IOException e) {
      Log.w(TAG, "seed " + f + ": " + e);
    }
  }

  @Override public boolean onCreate() {
    if (!new File(dir(), SEED_DROP).exists()) seed(false);
    return true;
  }

  @Override public Cursor queryRoots(String[] projection) {
    MatrixCursor c = new MatrixCursor(projection != null ? projection : ROOT_COLS);
    MatrixCursor.RowBuilder r = c.newRow();
    r.add(Root.COLUMN_ROOT_ID, "neui");
    r.add(Root.COLUMN_FLAGS, Root.FLAG_SUPPORTS_CREATE | Root.FLAG_LOCAL_ONLY | Root.FLAG_SUPPORTS_IS_CHILD);
    r.add(Root.COLUMN_TITLE, "neui test docs");
    r.add(Root.COLUMN_DOCUMENT_ID, ROOT_DOC);
    r.add(Root.COLUMN_ICON, android.R.drawable.ic_menu_save);
    r.add(Root.COLUMN_MIME_TYPES, "*/*");
    return c;
  }

  private static String mimeOf(String name) {
    if (name.endsWith(".txt")) return "text/plain";
    return "application/octet-stream";
  }

  private void row(MatrixCursor c, String id) {
    MatrixCursor.RowBuilder r = c.newRow();
    if (ROOT_DOC.equals(id)) {
      r.add(Document.COLUMN_DOCUMENT_ID, ROOT_DOC);
      r.add(Document.COLUMN_DISPLAY_NAME, "neui test docs");
      r.add(Document.COLUMN_MIME_TYPE, Document.MIME_TYPE_DIR);
      r.add(Document.COLUMN_FLAGS, Document.FLAG_DIR_SUPPORTS_CREATE);
      r.add(Document.COLUMN_SIZE, null);
      r.add(Document.COLUMN_LAST_MODIFIED, null);
      return;
    }
    File f = new File(dir(), id);
    r.add(Document.COLUMN_DOCUMENT_ID, id);
    r.add(Document.COLUMN_DISPLAY_NAME, id);
    r.add(Document.COLUMN_MIME_TYPE, mimeOf(id));
    r.add(Document.COLUMN_FLAGS, Document.FLAG_SUPPORTS_WRITE | Document.FLAG_SUPPORTS_DELETE);
    r.add(Document.COLUMN_SIZE, f.length());
    r.add(Document.COLUMN_LAST_MODIFIED, f.lastModified());
  }

  @Override public Cursor queryDocument(String documentId, String[] projection) throws FileNotFoundException {
    if (!ROOT_DOC.equals(documentId) && !new File(dir(), documentId).exists())
      throw new FileNotFoundException(documentId);
    MatrixCursor c = new MatrixCursor(projection != null ? projection : DOC_COLS);
    row(c, documentId);
    return c;
  }

  @Override public Cursor queryChildDocuments(String parentId, String[] projection, String sortOrder) {
    MatrixCursor c = new MatrixCursor(projection != null ? projection : DOC_COLS);
    File[] all = dir().listFiles();
    if (all != null) for (File f : all) row(c, f.getName());
    c.setNotificationUri(getContext().getContentResolver(),
        android.provider.DocumentsContract.buildChildDocumentsUri(AUTHORITY, ROOT_DOC));
    return c;
  }

  @Override public ParcelFileDescriptor openDocument(String documentId, String mode, CancellationSignal signal)
      throws FileNotFoundException {
    File f = new File(dir(), documentId);
    Log.i(TAG, "open " + documentId + " " + mode);
    if (refuseWt && "wt".equals(mode)) throw new FileNotFoundException("mode wt refused (test switch)");
    if (refuseWrite && mode.indexOf('w') >= 0) throw new FileNotFoundException("writing refused (test switch)");
    return ParcelFileDescriptor.open(f, ParcelFileDescriptor.parseMode(mode));
  }

  @Override public String createDocument(String parentId, String mimeType, String displayName)
      throws FileNotFoundException {
    String name = displayName;
    File f = new File(dir(), name);
    for (int k = 1; f.exists(); ++k) {   // DocumentsUI's convention for a taken name
      int dot = displayName.lastIndexOf('.');
      name = dot > 0 ? displayName.substring(0, dot) + " (" + k + ")" + displayName.substring(dot)
                     : displayName + " (" + k + ")";
      f = new File(dir(), name);
    }
    try {
      if (!f.createNewFile()) throw new FileNotFoundException(name);
    } catch (IOException e) {
      throw new FileNotFoundException(e.toString());
    }
    Log.i(TAG, "created " + name + " " + mimeType);
    getContext().getContentResolver().notifyChange(
        android.provider.DocumentsContract.buildChildDocumentsUri(AUTHORITY, ROOT_DOC), null);
    return name;
  }

  // The picker opens at EXTRA_INITIAL_URI only when it can build the path to it.
  @Override public boolean isChildDocument(String parentId, String documentId) {
    return ROOT_DOC.equals(parentId) && !ROOT_DOC.equals(documentId);
  }

  @Override public android.provider.DocumentsContract.Path findDocumentPath(String parentId, String childId) {
    java.util.ArrayList<String> p = new java.util.ArrayList<>();
    p.add(ROOT_DOC);
    if (!ROOT_DOC.equals(childId)) p.add(childId);
    return new android.provider.DocumentsContract.Path(parentId == null ? "neui" : null, p);
  }

  @Override public void deleteDocument(String documentId) throws FileNotFoundException {
    if (!new File(dir(), documentId).delete()) throw new FileNotFoundException(documentId);
  }
}
