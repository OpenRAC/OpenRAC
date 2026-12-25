// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

function reflectionVolumeList(profile) {
  const {authored_volumes: volumes, global_probe: legacy} = profile.environment_probes ?? {};
  return Array.isArray(volumes) ? volumes : legacy ? [{bounds: "level", ...legacy}] : [];
}

function withReflectionVolumes(profile, volumes) {
  const settings = {...profile.environment_probes, authored_volumes: volumes};
  delete settings.global_probe;
  return {...profile, environment_probes: settings};
}

function createReflectionEditor(root, source, target, cameraPosition, redraw, framePoints, frameScene) {
  const panel = root.querySelector("[data-reflection-editor]");
  const node = name => panel.querySelector("[data-reflection-edit-" + name + "]");
  const files = createHintProfileFiles(target, reflectionVolumeList, withReflectionVolumes);
  const axes = ["X", "Y", "Z"];
  const fields = [["minimum", "Minimum"], ["maximum", "Maximum"], ["origin", "Capture"]];
  const status = node("status"), picker = node("select");
  let profile = source.version === 1 ? source : {version: 1};
  let volumes = structuredClone(reflectionVolumeList(profile));
  let index = 0;
  const current = () => volumes[index];
  const centre = v => v.minimum.map((lo, axis) => (lo + v.maximum[axis]) / 2);
  const point = value => Array.isArray(value) && value.length === 3
    && value.every(n => Number.isFinite(n) && Math.abs(n) <= 1e6);
  const valid = v => v && (v.origin == null || point(v.origin))
    && (v.bounds === "level" || (point(v.minimum) && point(v.maximum)
      && (v.origin ?? centre(v)).every((x, a) => v.minimum[a] < x && x < v.maximum[a])));
  const changed = () => profileListSignature(volumes)
    !== profileListSignature(reflectionVolumeList(profile));
  const corners = v => Array.from({length: 8}, (_, corner) =>
    v.minimum.map((lo, axis) => (corner & (1 << axis)) ? v.maximum[axis] : lo));
  const camera = () => cameraPosition()?.map(n => Number(n.toFixed(4)));
  const limit = () => Math.min(512, profile.environment_probes?.maximum_probes ?? 512);
  const levelCount = list => list.filter(v => v?.bounds === "level").length;

  function update() {
    const v = current();
    const legal = volumes.length <= limit() && levelCount(volumes) <= 1 && volumes.every(valid);
    node("selection").hidden = node("fields").hidden = !v;
    node("add").disabled = volumes.length >= limit();
    node("add-level").disabled = volumes.length >= limit() || levelCount(volumes) !== 0;
    node("frame").disabled = !v || !valid(v);
    node("frame").textContent = v?.bounds === "level" ? "Frame level" : "Frame volume";
    node("save").disabled = !files.folder || !legal;
    node("export").disabled = !legal;
    redraw();
  }

  function render(message) {
    picker.replaceChildren(...volumes.map((v, i) =>
      new Option(v.bounds === "level" ? "Whole level" : "Volume " + (i + 1), i)));
    picker.value = String(index);
    const v = current();
    const coordinates = node("coordinates");
    coordinates.replaceChildren();
    if (v) {
      for (const [key, label] of fields) {
        if (v.bounds === "level" && key !== "origin") continue;
        const row = document.createElement("div");
        row.className = "hint-spacing reflection-coordinates";
        for (const [axis, name] of axes.entries()) {
          const field = document.createElement("label");
          field.textContent = label + " " + name;
          const input = document.createElement("input");
          input.type = "number";
          input.min = -1e6;
          input.max = 1e6;
          input.step = "any";
          input.value = v[key]?.[axis] ?? "";
          if (key === "origin") input.placeholder = v.bounds === "level" ? "Auto" : String(centre(v)[axis]);
          input.dataset.reflectionCoordinate = key + "-" + axis;
          input.addEventListener("change", () => {
            if (key === "origin" && !v.origin)
              v.origin = v.bounds === "level" ? [NaN, NaN, NaN] : centre(v);
            v[key][axis] = input.valueAsNumber;
            if (key !== "origin" && !v.origin) {
              for (const [a, coord] of centre(v).entries()) {
                coordinates.querySelector('[data-reflection-coordinate="origin-' + a + '"]')
                  .placeholder = Number.isFinite(coord) ? String(coord) : "";
              }
            }
            status.textContent = valid(v) ? "" : "Enter ordered bounds and keep the capture inside.";
            update();
          });
          field.append(input);
          row.append(field);
        }
        coordinates.append(row);
      }
    }
    status.textContent = message ?? (profile.environment_probes?.enabled === false
      ? "Reflections are disabled in this profile." : "");
    update();
  }

  async function action(edit) {
    try { await edit(); }
    catch (error) { status.textContent = error.message; }
  }

  function load(latest) {
    const authored = latest.environment_probes?.authored_volumes;
    if (authored !== undefined && (!Array.isArray(authored) || levelCount(authored) > 1 || !authored.every(valid)))
      throw new Error("Reflection volumes need ordered bounds and an optional capture inside.");
    profile = latest;
    volumes = structuredClone(reflectionVolumeList(latest));
    index = 0;
    render("Level profile loaded.");
  }

  panel.addEventListener("toggle", redraw);
  picker.addEventListener("change", () => { index = Number(picker.value); render(); });
  node("add").addEventListener("click", () => {
    const origin = camera();
    if (!origin) { status.textContent = "Switch to Perspective to use the camera position."; return; }
    const v = {minimum: origin.map(x => x - 8), maximum: origin.map(x => x + 8)};
    if (!valid(v)) { status.textContent = "The default box would exceed the coordinate range."; return; }
    volumes.push(v);
    index = volumes.length - 1;
    render();
  });
  node("add-level").addEventListener("click", () => {
    volumes.push({bounds: "level"});
    index = volumes.length - 1;
    render();
  });
  node("frame").addEventListener("click", () => {
    if (current().bounds === "level") frameScene();
    else framePoints(corners(current()));
  });
  node("origin").addEventListener("click", () => {
    const origin = camera();
    if (!origin) { status.textContent = "Switch to Perspective to use the camera position."; return; }
    if (!valid({...current(), origin})) { status.textContent = "Move the camera inside the volume first."; return; }
    current().origin = origin;
    render();
  });
  node("centre").addEventListener("click", () => { delete current().origin; render(); });
  node("remove").addEventListener("click", () => {
    volumes.splice(index, 1);
    index = Math.max(0, Math.min(index, volumes.length - 1));
    render();
  });
  node("link").hidden = !files.available;
  node("save").hidden = !files.available;
  node("link").addEventListener("click", () => action(async () => {
    const latest = await files.link();
    if (!changed()) load(latest);
    else { status.textContent = "Level folder linked. Draft volumes are ready to save."; update(); }
  }));
  node("load").addEventListener("click", () => {
    if (changed() && !window.confirm("Discard unsaved reflection volumes and load the profile?")) return;
    if (files.folder) action(async () => load(await files.load()));
    else node("file").click();
  });
  node("file").addEventListener("change", () => action(async () => {
    const file = node("file").files[0];
    if (!file) return;
    try { load(parseHintProfile(await file.text())); }
    finally { node("file").value = ""; }
  }));
  node("save").addEventListener("click", () => action(async () => {
    profile = await files.save(structuredClone(volumes), profile);
    render("Saved reflection volumes to probe-bake.json. Rebake to capture them.");
  }));
  node("export").addEventListener("click", () => {
    const text = JSON.stringify(withReflectionVolumes(profile, volumes), null, 2) + "\n";
    const url = URL.createObjectURL(new Blob([text], {type: "application/json"}));
    const link = document.createElement("a");
    link.href = url;
    link.download = "probe-bake.json";
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  });
  render();
  if (files.available) action(async () => {
    const latest = await files.restore();
    if (latest && !changed()) load(latest);
    else update();
  });

  return {
    draw(ctx, project) {
      const v = current();
      if (panel.hidden || !panel.open || !valid(v) || v.bounds === "level") return;
      const points = corners(v).map(project);
      ctx.save();
      ctx.strokeStyle = ctx.fillStyle = "#ffd166";
      ctx.lineWidth = 2;
      ctx.beginPath();
      for (const [i, p] of points.entries()) {
        if (!p) continue;
        for (const bit of [1, 2, 4]) {
          const q = points[i | bit];
          if (!(i & bit) && q) { ctx.moveTo(p[0], p[1]); ctx.lineTo(q[0], q[1]); }
        }
      }
      ctx.stroke();
      const origin = project(v.origin ?? centre(v));
      if (origin) ctx.fillRect(origin[0] - 3, origin[1] - 3, 6, 6);
      ctx.restore();
    }
  };
}
