// Served only by the offline benchmark as /shared/osfui.js. The view, CSS, transport
// decoder, controller, inputs and Octane renderer are the actual production bundle.
(() => {
  const listeners = new Map();
  const requests = new Set();
  const frames = () => new Promise(resolve => requestAnimationFrame(resolve));
  const counters = () => document.querySelector(".browse-note .lbl")?.textContent.match(/PLAYABLE NOW · (\d+)/)?.[1];
  let fixtures;
  let running = false;

  async function waitFor(check, description) {
    const deadline = performance.now() + 5000;
    while (!check()) {
      if (performance.now() >= deadline) throw new Error("Timed out waiting for " + description);
      await frames();
    }
    // Observe a rendering opportunity after the expected DOM mutation.
    await frames();
    await frames();
  }

  async function post(data) {
    const reply = await fetch("/result", { method: "POST", body: JSON.stringify(data) });
    if (!reply.ok) throw new Error("Benchmark host rejected the result");
    return reply.text();
  }

  async function exercise() {
    fixtures = await (await fetch("/documents")).json();
    await document.fonts.ready;
    await frames();
    const start = performance.now();
    for (const [event, parts] of Object.entries(fixtures.documents)) {
      for (const part of parts) listeners.get(event)(part);
    }
    await waitFor(() => Number(counters()) > 0 && document.querySelector(".libx-group"), "a populated catalog");
    const catalogMs = performance.now() - start;
    const initialCount = Number(counters());

    const input = document.querySelector(".browse-head input");
    async function filter(term, valid) {
      const begin = performance.now();
      input.value = term;
      input.dispatchEvent(new InputEvent("input", { bubbles: true, data: term }));
      await waitFor(() => valid(Number(counters())), "results for '" + term + "'");
      return { elapsed: performance.now() - begin, count: Number(counters()) };
    }
    // Search sees full-detail library stages even when the initial list is curated.
    const broad = await filter("idle", count => count > 120 && count !== initialCount);
    const groups = [...document.querySelectorAll(".libx-group .libx-head")];
    const groupCount = group => Number.parseInt(group.querySelector(".libx-meta").textContent, 10);
    const group = groups.sort((a, b) => groupCount(b) - groupCount(a))[0];
    const groupStart = performance.now();
    group.click();
    await waitFor(() => document.querySelector(".libx-group .playable-row"), "matching rows in the opened group");
    const groupMs = performance.now() - groupStart;
    const rows = document.querySelectorAll(".libx-group .playable-row").length;
    const narrow = await filter("salute", count => count > 0 && count < broad.count);
    const paint = performance.getEntriesByName("first-contentful-paint")[0];
    if (!paint) throw new Error("Chromium did not report first-contentful-paint");
    const next = await post({
      fcpMs: paint.startTime, catalogMs, broadSearchMs: broad.elapsed, openGroupMs: groupMs, narrowSearchMs: narrow.elapsed,
      initialCount, broadCount: broad.count, narrowCount: narrow.count, rows, userAgent: navigator.userAgent,
    });
    if (next === "repeat") location.reload();
  }

  window.osfui = {
    on(event, callback) { listeners.set(event, callback); return () => listeners.delete(event); },
    state: { get() {}, on() { return () => {}; } },
    request: async () => ({}),
    send(event, payload) {
      requests.add(event);
      if (!running && requests.has("osf.animation.catalog.get") && requests.has("osf.animation.library.get")) {
        running = true;
        void exercise().catch(error => post({ error: String(error) }));
      }
      if (event === "osf.animation.castMatch" && fixtures) {
        queueMicrotask(() => listeners.get(event)({ tokens: payload.tokens, sceneIds: fixtures.soloIds }));
      }
    },
  };
  addEventListener("error", event => void post({ error: event.message }));
})();
