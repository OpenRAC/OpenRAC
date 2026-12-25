"""Synthetic classes for the feature counts; no disc data."""

import unittest

from mesh import Mesh
from moby_class import MobyClass
from render_features import level_features, tie_multipass_classes
from ties import MULTIPASS_COLOUR


def moby(**fields) -> MobyClass:
    """A class with an empty mesh and the given fields."""
    return MobyClass(scale=1.0, mesh=Mesh("moby"), **fields)


class RenderFeaturesTest(unittest.TestCase):
    def test_tie_multipass(self):
        plain = Mesh("tie_1", colours=[(1.0, 1.0, 1.0, 1.0)])
        layered = Mesh("tie_2", colours=[(1.0, 1.0, 1.0, 1.0), MULTIPASS_COLOUR])
        self.assertEqual(tie_multipass_classes({1: plain, 2: layered, 3: Mesh("tie_3")}), 1)

    def test_counts_leave_out_unused(self):
        mobys = {1: moby(glow_rgba=0x80FF0000), 2: moby(metal=Mesh("metal")), 3: moby(), 4: None}
        counts = level_features({}, {6: 40, 7: -1}, mobys)
        self.assertEqual(counts, {"shrub_billboard": 1, "moby_glow": 1, "moby_metal": 1})
        self.assertEqual(level_features({}, {}, {}), {})


if __name__ == "__main__":
    unittest.main()
