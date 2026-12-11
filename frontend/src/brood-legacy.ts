export function isLegacyBroodRecording(text: string): boolean {
  return /^(fight|exploration)-recording\b/.test(text.trimStart());
}

export function openLegacyBrood(doc: Document, name?: string, text?: string): void {
  const dialog = doc.createElement("dialog");
  dialog.className = "brood-legacy";
  dialog.setAttribute("aria-label", "Original Brood Warren replay viewer");
  const heading = doc.createElement("header");
  const label = doc.createElement("strong");
  label.textContent = "The Brood Warren · original replay viewer";
  const close = doc.createElement("button");
  close.type = "button";
  close.textContent = "Close viewer";
  close.addEventListener("click", () => dialog.close());
  heading.append(label, close);

  const frame = doc.createElement("iframe");
  frame.title = "Original Brood Warren";
  const embedded = (globalThis as typeof globalThis & { DcdcLegacyHtml?: string }).DcdcLegacyHtml;
  const source = embedded ? URL.createObjectURL(new Blob([embedded], { type: "text/html" })) : null;
  frame.src = source ?? "/brood-warren/legacy.html";
  if (source) dialog.addEventListener("close", () => URL.revokeObjectURL(source), { once: true });
  if (text !== undefined) {
    frame.addEventListener("load", () => {
      frame.contentWindow?.postMessage({ type: "dcdc-brood-legacy", name: name ?? "original.fight", text },
        source ? "*" : doc.location.origin);
    }, { once: true });
  }
  dialog.append(heading, frame);
  doc.body.append(dialog);
  dialog.addEventListener("close", () => dialog.remove(), { once: true });
  dialog.showModal();
}
