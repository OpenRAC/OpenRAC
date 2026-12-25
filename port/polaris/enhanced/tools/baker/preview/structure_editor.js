// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

const maxStructurePicks = 4096;

function parseStructureHints(document, target) {
  const vector = point => Array.isArray(point) && point.length === 3 && point.every(Number.isFinite);
  const spacing = value => Number.isFinite(value) && value >= .1 && value <= 128;
  const index = value => Number.isSafeInteger(value) && value >= 0;
  const trianglePick = pick => pick && index(pick.triangle_index) &&
    ("triangle_fingerprint" in pick ? index(pick.triangle_fingerprint) && pick.triangle_fingerprint <= 0xffffffff :
      Array.isArray(pick.triangle_vertices) && pick.triangle_vertices.length === 3 && pick.triangle_vertices.every(vector));
  const renderPick = pick => trianglePick(pick) && vector(pick.view) &&
    Array.isArray(pick.barycentric) && pick.barycentric.length === 2 &&
    pick.barycentric.every(value => Number.isFinite(value) && value >= 0 && value <= 1) &&
    pick.barycentric[0] + pick.barycentric[1] <= 1 + 1e-6;
  const pickList = (picks, valid) => Array.isArray(picks) && picks.length <= maxStructurePicks &&
    picks.every(valid);
  if (document?.version !== 1 || !target ||
      ["game", "version", "level"].some(key => document.target?.[key] !== target[key]) ||
      !Array.isArray(document.hints) || document.hints.length > 128 ||
      document.hints.some(hint => !hint || typeof hint.name !== "string" ||
        !/^#[0-9a-f]{6}$/i.test(hint.colour) ||
        ["spacing", "interior_spacing", "exterior_spacing"].some(key => key in hint && !spacing(hint[key])) ||
        !Number.isFinite(hint.exterior_band) || hint.exterior_band < .1 || hint.exterior_band > 256 ||
        !pickList(hint.picks, pick => trianglePick(pick) && index(pick.piece_id)) ||
        ("render_picks" in hint && !pickList(hint.render_picks, renderPick)) ||
        !Array.isArray(hint.seeds) || hint.seeds.length > 256 ||
        hint.seeds.some(seed => !seed || !["interior", "exterior"].includes(seed.side) ||
          !vector(seed.position)))) {
    throw new Error("Choose a version 1 structure-hints.json for this level.");
  }
  // Older downloads may still contain these options. Selection is always expanded now.
  return document.hints.map(({connected_render_surfaces, whole_render_objects, ...hint}) => hint);
}

