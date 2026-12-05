// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

function parseStructureHints(document, target) {
  const vector = point => Array.isArray(point) && point.length === 3 && point.every(Number.isFinite);
  const spacing = value => Number.isFinite(value) && value >= .1 && value <= 128;
  const index = value => Number.isSafeInteger(value) && value >= 0;
  if (document?.version !== 1 || !target ||
      ["game", "version", "level"].some(key => document.target?.[key] !== target[key]) ||
      !Array.isArray(document.hints) || document.hints.length > 128 ||
      document.hints.some(hint => !hint || typeof hint.name !== "string" ||
        !/^#[0-9a-f]{6}$/i.test(hint.colour) ||
        ["spacing", "interior_spacing", "exterior_spacing"].some(key => key in hint && !spacing(hint[key])) ||
        !Number.isFinite(hint.exterior_band) || hint.exterior_band < .1 || hint.exterior_band > 256 ||
        !Array.isArray(hint.picks) || hint.picks.length > 256 ||
        hint.picks.some(pick => !pick || !index(pick.piece_id) || !index(pick.triangle_index) ||
          ("triangle_fingerprint" in pick ? !index(pick.triangle_fingerprint) || pick.triangle_fingerprint > 0xffffffff :
            !Array.isArray(pick.triangle_vertices) || pick.triangle_vertices.length !== 3 ||
            !pick.triangle_vertices.every(vector))) ||
        !Array.isArray(hint.seeds) || hint.seeds.length > 256 ||
        hint.seeds.some(seed => !seed || !["interior", "exterior"].includes(seed.side) ||
          !vector(seed.position)))) {
    throw new Error("Choose a version 1 structure-hints.json for this level.");
  }
  return document.hints;
}

function createStructureEditor(root, source, placement, target, vertices, collision, camera, pickMode, draw, frame) {
  const node = name => root.querySelector("[data-structure-" + name + "]");
  const panel = node("editor"), status = node("status"), select = node("select");
  const colours = ["#43d9f3", "#ffb339", "#d79aff", "#8be279"];
  const fields = [["name", "name"], ["colour", "colour"], ["band", "exterior_band"],
    ["interior-spacing", "interior_spacing"], ["exterior-spacing", "exterior_spacing"]];
  const members = node("members");
  const storage = "openrac-structure-hints-v1:" + location.pathname;
  let hints = [], selected = 0, addingPieces = false;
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

  const triangleVertices = triangle => [0, 1, 2].map(c =>
    Array.from(vertices.subarray(triangle * 9 + c * 3, triangle * 9 + c * 3 + 3)));
  const coordinateBytes = new DataView(new ArrayBuffer(4));
  const triangleFingerprint = triangle => {
    let hash = 2166136261;
    for (let offset = triangle * 9; offset < triangle * 9 + 9; ++offset) {
      coordinateBytes.setFloat32(0, vertices[offset] || 0, true);
      for (let byte = 0; byte < 4; ++byte) {
        hash = Math.imul(hash ^ coordinateBytes.getUint8(byte), 16777619);
      }
    }
    return hash >>> 0;
  };
  const validPick = (pick, mesh) => mesh.trianglePieces[pick.triangle_index] === pick.piece_id &&
    ("triangle_fingerprint" in pick ? pick.triangle_fingerprint === triangleFingerprint(pick.triangle_index) :
      pick.triangle_vertices.flat().every((coordinate, offset) =>
        coordinate === vertices[pick.triangle_index * 9 + offset]));

  function resolvedPieces(hint) {
    if (!hint.picks.length) return [];
    const mesh = collision();
    return [...new Set(hint.picks.filter(pick => validPick(pick, mesh)).map(pick => pick.piece_id))];
  }

  function surface(cache, key, members) {
    let data = cache.get(key);
    if (!data) {
      const triangles = members().flatMap(id => collision().pieces[id].triangles);
      data = new Float32Array(triangles.length * 9);
      for (const [index, triangle] of triangles.entries()) {
        data.set(vertices.subarray(triangle * 9, triangle * 9 + 9), index * 9);
      }
      cache.set(key, data);
    }
    return data;
  }

  function persist(message) {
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
    node("frame").disabled = !resolved.length && !hint.seeds.length;
    const scrollTop = members.scrollTop;
    members.hidden = !ids.length;
    members.replaceChildren(...ids.map(id => {
      const row = document.createElement("div");
      const suffix = resolved.includes(id) ? "" : " (re-pick)";
      row.append("Piece " + id + suffix + " ", removeButton("Remove", () => {
        hint.picks = hint.picks.filter(pick => pick.piece_id !== id);
        surfaceData.delete(hint);
        persist("Removed piece " + id + ".");
      }));
      return row;
    }));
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
    persist("Select collision pieces in the viewport.");
    addingPieces = true;
    pickMode();
  });
  select.addEventListener("change", () => {
    selected = Number(select.value);
    members.scrollTop = 0;
    addingPieces = false;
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
    addingPieces = true;
    pickMode();
    status.textContent = "Click collision geometry to add a piece to the selected structure.";
  });
  node("show-probes").addEventListener("change", draw);
  node("frame").addEventListener("click", () => {
    const hint = hints[selected], ids = resolvedPieces(hint);
    const points = ids.flatMap(id => {
      const {minimum, maximum} = collision().pieces[id];
      return [minimum, maximum];
    });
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
      selected = 0;
      addingPieces = false;
      persist("Loaded structure hints.");
    } catch (error) { status.textContent = error.message; }
    input.value = "";
  });
  node("export").addEventListener("click", () => {
    const blob = new Blob([JSON.stringify(documentData(), null, 2) + "\n"], {type: "application/json"});
    const link = document.createElement("a");
    link.download = "structure-hints.json";
    link.href = URL.createObjectURL(blob);
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  });
  if (hints.length) panel.open = true;
  refresh();
  return {
    updateMode(gi) {
      panel.hidden = !gi;
      if (!gi) addingPieces = false;
      root.querySelector('[data-pick-target] option[value="structure"]').disabled = !gi;
    },
    pick(piece, triangle, hit) {
      if (panel.hidden || !hints[selected]) return;
      if (!addingPieces) {
        const group = hints.findIndex(hint => resolvedPieces(hint).includes(piece));
        if (group >= 0) {
          selected = group;
          refresh();
          draw();
        } else {
          status.textContent = "Use Pick pieces to add this surface to the selected structure.";
        }
        return;
      }
      const hint = hints[selected];
      if (hint.picks.some(value => value.triangle_index === triangle)) return;
      if (hint.picks.length >= 256) { status.textContent = "This structure has reached its pick limit."; return; }
      hint.picks.push({piece_id: piece, triangle_index: triangle,
                       hit_position: hit, triangle_vertices: triangleVertices(triangle)});
      surfaceData.delete(hint);
      persist("Picked collision piece " + piece + ".");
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
      return picked.filter(group => group.data.length).sort((a, b) => a.selected - b.selected);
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
