"""Check assembly output with a decoder independent of the C encoder."""

from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


def decode(table, data, lengths):
    """Walk the emitted tree MSB first for a known number of output bytes."""
    nodes = {}
    for line in table.splitlines():
        if ".db " not in line:
            continue
        label, fields = line.split(".db ")
        left, right = fields.split(", ")
        if left == "$00":
            node = int(right[1:], 16)
        else:
            node = (left.split("-")[0], right.split("-")[0])
        nodes[label.rstrip(": ")] = node

    chunks = re.split(r"^.*?String\d+:.*\n", data, flags=re.M)[1:]
    if len(chunks) != len(lengths):
        raise AssertionError("Unexpected number of string labels")
    result = []
    for chunk, length in zip(chunks, lengths):
        packed = bytes(int(x, 16) for x in re.findall(r"\$([0-9A-F]{2})", chunk))
        pos = 0
        decoded = bytearray()
        for _ in range(length):
            node = nodes[""]
            while isinstance(node, tuple):
                bit = (packed[pos // 8] >> (7 - pos % 8)) & 1
                node = nodes[node[bit]]
                pos += 1
            decoded.append(node)
        if len(packed) != (pos + 7) // 8:
            raise AssertionError("Unexpected encoded length")
        result.append(bytes(decoded))
    return result


class HuffpuffTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cwd = Path(tmp.name)
        self.table = self.cwd / "huffpuff.tab.asm"
        self.data = self.cwd / "huffpuff.dat.asm"
        self.map = self.cwd / "map.tbl"

    def cli(self, *args, text=b"ab\n", success=True):
        result = subprocess.run([ROOT / "huffpuff", *args], cwd=self.cwd,
                                input=text, capture_output=True, timeout=5)
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, b"")
        else:
            self.assertGreater(result.returncode, 0, result.stderr)
            self.assertTrue(result.stderr)
        return result.stdout

    def check_strings(self, expected):
        actual = decode(self.table.read_text(), self.data.read_text(encoding="latin1"),
                        [len(s) for s in expected])
        self.assertEqual(actual, expected)

    def test_byte_order(self):
        self.cli("--append-byte=0", text=b"abc\nabc")
        self.assertEqual(self.data.read_text().count(".db $39\n"), 2)
        self.check_strings([b"abc\0", b"abc\0"])

    def test_comments_continuations_and_case(self):
        self.cli("--ignore-case", text=b"# skip\n\n\\#HELLO\nTwo \\\nLines\nLast")
        self.check_strings([b"#hello", b"two lines", b"last"])

    def test_crlf(self):
        self.cli(text=b"one\r\ntw\\\r\no\r\n")
        self.check_strings([b"one", b"two"])

    def test_empty_and_comment_only(self):
        for data in (b"", b"\n# comment\n"):
            self.assertIn(b"compressed size:", self.cli("--verbose", text=data))
            self.assertNotIn(".db", self.table.read_text())
            self.assertNotIn("String0", self.data.read_text())

    def test_one_symbol(self):
        self.cli(text=b"aaaaa\na")
        self.check_strings([b"aaaaa", b"a"])

    def test_long_string_and_prefix(self):
        prefix = "Long" * 100
        text = b"abcdef" * 2048
        self.cli("--string-label-prefix=" + prefix, "--append-byte=255", text=text)
        self.assertIn(prefix + "String0:", self.data.read_text())
        self.check_strings([text + b"\xff"])

    def test_string_table_label_enables_pointers(self):
        self.cli("--string-table-label=Messages", text=b"one\ntwo")
        self.assertIn("Messages:\n.dw String0\n.dw String1\n", self.data.read_text())

    def test_custom_labels_and_outputs(self):
        self.cli("--generate-string-table", "--string-label-prefix=msg_",
                 "--table-label=Tree", "--node-label-prefix=tree_",
                 "--table-output=tree.s", "--data-output=text.s")
        self.assertIn("Tree:\n.db tree_node_", (self.cwd / "tree.s").read_text())
        self.assertIn(".dw msg_String0\nmsg_String0:", (self.cwd / "text.s").read_text())
        self.assertFalse(self.table.exists())
        self.assertFalse(self.data.exists())

    def test_example_files(self):
        self.cli("--character-map=" + str(ROOT / "example.tbl"), ROOT / "example.txt")
        self.assertIn('String0: ; "Hello, my darling!"', self.data.read_text())
        self.assertIn('String2: ; "Just another string, nothing special."', self.data.read_text())

    def test_character_ranges_escapes_and_radices(self):
        self.map.write_bytes(b"# map\na-c=$80\n\\#=%101\n =42\n")
        self.cli("--character-map=map.tbl", text=b"abc #")
        self.check_strings([bytes([128, 129, 130, 42, 5])])

    def test_map_ending_at_byte_255(self):
        self.map.write_bytes(b"\xfe-\xff=1\n")
        self.cli("--character-map=map.tbl", text=b"\xff\xfe")
        self.check_strings([b"\x02\x01"])

    def test_invalid_character_map(self):
        for rule in ("z-a=1", "a-b=255", "a=300", "a=-1", "a=3x", "x", "x=", "x=$"):
            with self.subTest(rule=rule):
                self.map.write_text(rule + "\n")
                self.cli("--character-map=map.tbl", success=False)

    def test_invalid_arguments(self):
        for value in ("", "x", "3xyz", "-1", "256", "4294967296"):
            self.cli("--append-byte=" + value, success=False)
        self.cli("--unknown", success=False)
        self.cli(text=b"ab\0cd", success=False)

    def test_file_errors(self):
        self.cli("missing", success=False)
        self.cli(".", success=False)
        self.cli("--table-output=missing/table", success=False)
        self.cli("--data-output=missing/data", success=False)
        self.cli("--data-output=huffpuff.tab.asm", success=False)
        self.map.write_bytes(b"a=1\n")
        self.cli("--character-map=map.tbl", "--data-output=./map.tbl", success=False)
        self.assertEqual(self.map.read_bytes(), b"a=1\n")

    @unittest.skipUnless(Path("/dev/full").exists(), "requires /dev/full")
    def test_write_errors(self):
        for opt in ("--data-output", "--table-output"):
            self.cli(opt + "=/dev/full", success=False)


if __name__ == "__main__":
    unittest.main()
