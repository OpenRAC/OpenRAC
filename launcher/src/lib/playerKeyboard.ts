// All printable ASCII characters, including the space key, are available without a physical keyboard.
export const letters = "1234567890qwertyuiopasdfghjkl-zxcvbnm,./";

export const symbols = Array.from({ length: 94 }, (_, i) => String.fromCharCode(i + 33))
  .filter((key) => !/[A-Za-z]/.test(key))
  .join("");

export function keyboardFor(pad: boolean, deck: boolean, android: boolean) {
  if (pad || deck) return "launcher";

  return android ? "system" : "none";
}

export function editField(field: HTMLInputElement, key: string) {
  let start = field.selectionStart ?? field.value.length;
  const end = field.selectionEnd ?? start;
  const text = key === "Backspace" ? "" : key;

  if (!text && start === end) start = Math.max(0, start - 1);
  if (field.maxLength >= 0 && field.value.length - (end - start) + text.length > field.maxLength)
    return;
  field.setRangeText(text, start, end, "end");
  field.dispatchEvent(new Event("input", { bubbles: true }));
}
