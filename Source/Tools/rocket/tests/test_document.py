from __future__ import annotations

import json
import unittest
from pathlib import Path

from rocket.diagnostics import CompilationError
from rocket.document import parse

PATH = Path("sample.json")

SAMPLE = """{
    "name": "box",
    "count": 3,
    "ratio": -1.5e2,
    "flags": [true, false, null],
    "nested": {"inner": [1, {"deep": "x\\u00e9\\n"}], "empty": {}, "list": []}
}
"""


class DocumentTest(unittest.TestCase):
    def test_positions(self) -> None:
        document = parse(SAMPLE, PATH)
        lines = SAMPLE.splitlines()

        self.assertEqual((document.root.line, document.root.column), (1, 1))

        name = document.root["name"]
        self.assertEqual((name.line, name.column), (2, lines[1].index('"box"') + 1))

        count = document.root["count"]
        self.assertEqual((count.line, count.column), (3, lines[2].index("3") + 1))

        deep = document.root["nested"]["inner"][1]["deep"]
        self.assertEqual((deep.line, deep.column), (6, lines[5].index('"x') + 1))

        location = document.location(deep)
        self.assertEqual((location.file, location.line, location.column), (PATH, deep.line, deep.column))

    def test_access(self) -> None:
        root = parse(SAMPLE, PATH).root

        self.assertIn("name", root)
        self.assertNotIn("missing", root)
        self.assertIsNone(root.get("missing"))
        self.assertEqual([key for key, _ in root.items()], ["name", "count", "ratio", "flags", "nested"])
        self.assertEqual(root["flags"][0].value, True)

    def test_plain_equals_json(self) -> None:
        samples = [SAMPLE, "[]", "{}", "1", "-0", "1E2", "0.5", '"text"', "null", "true", " [1 , 2 ,\n3] ", '{"a": {"a": 1, "a": 2}}']

        for text in samples:
            with self.subTest(text=text):
                self.assertEqual(parse(text, PATH).root.plain(), json.loads(text))

    def test_syntax_error_position(self) -> None:
        with self.assertRaises(CompilationError) as context:
            parse('{\n  "a": 1,\n  "b": ]\n}', PATH)

        diagnostic = context.exception.diagnostics[0]
        self.assertEqual(diagnostic.code, "CK2001")
        self.assertIsNotNone(diagnostic.location)
        self.assertEqual((diagnostic.location.line, diagnostic.location.column), (3, 8))

    def test_missing_comma_position(self) -> None:
        with self.assertRaises(CompilationError) as context:
            parse('{"a": 1 "b": 2}', PATH)

        location = context.exception.diagnostics[0].location
        self.assertEqual((location.line, location.column), (1, 9))

    def test_trailing_data_and_empty(self) -> None:
        for text in ("{} x", "", "[1,]", '"unterminated'):
            with self.subTest(text=text):
                with self.assertRaises(CompilationError) as context:
                    parse(text, PATH)

                self.assertEqual(context.exception.diagnostics[0].code, "CK2001")
