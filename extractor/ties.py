"""Ties (static instanced meshes): LOD-0 class meshes and PAL placements.

Layouts follow Wrench's tie reader (games/rac1/decomp/docs/game/assets.md); func_00236A98
confirms the GIF table pointer, material count and 80-byte stride.
"""

import math
import struct

from formats import FormatError, gs_alpha_added, gs_alpha_opaque, gs_clamp, span, unpack
import games
from gc_tie_colours import vertex_normals
from mesh import Mesh, texture_key, unit_normal


# Full bright: the colour a multipass layer is drawn with (its block's second qword, 0xFF over
# 0x80 = 1.0 under the GS's MODULATE), unlit.
MULTIPASS_COLOUR = (255 / 128, 255 / 128, 255 / 128, 1.0)
# The light slot of its vertices: unlit, their texture coordinates taken from the normal in the
# camera's space each frame (port/viewer/shaders/mesh.vert).
REFLECTION_SLOT = -3


def reflection_uv(normal) -> tuple[float, float]:
    """A reflection vertex's stored ST, for a reader that does not follow the camera: the one it
    has seen along the class's own z."""
    return 0.5 + 0.48 * normal[0], 0.5 - 0.48 * normal[1]


def packed_normal(word: int) -> tuple[float, float, float]:
    """The unit normal of a multipass vertex: x and y in 11 bits each, z in the top 10, signed
    (TieProc, Hrugis Cloud's 0x383718..0x383758)."""
    x, y, z = ((word & 0x7ff) ^ 0x400) - 0x400, ((word >> 11 & 0x7ff) ^ 0x400) - 0x400, word >> 22
    return unit_normal((x * 4, y * 4, ((z ^ 0x200) - 0x200) * 8))


def multipass_layer(data: bytes, start: int, entry: bytes, shaders: int, vertices: int):
    """A Going Commando packet's second pass (packet byte 0xb, its block's place in qwords from
    the packet's start): the AD GIF source of each shader's second material, then one packed
    normal per vertex (regular, then extended) at the block's 0x30. The pass is a reflection:
    TieProc turns each normal into the camera's space and takes its x and y as the STs
    (0x3836E8). None for no pass, or for a kind (byte 0xe) without bit 0, which stores STs and
    maps them by a table: only level 26 has those, and they are not read here."""
    if not entry[11] or not entry[14] & 1:
        return None
    block = start + entry[11] * 16
    sources = unpack(f"<{shaders}i", data, block)
    regular, extended = unpack("<2I", data, block + 0x20)
    if regular + extended != vertices or entry[15] * 4 < vertices:
        raise FormatError("tie multipass vertex count mismatch")
    return sources, [packed_normal(word) for word in unpack(f"<{vertices}I", data, block + 0x30)]


