import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import { once } from "node:events";
import { readFile, readdir, mkdtemp, rm, writeFile, access } from "node:fs/promises";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join, resolve, extname, basename, dirname } from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";

const here = dirname(fileURLToPath(import.meta.url));
const { values } = parseArgs({ options: {
  browser: { type: "string" }, view: { type: "string" }, samples: { type: "string", default: "10" },
  policy: { type: "string", default: join(here, "budgets.json") }, report: { type: "string" },
} });
const samples = Number(values.samples);
if (!Number.isInteger(samples) || samples < 3 || samples > 100) throw new Error("Use --samples 3 through 100.");
const budgets = JSON.parse(await readFile(values.policy, "utf8"));
const metrics = ["fcpMs", "catalogMs", "broadSearchMs", "openGroupMs", "narrowSearchMs"];
for (const metric of metrics) {
  if (!Number.isFinite(budgets[metric]) || budgets[metric] <= 0) throw new Error("Invalid budget for " + metric);
}
const candidates = values.browser ? [values.browser] : [
  join(process.env["ProgramFiles(x86)"] || "", "Microsoft/Edge/Application/msedge.exe"),
  join(process.env.ProgramFiles || "", "Google/Chrome/Application/chrome.exe"),
];
let executable;
for (const candidate of candidates) {
  try { await access(candidate); executable = resolve(candidate); break; } catch { /* Try the other installed browser. */ }
}
if (!executable) throw new Error("Install Edge or Chrome, or pass --browser with a Chromium executable path.");

const view = values.view ? resolve(values.view) :
  resolve(here, "../../../../build/osfui-animation-browser/SFSE/Plugins/OSF/UI/views/osf.animation/browser");
await access(join(view, "index.html"));
const files = new Map();
for (const path of await readdir(view, { recursive: true, withFileTypes: true })) {
  if (!path.isFile()) continue;
  const file = join(path.parentPath, path.name);
  const data = await readFile(file);
  files.set(file.slice(view.length).replaceAll("\\", "/"), data);
}
const bundleHash = createHash("sha256");
for (const name of [...files.keys()].sort()) {
  bundleHash.update(name).update("\0").update(createHash("sha256").update(files.get(name)).digest());
}
files.set("/", files.get("/index.html"));
files.set("/shared/osfui.js", await readFile(join(here, "host.js")));

const fixtureInfo = {};
const documents = {};
const soloIds = [];
for (const name of ["catalog", "library"]) {
  const raw = await readFile(join(here, "../fixtures/live", name + ".json"));
  const scenes = JSON.parse(raw);
  const data = Buffer.from(JSON.stringify({ revision: 1, scenes }));
  const chunks = [];
  for (let offset = 0; offset < data.length;) {
    let end = Math.min(offset + 64 * 1024, data.length);
    while (end < data.length && (data[end] & 0xc0) === 0x80) end--;
    chunks.push(data.toString("utf8", offset, end));
    offset = end;
  }
  documents["osf.animation." + name + ".data"] = chunks.map((dataPart, index) => ({
    osfAnimationTransfer: 1, id: "1", index, count: chunks.length, bytes: data.length, data: dataPart,
  }));
  fixtureInfo[name] = {
    sha256: createHash("sha256").update(raw).digest("hex"), scenes: scenes.length,
    stages: scenes.reduce((total, scene) => total + scene.stages.length, 0), chunks: chunks.length,
  };
  soloIds.push(...scenes.filter(scene => scene.actorCount === 1).map(scene => scene.id));
}
files.set("/documents", Buffer.from(JSON.stringify({ documents, soloIds })));
const types = { ".js": "text/javascript", ".css": "text/css", ".html": "text/html", ".woff2": "font/woff2", ".svg": "image/svg+xml" };
const results = [];
const { promise: done, resolve: finish, reject: fail } = Promise.withResolvers();
const server = createServer(async (request, response) => {
  try {
    const path = new URL(request.url, "http://localhost").pathname;
    if (path === "/result" && request.method === "POST") {
      const parts = [];
      for await (const chunk of request) parts.push(chunk);
      const result = JSON.parse(Buffer.concat(parts));
      if (result.error) throw new Error(result.error);
      for (const metric of metrics) {
        if (!Number.isFinite(result[metric]) || result[metric] <= 0) throw new Error("Missing measurement " + metric);
      }
      results.push(result);
      const complete = results.length === samples + 1;
      response.end(complete ? "done" : "repeat");
      if (complete) finish();
      return;
    }
    if (!files.has(path)) { response.writeHead(404).end(); return; }
    response.writeHead(200, { "Content-Type": path === "/" ? "text/html" : types[extname(path)] || "application/json" });
    response.end(files.get(path));
  } catch (error) {
    response.writeHead(500).end();
    fail(error);
  }
});
server.listen(0, "127.0.0.1");
await once(server, "listening");
const profile = await mkdtemp(join(tmpdir(), "osf-browser-bench-"));
let child;
const timer = setTimeout(() => fail(new Error("Browser workload timed out.")), (samples + 1) * 15000);
try {
  child = spawn(executable, ["--headless=new", "--no-first-run", "--disable-extensions", "--disable-background-networking",
    "--remote-debugging-pipe", "--window-size=1920,1080", "--user-data-dir=" + profile,
    "http://127.0.0.1:" + server.address().port + "/"],
  { windowsHide: true, stdio: ["ignore", "ignore", "ignore", "pipe", "pipe"] });
  child.once("error", fail);
  child.once("exit", code => fail(new Error("Chromium exited during the workload: " + code)));
  await done;
} finally {
  clearTimeout(timer);
  if (child?.pid && child.exitCode === null && child.signalCode === null) {
    const exited = once(child, "exit");
    const killTimer = setTimeout(() => child.kill(), 5000);
    try {
      child.stdio[3].on("error", () => {});
      child.stdio[3].end('{"id":1,"method":"Browser.close"}\0');
      await exited;
    } finally { clearTimeout(killTimer); }
  }
  server.close();
  server.closeAllConnections();
  if (dirname(profile) !== tmpdir() || !basename(profile).startsWith("osf-browser-bench-")) throw new Error("Unexpected scratch path.");
  await rm(profile, { recursive: true, force: true, maxRetries: 5, retryDelay: 150 });
}
const [warmup, ...measured] = results;
const stats = {};
let passed = true;
for (const metric of metrics) {
  const ordered = measured.map(row => row[metric]).sort((a, b) => a - b);
  const p95 = ordered[Math.ceil(ordered.length * 0.95) - 1];
  stats[metric] = { p50: ordered[Math.ceil(ordered.length * 0.5) - 1], p95, limit: budgets[metric], passed: p95 <= budgets[metric] };
  if (p95 > budgets[metric]) passed = false;
}
const report = { passed, browser: executable, userAgent: warmup.userAgent, node: process.version,
  bundleSha256: bundleHash.digest("hex"), fixtures: fixtureInfo, stats, warmup, measured };
console.table(stats);
if (values.report) await writeFile(resolve(values.report), JSON.stringify(report, null, 2) + "\n");
if (!passed) process.exitCode = 1;
