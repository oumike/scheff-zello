"""Host checks for how RELEASE_NOTES.md is cleaned for the device's screen."""

import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]

PROGRAM = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "release_notes.h"

int main(int argc, char **argv)
{
    char in[4096];
    size_t len = fread(in, 1, sizeof(in), stdin);
    char *out = malloc(len + 1);
    size_t n = release_notes_clean(in, len, out);
    if (n != strlen(out) || n > len) return 2;
    fputs(out, stdout);
    return 0;
}
"""


class ReleaseNotesCleanTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        source = pathlib.Path(cls.tmp, "case.c")
        source.write_text(PROGRAM)
        cls.exe = pathlib.Path(cls.tmp, "case")
        subprocess.run(
            [shutil.which("cc") or "cc", "-std=c11", "-Wall", "-Werror", "-DRELEASE_NOTES_HOST_TEST",
             "-I", str(ROOT / "main"), str(source), str(ROOT / "main/release_notes.c"), "-o", str(cls.exe)],
            check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    def clean(self, text):
        return subprocess.run([str(self.exe)], input=text.encode(), capture_output=True, check=True).stdout.decode()

    def test_headings_lose_their_markers(self):
        self.assertEqual(self.clean("### Fixed\n- One\n  ## Two\n"), "Fixed\n- One\nTwo")

    def test_punctuation_folds_to_ascii_and_the_rest_is_dropped(self):
        self.assertEqual(self.clean("- A \u2014 \u201cquote\u201d\u2026 \u2192 x\u00a0y \u00e9\U0001F600!"),
                         "- A - \"quote\"... -> x y !")

    def test_blank_lines_collapse_and_ends_are_trimmed(self):
        self.assertEqual(self.clean("\n\r\n### New\r\n- a  \r\n\r\n\r\n\r\n### Fixed\n- b\n\n\n"),
                         "New\n- a\n\nFixed\n- b")

    def test_empty_file(self):
        self.assertEqual(self.clean(""), "")


if __name__ == "__main__":
    unittest.main()
