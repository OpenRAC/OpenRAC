// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

const hintAxisColours = ["#e14c4f", "#45a64a", "#428cf5"];
const hintAxisNames = ["X", "Y", "Z"];

function makeHintHandles(point, project, unitsPerPixel) {
  const origin = project(point);
  if (!origin) return [];
  const units = unitsPerPixel(origin);
  const projectOffset = pixels => project(point.map((value, i) => value + pixels[i] * units));
  const axes = hintAxisNames.flatMap((_, axis) => {
    const tip = projectOffset([0, 1, 2].map(i => i === axis ? 60 : 0));
    return tip && Math.hypot(tip[0] - origin[0], tip[1] - origin[1]) >= 16
      ? [{origin, tip, axis}] : [];
  });
  const planes = hintAxisNames.flatMap((_, normal) => {
    const plane = [0, 1, 2].filter(axis => axis !== normal);
    const corners = [[16, 16], [29, 16], [29, 29], [16, 29]].map(([u, v]) => {
      const distance = [0, 0, 0];
      distance[plane[0]] = u;
      distance[plane[1]] = v;
      return projectOffset(distance);
    });
    if (corners.some(p => !p)) return [];
    const [a, b, , d] = corners;
    const area = (b[0] - a[0]) * (d[1] - a[1]) - (b[1] - a[1]) * (d[0] - a[0]);
    return Math.abs(area) >= 36 ? [{corners, normal}] : [];
  });
  return [...planes, ...axes];
}

function hintHandleAt(handles, x, y) {
  let nearest = null, closest = 9;
  for (const handle of handles) {
    if (handle.corners) {
      const signs = handle.corners.map(([ax, ay], i) => {
        const [bx, by] = handle.corners[(i + 1) % 4];
        return Math.sign((bx - ax) * (y - ay) - (by - ay) * (x - ax));
      });
      if (signs.every(sign => sign >= 0) || signs.every(sign => sign <= 0)) return handle;
      continue;
    }
    const {origin, tip} = handle;
    const dx = tip[0] - origin[0], dy = tip[1] - origin[1];
    const t = ((x - origin[0]) * dx + (y - origin[1]) * dy) / (dx*dx + dy*dy);
    if (t < .14 || t > 1.15) continue;
    const distance = Math.hypot(x - origin[0] - t*dx, y - origin[1] - t*dy);
    if (distance < closest) {
      closest = distance;
      nearest = handle;
    }
  }
  return nearest;
}

function drawHintHandle(ctx, handle, highlight) {
  const {axis, normal, corners, origin, tip} = handle;
  ctx.strokeStyle = highlight ? "#f2b631" : hintAxisColours[axis ?? normal];
  ctx.fillStyle = ctx.strokeStyle;
  ctx.lineWidth = highlight ? 3 : 2;
  ctx.beginPath();
  if (corners) {
    ctx.moveTo(...corners[0].slice(0, 2));
    for (const [x, y] of corners.slice(1)) ctx.lineTo(x, y);
    ctx.closePath();
    ctx.globalAlpha = highlight ? .75 : .28;
    ctx.fill();
    ctx.globalAlpha = 1;
    ctx.stroke();
    return;
  }
  const angle = Math.atan2(tip[1] - origin[1], tip[0] - origin[0]);
  ctx.moveTo(origin[0], origin[1]);
  ctx.lineTo(tip[0], tip[1]);
  ctx.stroke();
  ctx.beginPath();
  ctx.moveTo(tip[0], tip[1]);
  for (const sign of [-1, 1]) {
    ctx.lineTo(tip[0] - 10 * Math.cos(angle + sign * .45), tip[1] - 10 * Math.sin(angle + sign * .45));
  }
  ctx.fill();
  ctx.fillText(hintAxisNames[axis], tip[0] + 8 * Math.cos(angle) + 2, tip[1] + 8 * Math.sin(angle));
}

function hintMovePosition(point, handle, ray) {
  if (handle.axis !== undefined) {
    const axis = handle.axis, alignment = ray.ray[axis];
    const length = 1 - alignment * alignment;
    if (length < 1e-4) return null;
    const offset = point.map((value, i) => value - ray.start[i]);
    const alongRay = offset.reduce((sum, value, i) => sum + value * ray.ray[i], 0);
    return point.map((value, i) => value + (i === axis ? (alignment * alongRay - offset[axis]) / length : 0));
  }
  const normal = handle.normal;
  if (Math.abs(ray.ray[normal]) < .01) return null;
  const t = (point[normal] - ray.start[normal]) / ray.ray[normal];
  if (t < 0) return null;
  return ray.start.map((value, i) => i === normal ? point[i] : value + t * ray.ray[i]);
}
