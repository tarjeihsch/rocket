from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass, field
from enum import Enum, IntEnum, IntFlag, auto
from pathlib import Path, PurePosixPath


class Severity(IntEnum):
    INFO = 0
    WARNING = 1
    ERROR = 2


@dataclass(frozen=True, slots=True)
class SourceLocation:
    file: Path
    line: int = 0
    column: int = 0


@dataclass(frozen=True, slots=True)
class Diagnostic:
    severity: Severity
    code: str
    message: str
    location: SourceLocation | None = None


class CompilationError(Exception):
    def __init__(self, *diagnostics: Diagnostic) -> None:
        super().__init__("; ".join(diagnostic.message for diagnostic in diagnostics))
        self.diagnostics = diagnostics


def error(code: str, message: str, location: SourceLocation | None = None) -> CompilationError:
    return CompilationError(Diagnostic(Severity.ERROR, code, message, location))


class Reason(Enum):
    NEW = auto()
    TARGET_CHANGED = auto()
    COMPILER_CHANGED = auto()
    FORMAT_CHANGED = auto()
    TOOL_CHANGED = auto()
    SETTINGS_CHANGED = auto()
    SOURCE_CHANGED = auto()
    DEPENDENCY_CHANGED = auto()
    OUTPUT_MISSING = auto()
    REFERENCE_CHANGED = auto()
    FORCED = auto()


class Status(Enum):
    COMPILED = auto()
    UP_TO_DATE = auto()
    UNCHANGED = auto()
    FAILED = auto()


class AssetKind(Enum):
    BITMAP = ("Bitmap", ".bitmap")
    MATERIAL = ("Material", ".material")
    MESH = ("Mesh", ".model")
    FONT = ("Font", ".font")
    LEVEL = ("Level", ".level")
    SCRIPT = ("Script", ".script")
    SHADER = ("Shader", ".shader")
    AUDIO_CLIP = ("AudioClip", ".audio")

    def __init__(self, type_name: str, extension: str) -> None:
        self.type_name = type_name
        self.extension = extension

    @classmethod
    def of(cls, path: str) -> AssetKind | None:
        suffix = PurePosixPath(path).suffix

        return next((kind for kind in cls if kind.extension == suffix), None)


class BitmapFormat(IntEnum):
    RGBA8 = 0
    BC5 = 1
    BC7 = 2


class BitmapFlags(IntFlag):
    NONE = 0
    CPU_READABLE = 1 << 0


class ColorSpace(IntEnum):
    LINEAR = 0
    SRGB = 1


class ShaderStage(IntEnum):
    VERTEX = 0
    FRAGMENT = 1
    COMPUTE = 2


class ShaderFormat(IntEnum):
    SPIRV = 0
    DXIL = 1


class AudioCompression(IntEnum):
    NONE = 0
    QOA = 1


@dataclass(frozen=True, slots=True)
class Target:
    name: str
    shader_format: str
    development: bool


TARGETS = {
    target.name: target
    for target in (Target("Windows-Vulkan-Development", "spirv", True), Target("Windows-Vulkan-Shipping", "spirv", False))
}
DEFAULT_TARGET = "Windows-Vulkan-Development"


@dataclass(frozen=True, slots=True)
class Links:
    dependencies: tuple[int, ...] = ()
    streamed: tuple[int, ...] = ()


@dataclass(frozen=True, slots=True)
class MaterialMap:
    bitmap: int = 0
    uv_set: int = 0
    color_space: ColorSpace = ColorSpace.LINEAR
    uv_scale: float = 1.0


@dataclass(frozen=True, slots=True)
class MapSlot:
    field: str
    role: str
    color_space: ColorSpace


MAP_SLOTS = (
    MapSlot("base_color_map", "BaseColor", ColorSpace.SRGB),
    MapSlot("metallic_roughness_map", "MetallicRoughness", ColorSpace.LINEAR),
    MapSlot("normal_map", "Normal", ColorSpace.LINEAR),
    MapSlot("occlusion_map", "Occlusion", ColorSpace.LINEAR),
    MapSlot("emissive_map", "Emissive", ColorSpace.SRGB),
)


@dataclass(frozen=True, slots=True)
class Material:
    base_color: tuple[float, ...] = (1.0, 1.0, 1.0, 1.0)
    emissive: tuple[float, ...] = (0.0, 0.0, 0.0)
    metallic: float = 1.0
    roughness: float = 1.0
    normal_scale: float = 1.0
    occlusion_strength: float = 1.0
    maps: Mapping[str, MaterialMap] = field(default_factory=dict)


@dataclass(frozen=True, slots=True)
class FieldSchema:
    name: str
    type: str
    offset: int
    enumerators: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class ComponentSchema:
    name: str
    hash: int
    stride: int
    capacity: int
    initial: bytes
    fields: Mapping[str, FieldSchema]


@dataclass(frozen=True, slots=True)
class Schema:
    max_actors: int
    components: Mapping[str, ComponentSchema]


@dataclass(frozen=True, slots=True)
class Output:
    path: str
    kind: AssetKind


@dataclass(frozen=True, slots=True)
class CompilationTask:
    source: Path
    mount: str
    relative: PurePosixPath
    stem: str

    @property
    def name(self) -> str:
        return f"{self.mount}/{self.relative}"


@dataclass(frozen=True, slots=True)
class OutputRecord:
    path: str
    size: int
    digest: str


@dataclass(frozen=True, slots=True)
class TaskRecord:
    source: str
    compiler: str
    status: Status
    reason: Reason | None
    detail: str
    duration: float
    tool_duration: float
    outputs: tuple[OutputRecord, ...]
    references: tuple[str, ...]
    diagnostics: tuple[Diagnostic, ...]


@dataclass(frozen=True, slots=True)
class CacheKey:
    source: str
    dependencies: Mapping[str, str]
    settings: str
    compiler: str
    formats: Mapping[str, int]
    tools: Mapping[str, str]
    target: str


@dataclass(frozen=True, slots=True)
class CacheRecord:
    key: CacheKey
    outputs: tuple[OutputRecord, ...]
    references: tuple[str, ...]
    diagnostics: tuple[Diagnostic, ...]
