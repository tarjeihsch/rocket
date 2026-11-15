from __future__ import annotations

import tempfile
import unittest
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

from rocket.diagnostics import CompilationError
from rocket.settings import Rules, load_rules

RULES = """{
    "roots": ["Levels/**", "Scripts/**"],
    "rules": [
        { "match": "Images/**", "texture": { "compression": "none" } },
        { "match": "Images/Billboards/**", "texture": { "mips": false, "scale": 2 } },
        { "match": "Images/Billboards/Special.png", "texture": { "compression": "bc5" } }
    ]
}
"""


@dataclass(frozen=True)
class Defaults:
    compression: str = "bc7"
    mips: bool = True
    scale: float = 1.0


class SettingsTest(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def load(self, text: str) -> Rules:
        (self.root / "AssetRules.json").write_text(text)

        return load_rules(self.root)

    def invalid(self, text: str) -> CompilationError:
        with self.assertRaises(CompilationError) as context:
            rules = self.load(text)
            rules.resolve(PurePosixPath("Images/A.png"), "texture", Defaults())

        self.assertEqual(context.exception.diagnostics[0].code, "CK2003")

        return context.exception

    def test_missing_file_is_empty(self) -> None:
        rules = load_rules(self.root)

        self.assertEqual(rules, Rules((), ()))
        self.assertEqual(rules.resolve(PurePosixPath("Images/A.png"), "texture", Defaults()), Defaults())

    def test_roots(self) -> None:
        self.assertEqual(self.load(RULES).roots, ("Levels/**", "Scripts/**"))

    def test_rule_order_and_globs(self) -> None:
        rules = self.load(RULES)

        self.assertEqual(rules.resolve(PurePosixPath("Other/A.png"), "texture", Defaults()), Defaults())
        self.assertEqual(rules.resolve(PurePosixPath("Images/A.png"), "texture", Defaults()), Defaults("none", True, 1.0))
        self.assertEqual(rules.resolve(PurePosixPath("Images/Billboards/A.png"), "texture", Defaults()), Defaults("none", False, 2.0))
        self.assertEqual(rules.resolve(PurePosixPath("Images/Billboards/Special.png"), "texture", Defaults()), Defaults("bc5", False, 2.0))
        self.assertEqual(rules.resolve(PurePosixPath("Images/A.png"), "other", Defaults()), Defaults())

    def test_fingerprint_follows_matching_rules(self) -> None:
        rules = self.load(RULES)

        self.assertEqual(rules.fingerprint(PurePosixPath("Other/A.png"), "texture"), rules.fingerprint(PurePosixPath("Other/B.png"), "texture"))
        self.assertNotEqual(rules.fingerprint(PurePosixPath("Other/A.png"), "texture"), rules.fingerprint(PurePosixPath("Images/A.png"), "texture"))

    def test_unknown_setting(self) -> None:
        exception = self.invalid('{\n"rules": [{"match": "**", "texture": {"bogus": 1}}]\n}')

        self.assertEqual(exception.diagnostics[0].location.line, 2)

    def test_wrong_value_type(self) -> None:
        self.invalid('{"rules": [{"match": "**", "texture": {"mips": "yes"}}]}')
        self.invalid('{"rules": [{"match": "**", "texture": {"scale": true}}]}')

    def test_unknown_top_level_key(self) -> None:
        self.invalid('{"bogus": []}')

    def test_malformed_structure(self) -> None:
        self.invalid('{"roots": "Levels/**"}')
        self.invalid('{"rules": [{"texture": {}}]}')
        self.invalid('{"rules": [{"match": "**", "texture": 3}]}')

    def test_unknown_section(self) -> None:
        rules = self.load(RULES)

        rules.check_sections({"texture"})

        with self.assertRaises(CompilationError) as context:
            rules.check_sections({"font"})

        self.assertEqual(context.exception.diagnostics[0].code, "CK2003")
        self.assertEqual(context.exception.diagnostics[0].location.line, 4)
