"""Extract Going Commando's streamed cutscene camera positions for the probe baker."""

import math

from formats import FormatError, unpack, wad
from wads import SCENE_WORDS


def rac2_scene_cameras(header, sector_count, read_sectors, *, pal=False):
    """Return distinct camera positions from a level's SCENEn.WAD in track order."""
    header_size = 0x137C
    if len(header) != header_size:
        raise FormatError("invalid Going Commando scene header size")
    ticks_per_chunk = 80 if pal else 96
    positions = {}
    for first in range(8, header_size, SCENE_WORDS * 4):
        # 12 speech slots, followed by chunk starts and the sector after the last chunk.
        starts = unpack("<71I", header, first + 12 * 4)
        starts = starts[:starts.index(0)] if 0 in starts else starts
        for start, stop in zip(starts, starts[1:]):
            if not 0 < start < stop <= sector_count:
                raise FormatError("invalid Going Commando scene chunk sectors")
            packed = read_sectors(start, stop - start)
            if packed.startswith(b"\0\0\0\0"):
                continue  # Some scene entries have an empty chunk before their sentinel.
            chunk = wad(packed)
            end_tick, = unpack("<H", chunk)
            actor_count, = unpack("<H", chunk, 0xC)
            camera, = unpack("<I", chunk, 0x10)
            # The camera keys come before actors or subtitles. Both regional formats use
            # 32-byte keys (position at +0) and duplicate the next chunk's first key.
            subtitles, = unpack("<I", chunk, 4)
            offsets = unpack(f"<{actor_count}I", chunk, 0x14)
            end = min((offset for offset in (*offsets, subtitles, len(chunk)) if offset > camera),
                      default=0)
            if camera < 0x14 + 4 * actor_count or end > len(chunk) or end - camera < 32:
                raise FormatError("invalid Going Commando scene camera track")
            # A key is usable even in a very short or stationary shot, including the opening key.
            count = min(end_tick, ticks_per_chunk, (end - camera) // 32)
            for index in range(count):
                position = unpack("<3f", chunk, camera + index * 32)
                if all(math.isfinite(axis) and abs(axis) < 100_000 for axis in position):
                    positions[position] = None
    return list(positions)