function createStructureEditor(root, source, placement, target, vertices, collision, renderGeometry, camera, pickMode, draw, frame) {
  const node = name => root.querySelector("[data-structure-" + name + "]");
  const panel = node("editor"), status = node("status"), select = node("select");
  const colours = ["#43d9f3", "#ffb339", "#d79aff", "#8be279"];
  const fields = [["name", "name"], ["colour", "colour"], ["band", "exterior_band"],
    ["interior-spacing", "interior_spacing"], ["exterior-spacing", "exterior_spacing"]];
  const members = node("members");
  const storage = "openrac-structure-hints-v1:" + location.pathname;
  let hints = [], selected = 0, addingPieces = false;
  let hover = null;
  let painting = null;
  const surfaceData = new WeakMap();
  const contactData = new WeakMap();
  let showPlacement = false;
  const sourceSignature = profileListSignature(source?.hints ?? []);
  const documentData = () => ({version: 1, target, hints});
  try {
    if (source?.version) hints = parseStructureHints(source, target);
    const saved = localStorage.getItem(storage);
    if (saved) hints = parseStructureHints(JSON.parse(saved), target);
  } catch (error) { status.textContent = error.message; }

  const coordinateBytes = new DataView(new ArrayBuffer(4));
  const triangleFingerprint = (triangle, geometry = vertices) => {
    let hash = 2166136261;
    for (let offset = triangle * 9; offset < triangle * 9 + 9; ++offset) {
      coordinateBytes.setFloat32(0, geometry[offset] || 0, true);
      for (let byte = 0; byte < 4; ++byte) {
        hash = Math.imul(hash ^ coordinateBytes.getUint8(byte), 16777619);
      }
    }
    return hash >>> 0;
  };
  function compactPick(pick) {
    const {triangle_vertices, hit_position, ...fields} = pick;
    if (triangle_vertices) fields.triangle_fingerprint = triangleFingerprint(0, triangle_vertices.flat());
    return fields;
  }
  const triangleMatches = (pick, geometry) =>
    "triangle_fingerprint" in pick ? pick.triangle_fingerprint === triangleFingerprint(pick.triangle_index, geometry) :
      pick.triangle_vertices.flat().every((coordinate, offset) =>
        coordinate === geometry[pick.triangle_index * 9 + offset]);
  const validPick = (pick, mesh) => mesh.trianglePieces[pick.triangle_index] === pick.piece_id &&
    triangleMatches(pick, vertices);

  function resolvedPieces(hint) {
    if (!hint.picks.length) return [];
    const mesh = collision();
    return [...new Set(hint.picks.filter(pick => validPick(pick, mesh)).map(pick => pick.piece_id))];
  }

  function renderPrimitive(triangle) {
    const {ends, objects} = renderGeometry();
    const index = ends.findIndex(end => triangle < end);
    if (index < 0) return null;
    const [first, end] = objects[index];
    return {first, end};
  }

  function resolvedRender(pick) {
    const range = renderPrimitive(pick.triangle_index);
    if (!range) return null;
    return triangleMatches(pick, renderGeometry().vertices) ? range : null;
  }

  // Each seed is represented by the connected components of its scenery object or terrain patch.
  function renderComponentSets(hint) {
    const picks = hint.render_picks ?? [];
    if (!picks.length) return [];
    const {components} = renderGeometry();
    const cache = new Map();
    return picks.map(pick => {
      const range = resolvedRender(pick);
      if (!range) return null;
      let set = cache.get(range.first);
      if (!set) {
        set = new Set();
        for (let i = range.first; i < range.end; ++i) set.add(components[i]);
        cache.set(range.first, set);
      }
      return set;
    });
  }

  function renderRanges(hint) {
    return componentRanges(componentUnion(renderComponentSets(hint)));
  }

  function componentUnion(sets) {
    const connected = new Set();
    for (const set of sets) if (set) for (const component of set) connected.add(component);
    return connected;
  }

  function componentRanges(connected) {
    if (!connected.size) return [];
    const {components} = renderGeometry();
    const ranges = [];
    for (let i = 0; i < components.length; ++i) {
      if (!connected.has(components[i])) continue;
      const last = ranges.at(-1);
      if (last?.end === i) last.end++;
      else ranges.push({first: i, end: i + 1});
    }
    return ranges;
  }

  function packRender(ranges) {
    const geometry = renderGeometry().vertices;
    const data = new Float32Array(ranges.reduce((count, range) => count + range.end - range.first, 0) * 9);
    let at = 0;
    for (const {first, end} of ranges) {
      data.set(geometry.subarray(first * 9, end * 9), at);
      at += (end - first) * 9;
    }
    return data;
  }

  function clearHover() {
    if (!hover) return;
    hover = null;
    draw();
  }

  function showHover(key, data, remove) {
    if (!data.length) { clearHover(); return; }
    hover = {key, data, colour: remove ? [1, .22, .28] : [.35, 1, .35], selected: true};
    draw();
  }

  function renderPick(hit, ray) {
    return {triangle_index: hit.triangle, triangle_fingerprint: triangleFingerprint(hit.triangle, renderGeometry().vertices),
      barycentric: hit.barycentric, view: ray.map(component => -component)};
  }

  function addRenderPick(hint, hit, ray, components, range = renderPrimitive(hit.triangle)) {
    if (!range) return false;
    const geometry = renderGeometry().components;
    const additional = new Set();
    for (let i = range.first; i < range.end; ++i) {
      if (!components.has(geometry[i])) additional.add(geometry[i]);
    }
    if (!additional.size) return false;
    const picks = hint.render_picks ??= [];
    if (picks.length >= maxStructurePicks) {
      status.textContent = "This structure has reached its render pick limit.";
      return false;
    }
    picks.push(renderPick(hit, ray));
    for (const component of additional) components.add(component);
    return true;
  }

  function addCollisionPick(hint, piece, triangle, pieces) {
    if (pieces.has(piece)) return false;
    if (hint.picks.length >= maxStructurePicks) {
      status.textContent = "This structure has reached its pick limit.";
      return false;
    }
    hint.picks.push({piece_id: piece, triangle_index: triangle, triangle_fingerprint: triangleFingerprint(triangle)});
    pieces.add(piece);
    return true;
  }

  function painted() {
    painting.count++;
    surfaceData.delete(painting.hint);
    draw();
  }

  // Greedily retain seeds covering the most remaining components. Keep their original order
  // and retain stale picks so the editor still asks the author to reselect them.
  function compactRenderPicks(hint) {
    const picks = hint.render_picks;
    if (!picks?.length) return;
    const sets = renderComponentSets(hint);
    const remaining = new Set();
    const kept = new Set();
    for (const [index, set] of sets.entries()) {
      if (!set) kept.add(index);
      else for (const component of set) remaining.add(component);
    }
    while (remaining.size) {
      let best = -1, most = 0;
      for (const [index, set] of sets.entries()) {
        if (!set) continue;
        let count = 0;
        for (const component of set) count += Number(remaining.has(component));
        if (count > most) { best = index; most = count; }
      }
      kept.add(best);
      for (const component of sets[best]) remaining.delete(component);
    }
    hint.render_picks = picks.filter((_, index) => kept.has(index));
    surfaceData.delete(hint);
  }

  function surface(cache, key, members) {
    let data = cache.get(key);
    if (!data) {
      const triangles = members().flatMap(id => collision().pieces[id].triangles);
      const patches = renderRanges(key);
      const renderCount = patches.reduce((count, {first, end}) => count + end - first, 0);
      data = new Float32Array((triangles.length + renderCount) * 9);
      for (const [index, triangle] of triangles.entries()) {
        data.set(vertices.subarray(triangle * 9, triangle * 9 + 9), index * 9);
      }
      let at = triangles.length * 9;
      for (const {first, end} of patches) {
        data.set(renderGeometry().vertices.subarray(first * 9, end * 9), at);
        at += (end - first) * 9;
      }
      cache.set(key, data);
    }
    return data;
  }

  function persist(message) {
    hover = null;
    status.textContent = message;
    try { localStorage.setItem(storage, JSON.stringify(documentData())); } catch {}
    refresh();
    draw();
  }

  function removeButton(label, action) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = label;
    button.addEventListener("click", action);
    return button;
  }

  function refresh() {
    const hint = hints[selected];
    node("list").hidden = node("fields").hidden = !hint;
    node("add").disabled = hints.length >= 128;
    node("export").disabled = !target;
    node("pick").setAttribute("aria-pressed", String(addingPieces));
    node("pick").textContent = addingPieces ? "Editing selection" : "Edit selection";
    node("pick-help").hidden = !addingPieces;
    select.replaceChildren(...hints.map((value, index) => new Option(value.name, index)));
    select.value = String(selected);
    if (!hint) return;
    showPlacement = Array.isArray(placement.groups) && profileListSignature(hints) === sourceSignature;
    const plan = showPlacement ? placement.groups[selected] : null;
    const placementLabel = node("placement");
    const coverage = plan ? (placement.coverage ?? []).filter(value => value.group === selected) : [];
    const fittedBoxes = plan?.interior_fit && plan?.exterior_fit
      ? " Watershed fitted " + (plan.interior_fit.boxes.length + plan.exterior_fit.boxes.length) + " boxes."
      : "";
    placementLabel.textContent = plan
      ? plan.contacts.length + " direct-contact pieces (coral). " +
        plan.interior_probes.length + " interior and " + plan.exterior_probes.length + " exterior positions." + fittedBoxes +
        coverage.map(value => " " + value.side + ": " + value.covered + "/" + value.samples +
          " surfaces supported.").join("")
      : hint.render_picks?.length
        ? hint.render_picks.length.toLocaleString() + " render selection seeds cover " +
          renderRanges(hint).reduce((count, range) => count + range.end - range.first, 0).toLocaleString() +
          " triangles. Free probes cover the picked side."
        : "Run the structure-placement preview to check seeds and contacts.";
    node("show-probes").disabled = !plan;
    const legacySpacing = hint.spacing ?? 8;
    node("interior-spacing").placeholder = String(.75 * Math.max(.5, Math.min(4, legacySpacing * .5)));
    node("exterior-spacing").placeholder = String(legacySpacing);
    for (const [field, property] of fields) {
      node(field).value = hint[property] ?? "";
    }
    const ids = [...new Set(hint.picks.map(pick => pick.piece_id))];
    const resolved = resolvedPieces(hint);
    const renderPicks = hint.render_picks ?? [];
    node("frame").disabled = !resolved.length && !hint.seeds.length && !renderPicks.some(resolvedRender);
    const scrollTop = members.scrollTop;
    node("member-list").hidden = !ids.length && !renderPicks.length;
    node("members-summary").textContent = "Selections (" + (ids.length + renderPicks.length).toLocaleString() + ")";
    const collisionRows = ids.map(id => {
      const row = document.createElement("div");
      const suffix = resolved.includes(id) ? "" : " (re-pick)";
      row.append("Piece " + id + suffix + " ", removeButton("Remove", () => {
        hint.picks = hint.picks.filter(pick => pick.piece_id !== id);
        surfaceData.delete(hint);
        persist("Removed piece " + id + ".");
      }));
      return row;
    });
    const renderRows = renderPicks.map((pick, index) => {
      const row = document.createElement("div");
      const suffix = resolvedRender(pick) ? "" : " (re-pick in a render geometry preview)";
      row.append("Render selection seed " + (index + 1) + suffix + " ", removeButton("Remove", () => {
        renderPicks.splice(index, 1);
        surfaceData.delete(hint);
        persist("Removed render surface.");
      }));
      return row;
    });
    members.replaceChildren(...collisionRows, ...renderRows);
    members.scrollTop = scrollTop;
    node("seeds").replaceChildren(...hint.seeds.map((seed, index) => {
      const row = document.createElement("fieldset");
      const legend = document.createElement("legend");
      legend.textContent = seed.side === "interior" ? "Interior seed" : "Exterior seed";
      const coords = document.createElement("div");
      coords.className = "hint-coordinates";
      for (const [axis, value] of seed.position.entries()) {
        const label = document.createElement("label");
        const input = document.createElement("input");
        input.type = "number";
        input.step = "any";
        input.value = value;
        input.addEventListener("change", () => {
          if (Number.isFinite(input.valueAsNumber)) seed.position[axis] = input.valueAsNumber;
          persist("Seed updated.");
        });
        label.append("XYZ"[axis], input);
        coords.append(label);
      }
      row.append(legend, coords, removeButton("Remove seed", () => {
        hint.seeds.splice(index, 1);
        persist("Removed seed.");
      }));
      if (plan?.seeds[index]?.issue) {
        const issue = document.createElement("p");
        issue.textContent = plan.seeds[index].issue;
        row.append(issue);
      }
      return row;
    }));
  }

  node("add").addEventListener("click", () => {
    if (hints.length >= 128) return;
    hints.push({name: "Structure " + (hints.length + 1), colour: colours[hints.length % colours.length],
                exterior_band: 12, picks: [], seeds: []});
    selected = hints.length - 1;
    addingPieces = true;
    persist("Select geometry in the viewport.");
    pickMode();
  });
  select.addEventListener("change", () => {
    selected = Number(select.value);
    members.scrollTop = 0;
    addingPieces = false;
    hover = null;
    refresh();
    draw();
  });
  for (const [field, property] of fields) {
    node(field).addEventListener("change", () => {
      const input = node(field);
      if (input.type !== "number") hints[selected][property] = input.value.trim() || "Structure";
      else if (input.validity.badInput || !input.validity.valid) {
        status.textContent = "Enter a value between " + input.min + " and " + input.max + ".";
        return;
      } else if (input.value === "" && field.endsWith("-spacing")) {
        delete hints[selected][property];
      } else if (input.value !== "") {
        hints[selected][property] = input.valueAsNumber;
      }
      persist("Structure updated.");
    });
  }
  node("pick").addEventListener("click", () => {
    addingPieces = !addingPieces;
    hover = null;
    if (addingPieces) pickMode();
    status.textContent = addingPieces ? "Editing the selected structure." : "Selection editing finished.";
    refresh();
    draw();
  });
  node("show-probes").addEventListener("change", draw);
  node("frame").addEventListener("click", () => {
    const hint = hints[selected], ids = resolvedPieces(hint);
    const points = ids.flatMap(id => {
      const {minimum, maximum} = collision().pieces[id];
      return [minimum, maximum];
    });
    for (const range of renderRanges(hint)) {
      const verts = renderGeometry().vertices;
      const minimum = [Infinity, Infinity, Infinity], maximum = [-Infinity, -Infinity, -Infinity];
      for (let i = range.first * 9; i < range.end * 9; ++i) {
        const axis = i % 3;
        minimum[axis] = Math.min(minimum[axis], verts[i]);
        maximum[axis] = Math.max(maximum[axis], verts[i]);
      }
      points.push(minimum, maximum);
    }
    frame([...points, ...hint.seeds.map(seed => seed.position)]);
  });
  for (const button of panel.querySelectorAll("[data-structure-seed]")) {
    button.addEventListener("click", () => {
      const position = camera(), hint = hints[selected];
      if (!position) { status.textContent = "Switch to Perspective and fly to a seed position."; return; }
      if (hint.seeds.length >= 256) { status.textContent = "This structure has reached its seed limit."; return; }
      hint.seeds.push({side: button.dataset.structureSeed, position});
      persist("Added seed at the camera position.");
    });
  }
  node("remove").addEventListener("click", () => {
    hints.splice(selected, 1);
    selected = Math.max(0, selected - 1);
    addingPieces = false;
    persist("Removed structure.");
  });
  node("import").addEventListener("click", () => node("file").click());
  node("file").addEventListener("change", async () => {
    const input = node("file"), file = input.files[0];
    if (!file) return;
    try {
      if (file.size > 8 * 1024 * 1024) throw new Error("Structure hints cannot exceed 8 MiB.");
      hints = parseStructureHints(JSON.parse(await file.text()), target);
      hints.forEach(compactRenderPicks);
      selected = 0;
      addingPieces = false;
      persist("Loaded structure hints.");
    } catch (error) { status.textContent = error.message; }
    input.value = "";
  });
  node("export").addEventListener("click", () => {
    hints.forEach(compactRenderPicks);
    refresh();
    draw();
    const compact = documentData();
    compact.hints = hints.map(hint => ({...hint, picks: hint.picks.map(compactPick),
      ...(hint.render_picks ? {render_picks: hint.render_picks.map(compactPick)} : {})}));
    const blob = new Blob([JSON.stringify(compact, null, 2) + "\n"], {type: "application/json"});
    const link = document.createElement("a");
    link.download = "structure-hints.json";
    link.href = URL.createObjectURL(blob);
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  });
  hints.forEach(compactRenderPicks);
  if (hints.length) panel.open = true;
  refresh();
  return {
    updateMode(gi) {
      panel.hidden = !gi;
      if (!gi) { addingPieces = false; hover = null; refresh(); }
      root.querySelector('[data-pick-target] option[value="structure"]').disabled = !gi;
    },
    canPreview(remove) {
      return !panel.hidden && panel.open && !!hints[selected] && (addingPieces || remove);
    },
    beginPaint() {
      const hint = hints[selected];
      if (panel.hidden || !panel.open || !addingPieces || !hint) return false;
      painting = {hint, components: componentUnion(renderComponentSets(hint)),
        pieces: new Set(resolvedPieces(hint)), visited: new Set(), count: 0};
      clearHover();
      return true;
    },
    paintRender(hit, ray) {
      if (!painting) return;
      const range = renderPrimitive(hit.triangle);
      if (!range || painting.visited.has(range.first)) return;
      painting.visited.add(range.first);
      if (addRenderPick(painting.hint, hit, ray, painting.components, range)) painted();
    },
    paintCollision(piece, triangle) {
      if (painting && addCollisionPick(painting.hint, piece, triangle, painting.pieces)) painted();
    },
    endPaint() {
      const stroke = painting;
      painting = null;
      if (!stroke?.count) return;
      compactRenderPicks(stroke.hint);
      persist("Painted " + stroke.count.toLocaleString() + " selection" + (stroke.count === 1 ? "." : "s."));
    },
    clearHover,
    previewCollision(piece, remove) {
      const hint = hints[selected];
      if (!hint) { clearHover(); return; }
      const selectedPiece = resolvedPieces(hint).includes(piece);
      if (selectedPiece !== remove) { clearHover(); return; }
      const key = `${selected}:collision:${piece}:${remove}`;
      if (hover?.key === key) return;
      const triangles = collision().pieces[piece].triangles;
      const data = new Float32Array(triangles.length * 9);
      for (const [index, triangle] of triangles.entries()) {
        data.set(vertices.subarray(triangle * 9, triangle * 9 + 9), index * 9);
      }
      showHover(key, data, remove);
    },
    previewRender(hit, remove) {
      const hint = hints[selected], range = renderPrimitive(hit.triangle);
      if (!hint || !range) { clearHover(); return; }
      const {components} = renderGeometry();
      const component = components[hit.triangle];
      const key = `${selected}:render:${remove ? component : range.first}:${remove}`;
      if (hover?.key === key) return;
      const sets = renderComponentSets(hint), selectedComponents = componentUnion(sets);
      const difference = new Set();
      if (remove) {
        if (!selectedComponents.has(component)) { clearHover(); return; }
        const retained = componentUnion(sets.filter(set => !set?.has(component)));
        for (const value of selectedComponents) if (!retained.has(value)) difference.add(value);
      } else {
        for (let i = range.first; i < range.end; ++i) {
          if (!selectedComponents.has(components[i])) difference.add(components[i]);
        }
      }
      showHover(key, packRender(componentRanges(difference)), remove);
    },
    pick(piece, triangle, hit, remove = false) {
      if (panel.hidden || !hints[selected]) return;
      if (remove) {
        const hint = hints[selected];
        const picks = hint.picks.filter(pick => pick.piece_id !== piece);
        if (picks.length !== hint.picks.length) {
          hint.picks = picks;
          surfaceData.delete(hint);
          persist("Removed collision piece " + piece + ".");
        }
        return;
      }
      if (!addingPieces) {
        const group = hints.findIndex(hint => resolvedPieces(hint).includes(piece));
        if (group >= 0) {
          selected = group;
          hover = null;
          refresh();
          draw();
        } else {
          status.textContent = "Use Edit selection to add geometry.";
        }
        return;
      }
      const hint = hints[selected];
      if (!addCollisionPick(hint, piece, triangle, new Set(resolvedPieces(hint)))) return;
      surfaceData.delete(hint);
      persist("Picked collision piece " + piece + ".");
    },
    pickRender(hit, ray, remove = false) {
      if (panel.hidden || !hints[selected]) return;
      const range = renderPrimitive(hit.triangle);
      if (!range) return;
      if (remove) {
        const hint = hints[selected];
        const sets = renderComponentSets(hint);
        const component = renderGeometry().components[hit.triangle];
        const picks = (hint.render_picks ?? []).filter((_, index) => !sets[index]?.has(component));
        if (picks.length !== (hint.render_picks ?? []).length) {
          hint.render_picks = picks;
          compactRenderPicks(hint);
          surfaceData.delete(hint);
          persist("Removed render selection.");
        }
        return;
      }
      const includes = hint => renderRanges(hint).some(patch =>
        hit.triangle >= patch.first && hit.triangle < patch.end);
      if (!addingPieces) {
        const group = hints.findIndex(includes);
        if (group >= 0) {
          selected = group;
          hover = null;
          refresh();
          draw();
        } else {
          status.textContent = "Use Edit selection to add geometry.";
        }
        return;
      }
      const hint = hints[selected];
      if (!addRenderPick(hint, hit, ray, componentUnion(renderComponentSets(hint)))) return;
      compactRenderPicks(hint);
      persist("Picked render surface for free probe placement.");
    },
    surfaces() {
      if (panel.hidden || !panel.open) return null;
      const picked = hints.map((hint, index) => ({
        data: surface(surfaceData, hint, () => resolvedPieces(hint)),
        colour: [1, 3, 5].map(offset => parseInt(hint.colour.slice(offset, offset + 2), 16) / 255),
        selected: index === selected
      }));
      if (showPlacement && placement.groups[selected]) {
        const group = placement.groups[selected];
        picked.push({data: surface(contactData, group, () => group.contacts.map(contact => contact.piece)),
                     colour: [1, .37, .3], selected: true});
      }
      const visible = picked.filter(group => group.data.length).sort((a, b) => a.selected - b.selected);
      if (hover) visible.push(hover);
      return visible;
    },
    draw(ctx, project) {
      if (panel.hidden || !panel.open) return;
      ctx.save();
      for (const [index, hint] of hints.entries()) {
        ctx.fillStyle = hint.colour;
        ctx.globalAlpha = index === selected ? .78 : .38;
        for (const [seedIndex, seed] of hint.seeds.entries()) {
          const point = project(seed.position);
          if (!point) continue;
          const [x, y] = point;
          ctx.fillStyle = showPlacement && placement.groups[index]?.seeds[seedIndex]?.issue
            ? "#ff5353" : hint.colour;
          ctx.beginPath();
          if (seed.side === "interior") ctx.arc(x, y, 5, 0, Math.PI * 2);
          else {
            ctx.moveTo(x, y - 6); ctx.lineTo(x + 6, y); ctx.lineTo(x, y + 6);
            ctx.lineTo(x - 6, y); ctx.closePath();
          }
          ctx.fill();
        }
      }
      const plan = showPlacement && node("show-probes").checked ? placement.groups[selected] : null;
      if (plan) {
        const misses = (placement.coverage ?? []).filter(value => value.group === selected)
          .flatMap(value => value.misses ?? []);
        for (const [fit, colour] of [[plan.interior_fit, "#43d9f3"], [plan.exterior_fit, "#8be279"]]) {
          ctx.globalAlpha = .45;
          ctx.strokeStyle = colour;
          ctx.beginPath();
          for (const box of fit?.boxes ?? []) {
            if (!box.probes) continue;
            const corners = box.corners.map(project);
            for (let i = 0; i < corners.length; i++) {
              if (!corners[i]) continue;
              for (const bit of [1, 2, 4]) {
                if ((i & bit) || !corners[i | bit]) continue;
                ctx.moveTo(...corners[i]);
                ctx.lineTo(...corners[i | bit]);
              }
            }
          }
          ctx.stroke();
        }
        for (const [points, colour, size] of [[plan.interior_probes, "#43d9f3", 3],
          [plan.exterior_probes, "#8be279", 3], [misses, "#ff5353", 5]]) {
          ctx.fillStyle = colour;
          ctx.globalAlpha = .75;
          const stride = Math.max(1, Math.ceil(points.length / 2500));
          for (let i = 0; i < points.length; i += stride) {
            const point = project(points[i]);
            if (point) ctx.fillRect(point[0]-size/2, point[1]-size/2, size, size);
          }
        }
      }
      ctx.restore();
    }
  };
}
