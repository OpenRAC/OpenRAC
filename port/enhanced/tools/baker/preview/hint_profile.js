// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

function parseHintProfile(text) {
  const profile = JSON.parse(text);
  const regions = profile?.regions;
  if (profile?.version !== 1 || (regions != null
    && (typeof regions !== "object" || Array.isArray(regions)))
    || (regions?.coverage_hints != null && !Array.isArray(regions.coverage_hints))) {
    throw new Error("Choose a version 1 probe-bake.json profile.");
  }
  return profile;
}

function withCoverageHints(profile, hints) {
  return {...profile, regions: {...profile.regions, coverage_hints: hints}};
}

function coverageHintList(profile) {
  return Array.isArray(profile.regions?.coverage_hints) ? profile.regions.coverage_hints : [];
}

// Object key order is irrelevant, while list order is part of the profile.
function profileListSignature(values) {
  return JSON.stringify(values, (_, value) => value && typeof value === "object" && !Array.isArray(value)
    ? Object.fromEntries(Object.keys(value).sort().map(key => [key, value[key]]))
    : value);
}

async function storedProfileFolder(key, folder) {
  const db = await new Promise((resolve, reject) => {
    const open = indexedDB.open("openrac-bake-preview-folders", 1);
    open.onupgradeneeded = () => open.result.createObjectStore("folders");
    open.onsuccess = () => resolve(open.result);
    open.onerror = () => reject(open.error);
  });
  try {
    return await new Promise((resolve, reject) => {
      const tx = db.transaction("folders", folder ? "readwrite" : "readonly");
      const records = tx.objectStore("folders");
      const request = folder ? records.put(folder, key) : records.get(key);
      tx.oncomplete = () => resolve(request.result);
      tx.onabort = () => reject(tx.error);
    });
  } finally {
    db.close();
  }
}

function createHintProfileFiles(target, select = coverageHintList, replace = withCoverageHints) {
  const available = typeof window.showDirectoryPicker === "function"
    && typeof target?.game === "string" && typeof target.version === "string"
    && Number.isInteger(target.level);
  const identity = available ? [target.game, target.version, target.level] : [];
  const storageKey = JSON.stringify([location.pathname, ...identity]);
  const saveLock = "openrac-bake-profile:" + JSON.stringify(identity);
  const fileName = "probe-bake.json";
  let folder;

  async function requirePermission(handle, mode) {
    if (await handle.requestPermission({mode}) !== "granted") {
      throw new Error("The browser did not grant access to the level folder.");
    }
  }
  async function checkLevel(handle) {
    let manifest;
    try {
      const file = await handle.getFileHandle("manifest.json");
      manifest = JSON.parse(await (await file.getFile()).text());
    } catch {
      throw new Error("Choose the exported level folder that contains manifest.json.");
    }
    if (manifest?.game !== target.game || manifest.version !== target.version || manifest.level !== target.level) {
      throw new Error("That folder belongs to a different level. Choose the folder for this preview.");
    }
  }
  async function readProfile(handle) {
    await checkLevel(handle);
    let file;
    try {
      file = await handle.getFileHandle(fileName);
    } catch (error) {
      if (error.name === "NotFoundError") return {version: 1};
      throw error;
    }
    return readProfileFile(file);
  }
  async function readProfileFile(file) {
    const text = await (await file.getFile()).text();
    // Creating a file handle for the first save leaves an empty file until the writer commits.
    return text === "" ? {version: 1} : parseHintProfile(text);
  }
  async function writeProfile(handle, hints, baseProfile) {
    await checkLevel(handle);
    const conflict = () => new Error(
      "The saved settings changed. Download your edits or reload the profile before saving."
    );
    const baseValues = select(baseProfile);
    let file;
    try {
      file = await handle.getFileHandle(fileName);
    } catch (error) {
      if (error.name !== "NotFoundError") throw error;
      if (baseValues.length) throw conflict();
      file = await handle.getFileHandle(fileName, {create: true});
    }
    const writable = await file.createWritable({mode: "exclusive"});
    try {
      const latest = await readProfileFile(file);
      if (profileListSignature(select(latest)) !== profileListSignature(baseValues))
        throw conflict();
      const data = replace(latest, hints);
      await writable.write(JSON.stringify(data, null, 2) + "\n");
      await writable.close();
      return data;
    } catch (error) {
      try { await writable.abort(); } catch {}
      throw error;
    }
  }

  return {
    available,
    get folder() { return folder; },
    async restore() {
      if (!available) return null;
      try { folder = await storedProfileFolder(storageKey); } catch { return null; }
      if (!folder || await folder.queryPermission({mode: "read"}) !== "granted") return null;
      return readProfile(folder);
    },
    async link() {
      const options = {id: "openrac-level-profile", mode: "readwrite"};
      if (folder) options.startIn = folder;
      const handle = await window.showDirectoryPicker(options);
      const profile = await readProfile(handle);
      folder = handle;
      try { await storedProfileFolder(storageKey, folder); } catch {}
      return profile;
    },
    async load() {
      await requirePermission(folder, "read");
      return readProfile(folder);
    },
    async save(hints, baseProfile) {
      const handle = folder;
      await requirePermission(handle, "readwrite");
      const save = () => writeProfile(handle, hints, baseProfile);
      // Serialize tabs even on browsers that ignore the writer's exclusive option.
      return navigator.locks ? navigator.locks.request(saveLock, save) : save();
    }
  };
}
