// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

function tracePreviewCollision(vertices, start, ray, near, far, ignored) {
  let triangle = -1, distance = far, barycentric;
  for (let t = 0; t < vertices.length; t += 9) {
    if (ignored?.[t / 9]) continue;
    if (ray[2] === 0 && (start[2] < Math.min(vertices[t+2], vertices[t+5], vertices[t+8])
      || start[2] > Math.max(vertices[t+2], vertices[t+5], vertices[t+8]))) continue;
    const ax = vertices[t+3]-vertices[t], ay = vertices[t+4]-vertices[t+1], az = vertices[t+5]-vertices[t+2];
    const bx = vertices[t+6]-vertices[t], by = vertices[t+7]-vertices[t+1], bz = vertices[t+8]-vertices[t+2];
    const hx = ray[1]*bz-ray[2]*by, hy = ray[2]*bx-ray[0]*bz, hz = ray[0]*by-ray[1]*bx;
    const det = ax*hx+ay*hy+az*hz;
    if (Math.abs(det) < 1e-10) continue;
    const dx = start[0]-vertices[t], dy = start[1]-vertices[t+1], dz = start[2]-vertices[t+2];
    const u = (dx*hx+dy*hy+dz*hz)/det;
    if (u < 0 || u > 1) continue;
    const qx = dy*az-dz*ay, qy = dz*ax-dx*az, qz = dx*ay-dy*ax;
    const v = (ray[0]*qx+ray[1]*qy+ray[2]*qz)/det;
    if (v < 0 || u+v > 1) continue;
    const hit = (bx*qx+by*qy+bz*qz)/det;
    if (hit >= near && hit < distance) {
      distance = hit;
      triangle = t / 9;
      barycentric = [u, v];
    }
  }
  return triangle < 0 ? null : {triangle, distance, barycentric,
    position: start.map((value, i) => value + distance * ray[i])};
}

// Bounds over consecutive triangles keep hover picking inexpensive on large exported scenes.
function createPreviewRayPicker(vertices) {
  const chunks = [];
  const chunkSize = 64 * 9;
  for (let first = 0; first < vertices.length; first += chunkSize) {
    const data = vertices.subarray(first, first + chunkSize);
    const lo = [Infinity, Infinity, Infinity], hi = [-Infinity, -Infinity, -Infinity];
    for (let i = 0; i < data.length; ++i) {
      const axis = i % 3;
      lo[axis] = Math.min(lo[axis], data[i]);
      hi[axis] = Math.max(hi[axis], data[i]);
    }
    chunks.push({data, first: first / 9, lo, hi});
  }
  return ({start, ray, near, far}) => {
    let hit = null;
    for (const chunk of chunks) {
      let enter = near, exit = hit?.distance ?? far;
      for (let axis = 0; axis < 3 && enter <= exit; ++axis) {
        if (ray[axis] === 0) {
          if (start[axis] < chunk.lo[axis] || start[axis] > chunk.hi[axis]) exit = -Infinity;
        } else {
          const a = (chunk.lo[axis] - start[axis]) / ray[axis];
          const b = (chunk.hi[axis] - start[axis]) / ray[axis];
          enter = Math.max(enter, Math.min(a, b));
          exit = Math.min(exit, Math.max(a, b));
        }
      }
      if (enter > exit) continue;
      const candidate = tracePreviewCollision(chunk.data, start, ray, near, hit?.distance ?? far);
      if (candidate) { candidate.triangle += chunk.first; hit = candidate; }
    }
    return hit;
  };
}

function validHintPoint(point) {
  return Array.isArray(point) && point.length === 3 && point.every(Number.isFinite);
}

function validGiHint(hint) {
  return validHintPoint(hint?.start) && validHintPoint(hint?.end)
    && Math.abs(hint.end[2] - hint.start[2]) >= .05
    && [hint.horizontal_spacing, hint.vertical_spacing].every(value => Number.isFinite(value) && value > 0);
}