def tie_mesh(data: bytes, remap: bytes, name: str, fmt: games.Format = games.RAC1, lod: int = 0,
             morph=None) -> Mesh:
    """Recover a mesh LOD by replaying each packet's GS writes in address order.

    GS qword costs: a material (AD GIF) takes 6, a strip's GIF tag 1 and
    a vertex 3. A vertex may be written to two addresses. Missing or
    conflicting writes raise instead of being guessed.
    """
    header = span(data, 0, 0x70)
    if not 0 <= lod <= 2 or (lod and fmt not in (games.RAC1, games.RAC2)):
        raise FormatError("unsupported tie LOD")
    packet_table, = unpack("<I", header, lod * 4)
    scale, = unpack("<f", header, 0x40)
    if not math.isfinite(scale) or scale <= 0:
        raise FormatError("invalid tie scale")
    layout = fmt.tie_header
    material_count = header[layout.texture_count]
    if not 0 < material_count <= 16:
        raise FormatError("invalid tie material count")
    textures = list(remap[:material_count])
    if 255 in textures:
        raise FormatError("tie material has no texture")
    ad_gifs = span(data, unpack("<I", header, layout.ad_gifs)[0], material_count * 80)
    # CLAMP, the fourth of each setup's A+D quadwords (TIE.md, section 6).
    clamps = [gs_clamp(ad_gifs, i * 80 + 48) for i in range(material_count)]
    # ALPHA_1, the fifth: Up Your Arsenal sets some materials to 0x20 (Cs), which draws them opaque
    # whatever their texels' alpha. The Galactic Rangers' dropship's hull (Veldin's ties 6759, 6760
    # and 6762) is textured with pictures at alpha 0x0B to 0x1E: weighed by it, it was see-through.
    opaque = [gs_alpha_opaque(ad_gifs, i * 80 + 64) for i in range(material_count)]
    added = [gs_alpha_added(ad_gifs, i * 80 + 64) for i in range(material_count)]
    packet_count = header[layout.packet_count + lod]
    table = span(data, packet_table, packet_count * 16)
    mesh = Mesh(name, light_slots=[])
    normal_offset, = unpack("<I", header, layout.normals)
    normal_table = None
    if normal_offset:
        mesh.normals = []
        if layout.vertex_colours:
            try:
                normal_table = vertex_normals(data, lod)
            except (struct.error, IndexError):
                # A missing or damaged lighting remap can still have drawable geometry.
                normal_table = []
        else:
            # Up to 64 entries in the original slot-normal table.
            size = min(64 * 8, (len(data) - normal_offset) // 8 * 8)
            normal_table = [unit_normal(values[:3])
                            for values in struct.iter_unpack("<4h", span(data, normal_offset, size))]
    colour_base = 0  # the packet's first place in the class's colour run (layout.vertex_colours)
    for packet_id in range(packet_count):
        entry = table[packet_id * 16:(packet_id + 1) * 16]
        start = packet_table + unpack("<I", entry)[0]
        control = span(data, start, entry[8] * 16)
        span(control, 0, 0x2c)
        destinations = unpack("<4i", control)  # GS addresses of materials 1..3.
        sources = unpack("<4i", control, 16)   # Their AD GIF offsets (80-byte records).
        strips = list(struct.iter_unpack("<4B", span(control, 0x2c, control[0x23] * 4)))
        packed = span(data, start + entry[8] * 16, entry[9] * 16)
        dinky = control[0x28]  # Regular-vertex qwords plus four.
        if dinky < 4 or dinky % 2:
            raise FormatError("invalid tie vertex encoding")
        regular = span(packed, 0, (dinky - 4) * 8)
        fat = packed[len(regular):]
        if len(fat) % 24 not in (0, 8):
            raise FormatError("misaligned tie extended vertices")
        raw = list(struct.iter_unpack("<3hH3hH", regular))
        for at in range(0, len(fat) - 23, 24):  # An odd count leaves 8 bytes of padding.
            x, y, z = unpack("<3h", fat, at + 8)
            s, t, q, second = unpack("<3hH", fat, at + 16)
            raw.append((x, y, z, unpack("<H", fat, at + 6)[0], s, t, q, second))
        # Each vertex's light slot (ReRAC's tie.rs): one byte per regular vertex, then from the
        # next 4-byte boundary four per extended vertex, the first its own (the other two are
        # what it blends towards as it morphs away, which LOD 0 never does).
        # From Going Commando on, those two packet bytes mean something else (Wrench's
        # TiePacketHeader: rgba_count, multipass_ofs) and per-vertex lighting uses the remap.
        regular_count = (dinky - 4) // 2
        if layout.light_slots:
            slot_bytes = span(data, start + entry[10] * 16, entry[11] * 4)
            fat_base = (regular_count + 3) // 4 * 4
            slots = [slot_bytes[i] if i < regular_count else slot_bytes[fat_base + 4 * (i - regular_count)]
                     for i in range(len(raw))]
        else:
            slots = [0] * len(raw)
        if layout.vertex_colours and len(raw) != entry[10]:
            raise FormatError("tie packet vertex count differs from its colour count")
        writes, colours, order = {}, {}, {}
        for k, ((x, y, z, first, s, t, q, second), slot) in enumerate(zip(raw, slots)):
            for address in {first, second} - {0}:
                if writes.setdefault(address, (x, y, z, s, t, q, slot)) != (x, y, z, s, t, q, slot):
                    raise FormatError("conflicting tie vertex writes")
                colours.setdefault(address, colour_base + k)
                order.setdefault(address, k)
        if layout.vertex_colours:
            colour_base += entry[10]
        layer = multipass_layer(data, start, entry, entry[4], len(raw)) if layout.multipass else None
        if layer is not None and mesh.normals is None:
            mesh.normals = [(0.0, 0.0, 0.0)] * len(mesh.positions)
        address, shader, strip_index = 6, 1, 0
        primitive, raw_of, expected, winding = [], [], 0, 0

        def check_material(source):
            if source < 0 or source % 80 or source // 80 >= material_count:
                raise FormatError("invalid tie material source")
            return source // 80

        def second_pass_vertex(v, k):
            """A copy of vertex v with the second pass's normal (of packet vertex k) and its unlit
            colour."""
            if mesh.colours is None:
                mesh.colours = [(1.0, 1.0, 1.0, 1.0)] * len(mesh.positions)
            mesh.positions.append(mesh.positions[v])
            mesh.uvs.append(reflection_uv(layer[1][k]))
            mesh.colours.append(MULTIPASS_COLOUR)
            mesh.light_slots.append(REFLECTION_SLOT)
            mesh.normals.append(layer[1][k])
            if morph is not None:
                morph.append(morph[v])
            return len(mesh.positions) - 1

        def finish():
            if len(primitive) != expected:
                raise FormatError("tie strip vertex count mismatch")
            copies = [second_pass_vertex(v, k) for v, k in zip(primitive, raw_of)] if adds is not None else []
            for i in range(2, len(primitive)):
                face = tuple(primitive[i - 2:i + 1])
                mesh.add_face(texture_key("tie", textures[drawn], clamps[drawn], opaque[drawn]),
                              face if i % 2 == winding else face[::-1])
                if adds is not None:
                    face = tuple(copies[i - 2:i + 1])
                    mesh.add_face(texture_key("tie", textures[adds], clamps[adds], added=added[adds]),
                                  face if i % 2 == winding else face[::-1])

        def pick(source):
            """The material a shader's faces show, whether its second pass covers them, and the
            material that pass adds over them, if it does. The pass covers them with an opaque
            blend such as 0xA8 (Cs x FIX 0x80, over equal depths): they show its material. It
            adds to them with 0x68 (Cs x FIX + Cd): its faces are drawn again over them."""
            own = check_material(source)
            if layer is None:
                return own, False, None
            other = check_material(layer[0][shader - 1])
            if opaque[other]:
                return other, True, None
            return own, False, other if added[other] else None

        drawn, covered, adds = pick(sources[0])
        while writes or strip_index < len(strips):
            if strip_index < len(strips) and strips[strip_index][2] == address:
                if expected:
                    finish()
                expected, pad, _, winding = strips[strip_index]
                if layout.winding_flag:
                    # Up Your Arsenal and Deadlocked mark a strip to be turned with any non-zero
                    # byte (Wrench's rc34_winding_order).
                    winding = int(winding != 0)
                if expected < 3 or pad or winding not in (0, 1):
                    raise FormatError(f"unsupported tie strip descriptor {strips[strip_index]}")
                primitive, raw_of = [], []
                strip_index += 1
                address += 1
            elif address in writes:
                if not strip_index:
                    raise FormatError("tie vertex precedes its strip")
                x, y, z, s, t, q, slot = writes.pop(address)
                colour = colours[address] if layout.vertex_colours else slot & 0x3F
                if q != 4096:
                    raise FormatError("unsupported tie perspective texture coordinate")
                primitive.append(len(mesh.positions))
                raw_of.append(order[address])
                mesh.positions.append((x * scale / 1024, y * scale / 1024, z * scale / 1024))
                if covered:
                    # The second pass's normal and its unlit colour.
                    if mesh.colours is None:
                        mesh.colours = [(1.0, 1.0, 1.0, 1.0)] * (len(mesh.positions) - 1)
                    mesh.uvs.append(reflection_uv(layer[1][order[address]]))
                    mesh.colours.append(MULTIPASS_COLOUR)
                else:
                    mesh.uvs.append((s / 4096, t / 4096))
                    if mesh.colours is not None:
                        mesh.colours.append((1.0, 1.0, 1.0, 1.0))
                mesh.light_slots.append(REFLECTION_SLOT if covered else colour)
                if covered:
                    mesh.normals.append(layer[1][order[address]])
                elif mesh.normals is not None:
                    mesh.normals.append(normal_table[colour] if normal_table and colour < len(normal_table)
                                        else (0.0, 0.0, 0.0))
                if morph is not None:
                    k = order[address] - regular_count
                    delta = tuple(v * scale / 1024 for v in unpack("<3h", fat, k * 24)) if k >= 0 else (0., 0., 0.)
                    if k >= 0 and layout.light_slots:
                        c1, c2 = slot_bytes[fat_base + 4 * k + 1:fat_base + 4 * k + 3]
                        c1, c2 = c1 & 63, c2 & 63
                    else:
                        c1 = c2 = colour
                    target = tuple((a + b) * .5 for a, b in zip(normal_table[c1], normal_table[c2])) \
                        if normal_table is not None and 0 <= c1 < len(normal_table) and 0 <= c2 < len(normal_table) else None
                    morph.append((delta, c1, c2, target))
                address += 3
            elif shader < 4 and destinations[shader - 1] == address:
                if expected:
                    finish()
                    primitive, raw_of, expected = [], [], 0
                shader += 1
                drawn, covered, adds = pick(sources[shader - 1])
                address += 6
            else:
                raise FormatError(f"tie packet {packet_id}: missing GS event at {address}")
        if expected:
            finish()
    return mesh


def tie_classes(level) -> dict[int, Mesh]:
    """Class ID -> mesh, from the core index's 32-byte tie class entries."""
    result = {}
    for entry in level.table(0x20, 32):
        start, class_id = unpack("<II", entry)
        if class_id in result or not start:
            raise FormatError(f"duplicate or empty tie class {class_id}")
        try:
            result[class_id] = tie_mesh(level.block(start), entry[16:32], f"tie_{class_id}", games.of(level))
        except FormatError as exc:
            if not games.of(level).lenient:
                raise FormatError(f"tie class {class_id}: {exc}") from exc
            # A later game's class that does not decode is left out, and its instances with it.
            level.problems.append(f"tie class {class_id}: not extracted ({exc})")
    return result


def tie_slot_normals(level) -> dict[int, list[tuple[int, int, int]]]:
    """Class ID -> its 64 light-slot normals (s16 x, y, z; unit length in 1/32768), at the
    class header's 0x0C (0x34 from Going Commando on: games.TieHeader)."""
    result = {}
    for entry in level.table(0x20, 32):
        start, class_id = unpack("<II", entry)
        data = level.block(start)
        at, = unpack("<I", data, games.of(level).tie_header.normals)
        result[class_id] = [unpack("<3h", data, at + 8 * j) for j in range(64)]
    return result


def placement(record: bytes, what: str) -> tuple[list[float], float]:
    """A column-major affine matrix at +0x10, and the W the game stores (0.01)."""
    matrix = list(unpack("<16f", record, 0x10))
    if not all(map(math.isfinite, matrix)) or any(matrix[j] for j in (3, 7, 11)):
        raise FormatError(f"invalid {what} matrix")
    stored_w, matrix[15] = matrix[15], 1.0
    return matrix, stored_w


def tie_instances(gameplay: bytes, classes, fmt: games.Format = games.RAC1,
                  problems: list | None = None) -> list[dict]:
    """Tie instances: the gameplay header word fmt.ties (Ratchet & Clank's +0x34) points to a count,
    then records of fmt.tie_record bytes (0xe0 with the 64 ambient colours inside, 0x60 from Going
    Commando on, which keeps them in a block of their own that is not read here). Deadlocked's are
    in its art instances file (level.Level.instances). PROBLEMS (a later game's level.problems):
    an instance of a class that was not extracted is left out and noted there."""
    start, = unpack("<I", gameplay, fmt.ties)
    if not start:
        return []
    count, = unpack("<I", gameplay, start)
    size = fmt.tie_record
    table = span(gameplay, start + 16, count * size)
    result = []
    for i in range(count):
        record = table[i * size:(i + 1) * size]
        class_id, draw_distance, _, occlusion = unpack("<4i", record)
        if class_id not in classes:
            if problems is None:
                raise FormatError(f"tie instance {i}: unknown class {class_id}")
            problems.append(f"tie instance {i}: left out with its class {class_id}")
            continue
        matrix, stored_w = placement(record, "tie instance")
        lights, uid = unpack("<2i", record, 0xd0 if fmt.tie_ambient else 0x50)
        result.append({"index": i, "class_id": class_id, "matrix": matrix, "stored_w": stored_w,
                       "draw_distance": draw_distance, "occlusion_index": occlusion,
                       "directional_lights": lights, "uid": uid,
                       # One 5:5:5:1 ambient colour per light slot (LightTies' input).
                       "ambient": list(unpack("<64H", record, 0x50)) if fmt.tie_ambient else None})
    return result
