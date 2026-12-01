#!/usr/bin/env python3
"""Verify folder upload path helpers in FilesPage.html."""
import os
import re
import subprocess
import sys
import tempfile


def extract_helpers_js(html_path: str) -> str:
    text = open(html_path, "r", encoding="utf-8").read()
    m = re.search(
        r"// --- FOLDER_UPLOAD_START ---(.*?)// --- FOLDER_UPLOAD_END ---",
        text,
        re.DOTALL,
    )
    if not m:
        raise AssertionError("FOLDER_UPLOAD_START/END markers missing from FilesPage.html")
    return m.group(1)


def main() -> int:
    node_bin, html_path = sys.argv[1:3]
    helpers_js = extract_helpers_js(html_path)

    with tempfile.TemporaryDirectory() as tmp:
        driver = os.path.join(tmp, "run.js")
        with open(driver, "w", encoding="utf-8") as f:
            f.write(helpers_js + "\n")
            f.write(
                """
function assert(cond, msg) {
  if (!cond) throw new Error('Assertion failed: ' + msg);
}

// Path joining
assert(joinWebPath('/', '') === '/', 'root empty');
assert(joinWebPath('/', 'Series/Vol 1') === '/Series/Vol 1', 'root nested');
assert(joinWebPath('/Books', 'Series/Vol 1') === '/Books/Series/Vol 1', 'sub nested');
assert(joinWebPath('/Books/', '/Series/Vol 1/') === '/Books/Series/Vol 1', 'trimmed slashes');

// Nested folder upload skips macOS/dotfiles and preserves hierarchy
const nested = prepareUploadEntries([
  { file: { name: '.DS_Store' }, relativePath: 'MySeries/.DS_Store' },
  { file: { name: '._b1.epub' }, relativePath: 'MySeries/Vol1/._b1.epub' },
  { file: { name: 'config' }, relativePath: 'MySeries/.git/config' },
  { file: { name: 'b1.epub' }, relativePath: 'MySeries/Vol1/b1.epub' },
  { file: { name: 'b2.epub' }, relativePath: 'MySeries/Vol1/Sub/b2.epub' },
], '/Books');
assert(nested.ok, 'nested ok: ' + nested.error);
assert(nested.skippedHidden === 3, 'skippedHidden=' + nested.skippedHidden);
assert(nested.entries.length === 2, 'entries=' + nested.entries.length);
assert(nested.folders === 2, 'folders=' + nested.folders);
assert(nested.entries[0].relDir === 'MySeries/Vol1', 'entry 0 dir');
assert(nested.entries[1].relDir === 'MySeries/Vol1/Sub', 'entry 1 dir');

// Refuses traversal, backslashes, protected folders, and .part files up front
assert(!prepareUploadEntries([{ file: { name: 'a.epub' }, relativePath: 'MySeries/../a.epub' }], '/').ok, 'reject ..');
assert(!prepareUploadEntries([{ file: { name: 'a.epub' }, relativePath: 'MySeries\\\\a.epub' }], '/').ok, 'reject backslash');
assert(!prepareUploadEntries([{ file: { name: 'a.epub' }, relativePath: 'System Volume Information/a.epub' }], '/').ok, 'reject sys dir');
assert(!prepareUploadEntries([{ file: { name: 'a.epub.part' }, relativePath: 'MySeries/a.epub.part' }], '/').ok, 'reject .part');
assert(!prepareUploadEntries([{ file: { name: 'a.epub.part' }, relativePath: '' }], '/').ok, 'reject plain .part');

// Plain file selection
const plain = prepareUploadEntries([{ file: { name: 'book.epub' }, relativePath: '' }], '/Books');
assert(plain.ok && plain.entries.length === 1 && plain.entries[0].relDir === '', 'plain file ok');
"""
            )
        res = subprocess.run([node_bin, driver], capture_output=True, text=True)
        if res.returncode != 0:
            sys.stderr.write(res.stdout + res.stderr)
            return res.returncode

    print("FolderUploadHelpers: nested folder paths, dotfile skipping, and safety guards verified.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
