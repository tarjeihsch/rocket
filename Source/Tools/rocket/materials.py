from __future__ import annotations

from dataclasses import dataclass

from .assets import ColorSpace


@dataclass(frozen=True, slots=True)
class MapSlot:
    field: str
    role: str
    color_space: ColorSpace


MAP_SLOTS: tuple[MapSlot, ...] = (
    MapSlot("base_color_map", "BaseColor", ColorSpace.SRGB),
    MapSlot("metallic_roughness_map", "MetallicRoughness", ColorSpace.LINEAR),
    MapSlot("normal_map", "Normal", ColorSpace.LINEAR),
    MapSlot("occlusion_map", "Occlusion", ColorSpace.LINEAR),
    MapSlot("emissive_map", "Emissive", ColorSpace.SRGB),
)
