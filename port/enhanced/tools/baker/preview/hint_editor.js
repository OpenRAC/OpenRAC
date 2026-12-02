// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

function drawHintProbes(ctx, project, fit) {
  const probe = fit.minimum.slice();
  const [nx, ny, nz] = fit.dimensions;
  const {clientWidth, clientHeight} = ctx.canvas;
  const radius = 2.25;
  ctx.save();
  ctx.fillStyle = "#ffba52";
  ctx.strokeStyle = "#49321c";
  ctx.lineWidth = .75;
  ctx.beginPath();
  for (let z = 0; z < nz; ++z) {
    probe[2] = fit.minimum[2] + z * fit.spacing[2];
    for (let y = 0; y < ny; ++y) {
      probe[1] = fit.minimum[1] + y * fit.spacing[1];
      for (let x = 0; x < nx; ++x) {
        probe[0] = fit.minimum[0] + x * fit.spacing[0];
        const point = project(probe);
        if (!point || point[0] < -radius || point[0] > clientWidth + radius
          || point[1] < -radius || point[1] > clientHeight + radius) continue;
        ctx.moveTo(point[0] + radius, point[1]);
        ctx.arc(point[0], point[1], radius, 0, 2 * Math.PI);
      }
    }
  }
  ctx.fill();
  ctx.stroke();
  ctx.restore();
}

function hintFitCorners(fit) {
  return Array.from({length: 8}, (_, i) =>
    fit.minimum.map((value, axis) => i & (1 << axis) ? fit.maximum[axis] : value)
  );
}