// Keep the sample directions and snapping in step with planning/coverage_hints.cpp.
function previewGiHint(hint, trace, maxProbes) {
  if (!validGiHint(hint)) return {issue: "Enter two points at different heights and positive spacing."};
  const [start, end] = hint.start[2] < hint.end[2] ? [hint.start, hint.end] : [hint.end, hint.start];
  const axis = end.map((value, i) => value - start[i]);
  const distance = Math.hypot(...axis);
  const slices = Math.ceil(distance / Math.min(hint.vertical_spacing * .5, 2)) + 1;
  if (slices > 512) return {issue: "Too many height samples. Split the hint or increase vertical spacing."};
  const lo = start.map((value, i) => Math.min(value, end[i]));
  const hi = start.map((value, i) => Math.max(value, end[i]));
  const spacing = [hint.horizontal_spacing, hint.horizontal_spacing, hint.vertical_spacing];
  const centre = start.map((value, i) => value + axis[i] / 2);
  const budgetIssue = {issue: "The inferred grid exceeds the per-region probe budget."};
  // Wall hits can only grow these bounds, so reject as soon as the minimum grid is too large.
  const gridBounds = () => {
    const lower = spacing.map((step, i) => Math.max(1, Math.ceil((centre[i] - lo[i]) / step + .5)));
    const upper = spacing.map((step, i) => Math.max(1, Math.ceil((hi[i] - centre[i]) / step + .5)));
    const dimensions = lower.map((value, i) => value + upper[i] + 1);
    const count = dimensions.reduce((total, value) => total * value, 1);
    return {lower, upper, dimensions, count};
  };
  let bounds = gridBounds();
  if (bounds.count > maxProbes) return budgetIssue;
  const inset = Math.min(.1, distance * .2);
  const direction = axis.map(value => value / distance);
  const blocked = trace(start, direction, inset, distance - inset);
  if (blocked) return {issue: "Collision blocks the line between the endpoints.", position: blocked.position};
  const angleStep = Math.PI / 8;
  const directions = Array.from({length: 16}, (_, i) => [
    Math.cos(i * angleStep), Math.sin(i * angleStep), 0
  ]);
  let inferredWalls = 0;
  for (let slice = 0; slice < slices; ++slice) {
    const along = inset + (distance - 2 * inset) * slice / (slices - 1);
    const sliceCentre = start.map((value, i) => value + direction[i] * along);
    const walls = directions.map(spoke => trace(sliceCentre, spoke, .015, 32)?.distance ?? 0);
    for (const [spoke, direction] of directions.entries()) {
      let distance = walls[spoke];
      const left = walls[(spoke + 15) % 16], right = walls[(spoke + 1) % 16];
      if (left > 0 && right > 0 && Math.max(left, right) <= 2 * Math.min(left, right)) {
        const chord = 2 * Math.cos(angleStep) * left * right / (left + right);
        if (distance === 0 || distance > 1.5 * chord) {
          distance = chord;
          ++inferredWalls;
        }
      }
      if (distance === 0) {
        return {issue: "The shaft wall is open or could not be found within 32 units.", position: sliceCentre};
      }
      for (let i = 0; i < 2; ++i) {
        const wall = sliceCentre[i] + direction[i] * distance;
        lo[i] = Math.min(lo[i], wall);
        hi[i] = Math.max(hi[i], wall);
      }
    }
    bounds = gridBounds();
    if (bounds.count > maxProbes) return budgetIssue;
  }
  const {lower, upper, dimensions, count} = bounds;
  const minimum = centre.map((value, i) => value - lower[i] * spacing[i]);
  const maximum = centre.map((value, i) => value + upper[i] * spacing[i]);
  return {count, minimum, maximum, spacing, dimensions, inferredWalls};
}

function runHintFitWorker({data: {vertices, ignored, hint, maxProbes}}) {
  const trace = (start, ray, near, far) => tracePreviewCollision(
    vertices, start, ray, near, far, ignored
  );
  self.postMessage(previewGiHint(hint, trace, maxProbes));
}

// The preview ships as one offline HTML file, so package the worker with its shared fit functions.
function createHintFitWorker() {
  const source = [
    tracePreviewCollision, validHintPoint, validGiHint, previewGiHint, runHintFitWorker
  ].map(fn => fn.toString()).join("\n");
  const url = URL.createObjectURL(new Blob(
    [source, "\nself.onmessage = runHintFitWorker;"], {type: "text/javascript"}
  ));
  try {
    return new Worker(url);
  } finally {
    URL.revokeObjectURL(url);
  }
}
