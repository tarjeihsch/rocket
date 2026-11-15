from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from types import MappingProxyType


@dataclass(frozen=True, slots=True)
class Target:
    name: str
    shader_format: str
    development: bool


TARGETS: Mapping[str, Target] = MappingProxyType({
    target.name: target
    for target in (
        Target("Windows-Vulkan-Development", "spirv", True),
        Target("Windows-Vulkan-Shipping", "spirv", False),
    )
})

DEFAULT_TARGET = "Windows-Vulkan-Development"
