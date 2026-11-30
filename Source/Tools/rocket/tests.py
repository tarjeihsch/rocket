from __future__ import annotations

import io
import json
import struct
import tempfile
import unittest
import wave
from collections.abc import Sequence
from pathlib import Path, PurePosixPath

import numpy as np
from PIL import Image

from . import native
from .pipeline import AssetCompiler, CompilationContext, Driver, Rules, explain, load_rules
from .projects import TEMPLATES, available_templates, create_project
from .types import TARGETS, AssetKind, AudioCompression, BitmapFlags, BitmapFormat, CacheKey, CompilationError, CompilationTask, Output, Reason, Status
from .utils import encode_colors, generate_tangents, parse_json, read_glb


class _ScriptSource(AssetCompiler):
    version = 1
    patterns = (".script.src",)
    companions = (".inc",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(task.stem + ".script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        header = task.source.with_name("Header.inc")
        context.depend(header)
        context.begin(self.outputs(task)[0]).write(native.write_script, task.stem, context.read(task.source).decode())


class _LinkSource(AssetCompiler):
    version = 1
    patterns = (".link.src",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(task.stem + ".script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        builder = context.begin(self.outputs(task)[0])
        builder.reference(context.read(task.source).decode().strip(), AssetKind.SCRIPT)
        builder.write(native.write_script, task.stem, "")


class DocumentTests(unittest.TestCase):
    def test_positions_and_values(self) -> None:
        text = '{\n  "a": [1, 2.5, true],\n  "b": {"c": null}\n}'
        document = parse_json(text.encode(), Path("x.json"))

        self.assertEqual(document.root.plain(), json.loads(text))
        self.assertEqual((document.root["a"].line, document.root["a"].column), (2, 8))
        self.assertEqual(document.root["b"]["c"].line, 3)

    def test_syntax_error_location(self) -> None:
        with self.assertRaises(CompilationError) as raised:
            parse_json(b'{\n  "a": 1,,\n}', Path("x.json"))

        location = raised.exception.diagnostics[0].location
        self.assertEqual((raised.exception.diagnostics[0].code, location.line), ("CK2001", 2))


class CacheTests(unittest.TestCase):
    def test_explain_names_the_first_change(self) -> None:
        key = CacheKey("s", {"dep": "1"}, "x", "C:1", {"Script": 1}, {}, "T")

        self.assertEqual(explain(None, key), (Reason.NEW, ""))
        self.assertIsNone(explain(key, key))
        self.assertEqual(explain(key, CacheKey("s", {"dep": "2"}, "x", "C:1", {"Script": 1}, {}, "T")), (Reason.DEPENDENCY_CHANGED, "dep"))
        self.assertEqual(explain(key, CacheKey("t", {"dep": "2"}, "y", "C:1", {"Script": 1}, {}, "T"))[0], Reason.SETTINGS_CHANGED)


class SettingsTests(unittest.TestCase):
    def test_rules_apply_in_order_and_reject_unknown_keys(self) -> None:
        from .compilers import TextureSettings

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "AssetRules.json").write_text(json.dumps({"rules": [
                {"match": "Images/**", "texture": {"mips": False}},
                {"match": "Images/A.png", "texture": {"mips": True, "bleed": False}},
            ]}))
            rules = load_rules(root, {"texture"})

            self.assertEqual(rules.resolve(PurePosixPath("Images/A.png"), "texture", TextureSettings()), TextureSettings(mips=True, bleed=False))
            self.assertFalse(rules.resolve(PurePosixPath("Images/B.png"), "texture", TextureSettings()).mips)

            (root / "AssetRules.json").write_text(json.dumps({"rules": [{"match": "**", "texture": {"size": 1}}]}))

            with self.assertRaises(CompilationError):
                load_rules(root, {"texture"}).resolve(PurePosixPath("A.png"), "texture", TextureSettings())


class DriverTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        root = Path(self.directory.name)
        self.source, self.output, self.cache = root / "Game", root / "Output", root / "Cache"
        self.mounts = {"Game": self.source}
        self.source.mkdir()
        (self.source / "Alpha.script.src").write_text("print(1)")
        (self.source / "Header.inc").write_text("1")
        (self.source / "Beta.link.src").write_text("Game/Alpha.script")
        self.registry = AssetCompiler.registry[:]
        AssetCompiler.registry[:] = [_ScriptSource, _LinkSource]

    def tearDown(self) -> None:
        AssetCompiler.registry[:] = self.registry
        self.directory.cleanup()

    def cook(self, package: Path | None = None) -> tuple[bool, dict[str, Status]]:
        driver = Driver(self.mounts, self.output, self.cache, TARGETS["Windows-Vulkan-Development"], package=package)
        statuses: dict[str, Status] = {}
        driver.sink.task_finished = lambda record, replay: statuses.__setitem__(record.source, record.status)
        driver.sink.session_finished = lambda records, duration: None

        return driver.cook(), statuses

    def test_compiles_once_then_only_what_changed(self) -> None:
        self.assertEqual(self.cook(), (True, {"Game/Alpha.script.src": Status.COMPILED, "Game/Beta.link.src": Status.COMPILED}))
        self.assertTrue((self.output / "Assets.manifest").is_file())
        self.assertEqual(set(self.cook()[1].values()), {Status.UP_TO_DATE})

        (self.source / "Header.inc").write_text("2")
        self.assertEqual(self.cook()[1]["Game/Alpha.script.src"], Status.UNCHANGED)

    def test_deleted_source_removes_output_and_fails_referrer(self) -> None:
        self.cook()
        (self.source / "Alpha.script.src").unlink()
        ok, statuses = self.cook()

        self.assertFalse(ok)
        self.assertFalse((self.output / "Game/Alpha.script").exists())
        self.assertEqual(statuses["Game/Beta.link.src"], Status.FAILED)

    def test_planning_error_keeps_outputs(self) -> None:
        self.cook()
        (self.source / "Alpha.link.src").write_text("Game/Beta.script")

        self.assertFalse(self.cook()[0])
        self.assertTrue((self.output / "Game/Alpha.script").exists())

    def test_mounts_cook_under_their_names_and_reference_each_other(self) -> None:
        rocket = self.source.with_name("Rocket")
        rocket.mkdir()
        (rocket / "Alpha.link.src").write_text("Game/Alpha.script")
        self.mounts["Rocket"] = rocket

        self.assertTrue(self.cook()[0])
        self.assertTrue((self.output / "Game/Alpha.script").is_file())
        self.assertTrue((self.output / "Rocket/Alpha.script").is_file())

    def test_package_indexes_the_manifest_before_its_blocks(self) -> None:
        package = self.output.with_name("Assets.pak")

        self.assertTrue(self.cook(package)[0])

        # The size of the index, its magic and version, then the manifest it holds.
        manifest = (self.output / "Assets.manifest").read_bytes()
        data = package.read_bytes()
        self.assertEqual(data[8:16], struct.pack("<II", 0x4B434150, 1))
        self.assertEqual(data[16:16 + len(manifest)], manifest)
        self.assertGreater(len(data), 8 + struct.unpack_from("<Q", data)[0])

    def test_mount_named_twice_fails(self) -> None:
        from .__main__ import main

        mount = f"Game={self.source}"
        self.assertEqual(main(["AssetCompilationTool", "--mount", mount, "--mount", mount, "--output", str(self.output), "--cache", str(self.cache)]), 1)


class ProjectTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.output = Path(self.directory.name) / "MyGame"

    def tearDown(self) -> None:
        self.directory.cleanup()

    def test_copies_each_template_with_the_name_and_prefix(self) -> None:
        templates = available_templates()
        self.assertTrue(TEMPLATES.is_dir())
        self.assertTrue(templates)

        for template_name, template_root in templates.items():
            output = self.output / template_name
            create_project(output, "MyGame", Path("C:/Rocket"), template_name)

            self.assertEqual(sorted(path.relative_to(output).as_posix() for path in output.rglob("*") if path.is_file()),
                             sorted(path.relative_to(template_root).as_posix() for path in template_root.rglob("*") if path.is_file()))
            self.assertIn("project(MyGame CXX)", (output / "CMakeLists.txt").read_text())
            self.assertIn('"CMAKE_PREFIX_PATH": "C:/Rocket"', (output / "CMakePresets.json").read_text())
            self.assertFalse(any("{{" in path.read_text() for path in output.rglob("*") if path.is_file()))

    def test_bad_name_template_and_used_folder_fail(self) -> None:
        template = next(iter(available_templates()))

        with self.assertRaises(CompilationError):
            create_project(self.output, "1Game", Path("C:/Rocket"), template)

        with self.assertRaises(CompilationError):
            create_project(self.output, "MyGame", Path("C:/Rocket"), "MissingTemplate")

        self.output.mkdir()
        (self.output / "Kept.txt").write_text("")

        with self.assertRaises(CompilationError):
            create_project(self.output, "MyGame", Path("C:/Rocket"), template)


class _TextureContext:
    def __init__(self, settings: TextureSettings) -> None:
        self._settings = settings
        self.written: list[tuple] = []

    def settings(self, defaults: TextureSettings) -> TextureSettings:
        return self._settings

    def read(self, path: Path) -> bytes:
        output = io.BytesIO()
        Image.new("RGBA", (3, 2), (10, 20, 30, 255)).save(output, "PNG")
        return output.getvalue()

    def begin(self, output: Output) -> _TextureContext:
        return self

    def write(self, writer, *arguments) -> None:
        self.written.append(arguments)


class TextureTests(unittest.TestCase):
    def compile(self, settings: TextureSettings) -> tuple:
        from .compilers import TextureCompilationTool

        context = _TextureContext(settings)
        TextureCompilationTool().compile(CompilationTask(Path("A.png"), "Game", PurePosixPath("A.png"), "Game/A"), context)
        self.assertEqual(len(context.written), 1)
        return context.written[0]

    def test_cpu_readable_reaches_the_writer(self) -> None:
        from .compilers import TextureSettings

        width, height, format, mip_count, texels, flags = self.compile(TextureSettings(compression="none", mips=False, bleed=False, cpu_readable=True))

        self.assertEqual((width, height, format, mip_count, len(texels)), (3, 2, BitmapFormat.RGBA8, 1, 24))
        self.assertEqual(flags, BitmapFlags.CPU_READABLE)

    def test_bitmaps_are_not_cpu_readable_by_default(self) -> None:
        from .compilers import TextureSettings

        self.assertEqual(self.compile(TextureSettings(compression="none", mips=False, bleed=False))[-1], BitmapFlags.NONE)


class _AudioContext(_TextureContext):
    def __init__(self, settings, channel_count: int, width: int, frames: bytes) -> None:
        super().__init__(settings)
        self._format = (channel_count, width, frames)

    def read(self, path: Path) -> bytes:
        channel_count, width, frames = self._format
        output = io.BytesIO()

        with wave.open(output, "wb") as sound:
            sound.setnchannels(channel_count)
            sound.setsampwidth(width)
            sound.setframerate(22050)
            sound.writeframes(frames)

        return output.getvalue()


class AudioTests(unittest.TestCase):
    def compile(self, compression: str, channel_count: int, width: int, frames: bytes) -> tuple:
        from .compilers import AudioCompilationTool, AudioSettings

        context = _AudioContext(AudioSettings(compression=compression), channel_count, width, frames)
        AudioCompilationTool().compile(CompilationTask(Path("A.wav"), "Game", PurePosixPath("A.wav"), "Game/A"), context)
        self.assertEqual(len(context.written), 1)
        return context.written[0]

    def test_samples_reach_the_writer_as_16_bit(self) -> None:
        stereo = struct.pack("<4h", 1, -2, 3, -4)
        sample_rate, channel_count, samples, compression = self.compile("none", 2, 2, stereo)

        self.assertEqual((sample_rate, channel_count, compression), (22050, 2, AudioCompression.NONE))
        self.assertEqual(samples.tolist(), [1, -2, 3, -4])

        _, _, samples, compression = self.compile("qoa", 1, 1, bytes([0, 128, 255]))
        self.assertEqual((samples.tolist(), compression), ([-32768, 0, 32512], AudioCompression.QOA))

        _, _, samples, _ = self.compile("qoa", 1, 3, bytes([0x99, 0x34, 0x12]))
        self.assertEqual(samples.tolist(), [0x1234])

    def test_unknown_compression_and_channels_fail(self) -> None:
        with self.assertRaises(CompilationError):
            self.compile("mp3", 1, 2, bytes(2))

        with self.assertRaises(CompilationError):
            self.compile("none", 3, 2, bytes(6))


class FormatTests(unittest.TestCase):
    def test_glb_accessors(self) -> None:
        binary = struct.pack("<9f", 0, 0, 0, 1, 0, 0, 0, 1, 0) + bytes([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255])
        document = {
            "buffers": [{"byteLength": len(binary)}],
            "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 36, "byteStride": 12}, {"buffer": 0, "byteOffset": 36, "byteLength": 12}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"}, {"bufferView": 1, "componentType": 5121, "count": 3, "type": "VEC4", "normalized": True}],
            "nodes": [{"translation": [1, 2, 3], "children": [1]}, {"scale": [2, 2, 2]}],
            "scenes": [{"nodes": [0]}],
        }
        chunk = json.dumps(document).encode().ljust(-(-len(json.dumps(document)) // 4) * 4)
        data = b"glTF" + struct.pack("<II", 2, 12 + 8 + len(chunk) + 8 + len(binary)) + struct.pack("<I", len(chunk)) + b"JSON" + chunk + struct.pack("<I", len(binary)) + b"BIN\0" + binary
        glb = read_glb(data, Path("x.glb"))

        self.assertEqual(glb.accessor(0)[1].tolist(), [1.0, 0.0, 0.0])
        self.assertEqual(glb.accessor(1)[0].tolist(), [1.0, 0.0, 0.0, 1.0])
        self.assertEqual([world[0][3] for _, world in glb.scene_nodes()], [1.0, 1.0])
        self.assertEqual([world[0][0] for _, world in glb.scene_nodes()], [1.0, 2.0])

    def test_kernels(self) -> None:
        positions = np.array([[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0]])
        normals = np.array([[0.0, 0.0, 1.0]] * 3)
        uvs = np.array([[0.0, 0.0], [1.0, 0.0], [0.0, 1.0]])
        tangents = generate_tangents(positions, normals, uvs, np.array([0, 1, 2], np.uint32))

        self.assertEqual(tangents[0].tolist(), [1.0, 0.0, 0.0, 1.0])
        self.assertEqual(encode_colors(np.array([[1.0, 0.0, 0.0, 1.0], [0.0, 1.0, 0.0, 0.0]])).tolist(), [0xFF0000FF, 0x0000FF00])


if __name__ == "__main__":
    unittest.main()
