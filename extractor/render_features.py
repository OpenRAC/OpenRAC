"""The render features a level's data uses, counted for the port's feature inventory.

Each count is a feature id of port/tools/render_features/features.tsv. The report there tells
which of them the port does not draw yet, per game and level (its README.md).
"""

from mesh import Mesh
from moby_class import MobyClass
from ties import MULTIPASS_COLOUR


def tie_multipass_classes(ties: dict[int, Mesh]) -> int:
    """Tie classes with a multipass layer: their second pass is drawn in MULTIPASS_COLOUR."""
    return sum(1 for mesh in ties.values() if mesh.colours and MULTIPASS_COLOUR in mesh.colours)


def level_features(ties: dict[int, Mesh], billboard_fades: dict[int, int],
                   mobys: dict[int, MobyClass | None]) -> dict[str, int]:
    """Feature id -> how many classes of the level use it. A feature with no class is left out."""
    models = [m for m in mobys.values() if m is not None]
    counts = {
        "tie_multipass": tie_multipass_classes(ties),
        "shrub_billboard": sum(1 for fade in billboard_fades.values() if fade >= 0),
        "moby_glow": sum(1 for m in models if m.glow_rgba),
        "moby_metal": sum(1 for m in models if m.metal is not None),
    }
    return {feature: count for feature, count in counts.items() if count}