function createGiHintEditor(root, initialProfile, profileTarget, bakedReport, collision, redraw, framePoints) {
  const panel = root.querySelector("[data-gi-hint-editor]");
  const control = name => panel.querySelector("[data-hint-" + name + "]");
  const fields = control("fields"), picker = control("select"), status = control("status");
  const coverage = control("coverage"), download = control("export");
  const files = createHintProfileFiles(profileTarget);
  let profileBusy = false;
  const endpoints = [...panel.querySelectorAll("[data-hint-endpoint]")];
  const spacing = [...panel.querySelectorAll("[data-hint-spacing]")];
  const pickButtons = [...panel.querySelectorAll("[data-hint-pick]")];
  const moveButtons = [...panel.querySelectorAll("[data-hint-move]")];
  let profile = {version: 1, ...initialProfile};
  let hints = Array.isArray(profile.regions?.coverage_hints) ? structuredClone(profile.regions.coverage_hints) : [];
  let selected = hints.length ? 0 : -1, pendingPick = "", fit = null;
  let fitWorker = null;
  let activeEndpoint = "start", handles = [], markers = {}, moving = null;
  const current = () => hints[selected];
  const draftChanged = () => coverageHintSignature(hints) !== coverageHintSignature(coverageHintList(profile));
  const report = () => bakedReport.hints?.find(entry => {
    const hint = current(), source = entry.request;
    return entry.index === selected && hint && source
      && JSON.stringify([hint.start, hint.end, hint.horizontal_spacing, hint.vertical_spacing])
        === JSON.stringify([source.start, source.end, source.horizontal_spacing, source.vertical_spacing]);
  });

  function setPick(which) {
    pendingPick = which;
    for (const button of pickButtons) {
      button.setAttribute("aria-pressed", String(button.dataset.hintPick === which));
    }
  }
  function syncMoveButtons() {
    for (const button of moveButtons) {
      const endpoint = button.dataset.hintMove;
      button.disabled = !validHintPoint(current()?.[endpoint]);
      button.setAttribute("aria-pressed", String(!button.disabled && endpoint === activeEndpoint && !pendingPick));
    }
  }
  function selectEndpoint(endpoint) {
    activeEndpoint = endpoint;
    setPick("");
    syncMoveButtons();
    redraw();
  }
  function syncEndpointFields() {
    for (const endpoint of endpoints) {
      const point = current()?.[endpoint.dataset.hintEndpoint];
      [...endpoint.querySelectorAll("input")].forEach((input, i) => {
        input.value = Number.isFinite(point?.[i]) ? point[i] : "";
      });
    }
  }
  function updateCoverage() {
    const result = report();
    const misses = result?.missed ?? 0;
    coverage.textContent = result?.issue ? "Bake: " + result.issue
      : result?.samples ? "Bake: " + (result.samples - misses) + "/" + result.samples + " samples covered."
      : "";
    download.disabled = profile.version !== 1 || hints.some(hint => !validGiHint(hint));
    control("save").disabled = profileBusy || download.disabled || !draftChanged();
    control("preview").disabled = !!fitWorker || !validGiHint(current());
    control("frame").hidden = !fit?.minimum;
    syncMoveButtons();
  }
  function setProfile(value, message) {
    profile = value;
    hints = structuredClone(coverageHintList(profile));
    selected = hints.length ? 0 : -1;
    showSelection(message);
  }
  async function loadProfile(read) {
    const before = coverageHintSignature(hints);
    const value = await read();
    if (before !== coverageHintSignature(hints)) {
      throw new Error("Hints were edited while loading. Your draft was kept.");
    }
    setProfile(value, "Profile loaded.");
  }
  function syncProfileControls() {
    const folder = files.folder;
    const location = control("profile-location");
    control("link").hidden = !files.available;
    control("link").disabled = profileBusy;
    control("link").textContent = folder ? "Change level folder" : "Link level folder";
    control("import").disabled = profileBusy;
    control("save").hidden = !folder;
    location.hidden = !folder;
    if (folder) location.textContent = folder.name + "/probe-bake.json";
    updateCoverage();
  }
  async function profileAction(action) {
    profileBusy = true;
    syncProfileControls();
    try {
      await action();
    } catch (error) {
      if (error.name !== "AbortError") status.textContent = error.message;
    } finally {
      profileBusy = false;
      syncProfileControls();
    }
  }
  function clearFit() {
    fitWorker?.terminate();
    fitWorker = null;
    fit = null;
  }
  function showSelection(message = "") {
    picker.replaceChildren(...hints.map((_, i) => new Option("Hint " + (i + 1), String(i))));
    picker.value = String(selected);
    control("list").hidden = fields.hidden = !current();
    syncEndpointFields();
    for (const input of spacing) input.value = current()?.[input.dataset.hintSpacing] ?? "";
    clearFit();
    setPick("");
    status.textContent = message;
    updateCoverage();
    redraw();
  }
  function refreshDraft() {
    clearFit();
    status.textContent = "";
    updateCoverage();
    redraw();
  }
  for (const endpoint of endpoints) {
    endpoint.addEventListener("input", () => {
      current()[endpoint.dataset.hintEndpoint] = [...endpoint.querySelectorAll("input")].map(input => input.valueAsNumber);
      activeEndpoint = endpoint.dataset.hintEndpoint;
      refreshDraft();
    });
  }
  for (const input of spacing) {
    input.addEventListener("input", () => {
      current()[input.dataset.hintSpacing] = input.valueAsNumber;
      refreshDraft();
    });
  }
  for (const button of pickButtons) {
    button.addEventListener("click", () => {
      const which = pendingPick === button.dataset.hintPick ? "" : button.dataset.hintPick;
      setPick(which);
      syncMoveButtons();
      redraw();
      status.textContent = which ? "Click the viewport. In top view, enter Z first to pick in that plane." : "";
    });
  }
  for (const button of moveButtons) {
    button.addEventListener("click", () => {
      selectEndpoint(button.dataset.hintMove);
      status.textContent = "Drag an arrow to move on one axis or a square to move in a plane.";
    });
  }
  picker.addEventListener("change", () => { selected = Number(picker.value); showSelection(); });
  control("add").addEventListener("click", () => {
    const step = profile.dense_spacing;
    hints.push({start: [], end: [], horizontal_spacing: step?.[0] ?? 2, vertical_spacing: step?.[2] ?? 2});
    selected = hints.length - 1;
    showSelection();
  });
  control("remove").addEventListener("click", () => {
    hints.splice(selected, 1);
    selected = Math.min(selected, hints.length - 1);
    showSelection();
  });
  control("preview").addEventListener("click", () => {
    clearFit();
    const finish = result => {
      clearFit();
      fit = result;
      status.textContent = fit.issue ?? fit.count.toLocaleString() + " probes in the inferred grid."
        + (fit.inferredWalls ? " Small wall openings were bridged." : "")
        + " Bake to check coverage.";
      updateCoverage();
      redraw();
    };
    try {
      const worker = createHintFitWorker();
      fitWorker = worker;
      worker.onmessage = event => {
        if (fitWorker === worker) finish(event.data);
      };
      worker.onerror = () => {
        if (fitWorker === worker) finish({issue: "The browser could not run the fit preview."});
      };
      worker.postMessage({...collision, hint: current(), maxProbes: profile.regions?.max_probes ?? 4096});
      status.textContent = "Fitting probe grid…";
    } catch {
      finish({issue: "The browser could not run the fit preview."});
    }
    updateCoverage();
    redraw();
  });
  control("frame").addEventListener("click", () => framePoints(hintFitCorners(fit)));
  control("link").addEventListener("click", () => profileAction(async () => {
    const latest = await files.link();
    if (!draftChanged()) {
      setProfile(latest, "Level profile loaded.");
    } else {
      status.textContent = "Level folder linked. Your hint edits are ready to save.";
    }
  }));
  control("import").addEventListener("click", () => {
    if (draftChanged() && !window.confirm("Load a profile and discard unsaved hint edits?")) return;
    if (files.folder) {
      profileAction(() => loadProfile(() => files.load()));
    } else {
      control("file").click();
    }
  });
  control("file").addEventListener("change", async () => {
    try {
      const file = control("file").files[0];
      if (!file) return;
      await loadProfile(async () => parseHintProfile(await file.text()));
    } catch (error) {
      status.textContent = error.message;
    } finally {
      control("file").value = "";
    }
  });
  control("save").addEventListener("click", () => profileAction(async () => {
    profile = await files.save(structuredClone(hints), profile);
    status.textContent = "Hints saved to probe-bake.json.";
  }));
  download.addEventListener("click", () => {
    const data = withCoverageHints(profile, hints);
    const url = URL.createObjectURL(new Blob([JSON.stringify(data, null, 2) + "\n"], {type: "application/json"}));
    const link = document.createElement("a");
    link.href = url;
    link.download = "probe-bake.json";
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  });

  showSelection();
  if (files.available) {
    profileAction(async () => {
      const saved = await files.restore();
      if (saved && !draftChanged()) setProfile(saved, "Level profile loaded.");
      else if (files.folder && !saved) status.textContent = "Use Load profile to restore folder access.";
    });
  }
  return {
    hasPreviewProbes() {
      return Boolean(fit?.minimum);
    },
    updateMode(active) {
      panel.hidden = !active;
      if (!active) {
        setPick("");
        syncMoveButtons();
      }
    },
    beginMove(x, y, ray) {
      if (panel.hidden || !panel.open || pendingPick || !current()) return false;
      const handle = hintHandleAt(handles, x, y);
      if (handle) {
        const point = [...current()[activeEndpoint]];
        const start = hintMovePosition(point, handle, ray);
        if (start) {
          moving = {point, handle, start};
          redraw();
          return true;
        }
      }
      const marker = Object.keys(markers).find(name => {
        const point = markers[name];
        return point && Math.hypot(x - point[0], y - point[1]) <= 7;
      });
      if (!marker) return false;
      selectEndpoint(marker);
      return true;
    },
    move(ray) {
      if (!moving) return;
      const {point, handle, start} = moving;
      const next = hintMovePosition(point, handle, ray);
      if (!next) return;
      current()[activeEndpoint] = point.map((value, i) => Number((value + next[i] - start[i]).toFixed(3)));
      syncEndpointFields();
      refreshDraft();
    },
    endMove() {
      moving = null;
      redraw();
    },
    pick(ray, top) {
      if (panel.hidden || !pendingPick) return false;
      const pointZ = current()[pendingPick]?.[2];
      const hit = top && Number.isFinite(pointZ)
        ? ray.start.map((value, i) => value + ray.ray[i] * (pointZ - ray.start[2]) / ray.ray[2])
        : tracePreviewCollision(collision.vertices, ray.start, ray.ray, ray.near, ray.far,
            collision.ignored)?.position;
      if (!hit) {
        status.textContent = "No collision hit. Enter the coordinates directly or try another view.";
        return true;
      }
      current()[pendingPick] = hit.map(value => Number(value.toFixed(3)));
      activeEndpoint = pendingPick;
      showSelection("Point set.");
      return true;
    },
    draw(ctx, project, strokeWorldLine, unitsPerPixel, showProbes) {
      handles = [];
      markers = {};
      if (panel.hidden || !panel.open || !current()) return;
      const {start, end} = current(), result = report();
      ctx.save();
      ctx.globalAlpha = 1;
      ctx.strokeStyle = ctx.fillStyle = "#18b5a3";
      ctx.lineWidth = 2;
      if (fit?.minimum && showProbes) drawHintProbes(ctx, project, fit);
      const a = validHintPoint(start) ? project(start) : null;
      const b = validHintPoint(end) ? project(end) : null;
      markers = {start: a, end: b};
      if (validHintPoint(start) && validHintPoint(end)) strokeWorldLine(start, end);
      for (const [point, name] of [[a, "Start"], [b, "End"]]) {
        if (!point) continue;
        ctx.beginPath();
        ctx.arc(point[0], point[1], 5, 0, 2 * Math.PI);
        ctx.fill();
        ctx.fillText(name, point[0] + 8, point[1] - 6);
      }
      if (fit?.minimum) {
        const corners = hintFitCorners(fit);
        for (const [i, point] of corners.entries()) {
          for (const bit of [1, 2, 4]) {
            if (!(i & bit)) strokeWorldLine(point, corners[i | bit]);
          }
        }
      }
      ctx.fillStyle = "#eb515c";
      for (const position of [fit?.position, result?.position, ...(result?.uncovered ?? [])]) {
        const point = position && project(position);
        if (point) ctx.fillRect(point[0] - 2, point[1] - 2, 5, 5);
      }
      if (!pendingPick && validHintPoint(current()[activeEndpoint])) {
        handles = makeHintHandles(current()[activeEndpoint], project, unitsPerPixel);
        for (const handle of handles) {
          const active = moving?.handle;
          const highlight = active && handle.axis === active.axis && handle.normal === active.normal;
          drawHintHandle(ctx, handle, highlight);
        }
      }
      ctx.restore();
    }
  };
}
