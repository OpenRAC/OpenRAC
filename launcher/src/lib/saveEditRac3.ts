// The Up Your Arsenal save editor's page logic (SaveEditorRac3.svelte): what changed and what the
// core would refuse (core/src/save_edit_rac3.rs, validate and SaveFile::apply), so the page can
// say so before saving.
import type { Rac3SaveFields, Rac3SaveView } from "$lib/api";

/** Whether `fields` differs from the save as read. */
export function changedRac3(view: Rac3SaveView, fields: Rac3SaveFields): boolean {
  return (
    fields.bolts !== view.fields.bolts ||
    fields.weapons.some((w, i) => w.ammo !== view.fields.weapons[i]?.ammo) ||
    fields.skillPoints.join() !== view.fields.skillPoints.join() ||
    fields.planets.some((p, i) => p.titanium.join() !== view.fields.planets[i]?.titanium.join())
  );
}

/** Titanium bolts found, of how many, over every planet. */
export function titaniumCount(view: Rac3SaveView, fields: Rac3SaveFields): [number, number] {
  const found = fields.planets.flatMap((p, i) =>
    (view.planets[i]?.titaniumPlaces ?? []).map((k) => p.titanium[k]),
  );

  return [found.filter(Boolean).length, found.length];
}

/** Every titanium bolt found, or none. */
export function setAllTitanium(view: Rac3SaveView, fields: Rac3SaveFields, found: boolean): void {
  fields.planets.forEach((p, i) => {
    for (const k of view.planets[i]?.titaniumPlaces ?? []) p.titanium[k] = found;
  });
}

/** The fields the core would refuse, by key ("bolts", "ammo-<item>", "titanium"), with why. */
export function fieldErrorsRac3(
  view: Rac3SaveView,
  fields: Rac3SaveFields,
): Record<string, string> {
  const out: Record<string, string> = {};
  const whole = (n: number) => Number.isInteger(n) && n >= 0;

  if (!whole(fields.bolts) || fields.bolts > view.maxBolts)
    out.bolts = `0 to ${view.maxBolts.toLocaleString("en-US")}`;
  fields.weapons.forEach((w, i) => {
    const info = view.weapons[i];

    if (!info || w.ammo === view.fields.weapons[i]?.ammo) return;
    if (!w.owned || !whole(w.ammo) || w.ammo > info.maxAmmo)
      out[`ammo-${String(w.id)}`] = `0 to ${String(info.maxAmmo)}`;
  });

  const titaniumChanged = fields.planets.some(
    (p, i) => p.titanium.join() !== view.fields.planets[i]?.titanium.join(),
  );

  if (titaniumChanged && titaniumCount(view, fields)[0] < view.titaniumSpent)
    out.titanium = `${String(view.titaniumSpent)} are spent on skins: keep at least that many`;

  return out;
}
