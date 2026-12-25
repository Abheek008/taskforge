// The dashboard. It reads the REST API about once a second and draws what it
// gets. Everything from the API is shown as text, never as HTML, because any
// client can choose a job's type, queue and error.
"use strict";

const $ = (id) => document.getElementById(id);
const names = { pending: "Waiting", running: "Running", done: "Done", dead: "Dead" };
const pageSize = 25;
const chartMs = 5 * 60 * 1000;

const view = { status: "", queue: "", before: null, openJob: null };
const samples = []; // {time, pending, running}

class ApiError extends Error {}

async function api(path, body) {
  const options = { signal: AbortSignal.timeout(10000) };
  if (body !== undefined) {
    options.method = "POST";
    options.headers = { "Content-Type": "application/json" };
    options.body = JSON.stringify(body);
  }
  const response = await fetch(path, options);
  const reply = await response.json();
  if (!response.ok) {
    const { code, message, field } = reply.error;
    const error = new ApiError(field && !message.startsWith(field) ? `${field}: ${message}` : message);
    error.code = code;
    throw error;
  }
  return reply;
}

// ---- Words and numbers

function duration(ms) {
  const seconds = Math.max(0, ms) / 1000;
  if (seconds < 1) return seconds < 0.001 ? "under 1 ms" : `${Math.round(seconds * 1000)} ms`;
  if (seconds < 10) return `${seconds.toFixed(1)} s`;
  if (seconds < 120) return `${Math.round(seconds)} s`;
  if (seconds < 7200) return `${Math.round(seconds / 60)} min`;
  if (seconds < 172800) return `${Math.round(seconds / 3600)} h`;
  return `${Math.round(seconds / 86400)} days`;
}

const since = (time) => Date.now() - Date.parse(time);
const ago = (time) => (since(time) < 1000 ? "just now"
  : since(time) < 10000 ? `${Math.floor(since(time) / 1000)} s ago` : `${duration(since(time))} ago`);
const number = (value) => value.toLocaleString("en");
const tries = (count) => (count === 1 ? "1 try" : `${count} tries`);
const until = (time) => `in ${Math.ceil(-since(time) / 1000) < 120 ? `${Math.ceil(-since(time) / 1000)} s` : duration(-since(time))}`;

// One sentence about a job, from its fields.
function happening(job) {
  const later = since(job.run_at) < 0;
  if (job.status === "running") return `Worker has been on it for ${duration(since(job.started_at))}`;
  if (job.status === "done") return `Finished; the last try took ${duration(Date.parse(job.completed_at) - Date.parse(job.started_at))}`;
  if (job.status === "dead") return `Gave up after ${tries(job.attempts)}: ${job.last_error}`;
  if (job.attempts === 0) return later ? `Starts ${until(job.run_at)}` : "Ready; waiting for a free worker";
  const why = job.last_error ? `Last problem: ${job.last_error}. ` : "";
  return why + (later ? `Tries again ${until(job.run_at)}` : "Ready to try again");
}

// ---- Drawing

function setText(node, text) {
  if (node.textContent !== String(text)) node.textContent = text;
}

function element(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}

function linkButton(text, onClick) {
  const button = element("button", text, "link");
  button.type = "button";
  button.addEventListener("click", onClick);
  return button;
}

// Makes the body's rows match `items`, keeping rows that are still there so
// that focus and text selection survive a refresh.
function syncRows(body, items, keyOf, create, update) {
  const old = new Map([...body.children].map((row) => [row.dataset.key, row]));
  items.forEach((item, index) => {
    const key = String(keyOf(item));
    let row = old.get(key);
    if (!row) {
      row = create(item);
      row.dataset.key = key;
    }
    old.delete(key);
    update(row, item);
    if (body.children[index] !== row) body.insertBefore(row, body.children[index] ?? null);
  });
  old.forEach((row) => row.remove());
}

function drawJobs(page) {
  syncRows($("jobs"), page.jobs, (job) => job.id, (job) => {
    const row = element("tr");
    const first = element("td");
    first.append(linkButton(job.id, () => openJob(job.id)));
    row.append(first, element("td", job.type), element("td", job.queue));
    const status = element("td");
    status.append(element("span"));
    row.append(status, element("td"), element("td"), element("td"));
    return row;
  }, (row, job) => {
    const label = row.cells[3].firstChild;
    label.className = `status ${job.status}`;
    setText(label, names[job.status]);
    setText(row.cells[4], `${job.attempts} of ${job.max_attempts}`);
    setText(row.cells[5], happening(job));
    setText(row.cells[6], ago(job.created_at));
  });
  $("no-jobs").hidden = page.jobs.length > 0;
  $("newest").hidden = view.before === null;
  $("older").hidden = page.next_cursor === null;
  $("older").dataset.cursor = page.next_cursor ?? "";
}

function drawQueues({ queues, recent_jobs }) {
  const total = (name) => queues.reduce((sum, queue) => sum + queue[name], 0);
  for (const [status, field] of [["pending", "pending"], ["running", "running"], ["done", "recent_done"], ["dead", "dead"]]) {
    setText($(`count-${status}`), number(total(field)));
  }
  const scheduled = total("scheduled");
  setText($("hint-pending"), scheduled ? `${number(scheduled)} of them planned for later` : "Saved, not started yet");
  setText($("hint-done"), `Among the newest ${number(recent_jobs)} jobs`);
  setText($("done-note"), `Done counts only the newest ${number(recent_jobs)} jobs, so that counting stays fast.`);

  syncRows($("queues"), queues, (queue) => queue.queue, (queue) => {
    const row = element("tr");
    const first = element("td");
    first.append(linkButton(queue.queue, () => filterBy(view.status, queue.queue)));
    row.append(first);
    for (let i = 0; i < 5; ++i) row.append(element("td"));
    return row;
  }, (row, queue) => {
    const wait = queue.oldest_due_seconds * 1000;
    [number(queue.pending), number(queue.running), number(queue.recent_done), number(queue.dead), wait > 0 ? duration(wait) : "None"]
      .forEach((text, i) => setText(row.cells[i + 1], text));
  });

  const select = $("filter-queue");
  const wanted = ["", ...new Set([...queues.map((queue) => queue.queue), ...(view.queue ? [view.queue] : [])])];
  if (JSON.stringify(wanted) !== JSON.stringify([...select.options].map((option) => option.value))) {
    select.replaceChildren(...wanted.map((name) => new Option(name || "All", name)));
  }
  select.value = view.queue;

  const stuck = queues.find((queue) => queue.oldest_due_seconds > 5 && queue.running === 0);
  $("problem").hidden = !stuck;
  if (stuck) {
    // Only a plain name is safe to paste into a shell.
    const plain = /^[\w.-]+$/.test(stuck.queue);
    const command = `${stuck.queue === "default" || !plain ? "" : `TASKFORGE_QUEUE=${stuck.queue} `}./build/debug/taskforge worker`;
    setText($("problem"), `Jobs in the queue “${stuck.queue}” have been ready for ${duration(stuck.oldest_due_seconds * 1000)} and none is running. ` +
      `Its worker may be stopped. ${plain ? `To start one: ${command}` : ""}`);
  }

  const now = Date.now();
  samples.push({ time: now, pending: total("pending"), running: total("running") });
  while (samples[0].time < now - chartMs) samples.shift();
  drawChart();
}

function svg(tag, attributes, text) {
  const node = document.createElementNS("http://www.w3.org/2000/svg", tag);
  for (const [name, value] of Object.entries(attributes)) node.setAttribute(name, value);
  if (text !== undefined) node.textContent = text;
  return node;
}

// The next of 5, 10, 20, 50, 100 and so on.
function niceMax(value) {
  for (let step = 1; ; step *= 10) {
    for (const factor of [5, 10, 20]) if (value <= factor * step) return factor * step;
  }
}

const plot = { left: 48, right: 12, top: 8, bottom: 26, height: 220, hover: null };

function drawChart() {
  const width = $("plot").clientWidth;
  if (width === 0) return;
  const end = samples.at(-1)?.time ?? Date.now();
  const max = niceMax(Math.max(0, ...samples.map((s) => Math.max(s.pending, s.running))));
  const bottom = plot.height - plot.bottom;
  const x = (time) => width - plot.right - ((end - time) / chartMs) * (width - plot.left - plot.right);
  const y = (value) => bottom - (value / max) * (bottom - plot.top);

  const parts = [];
  for (const value of [0, max / 2, max]) {
    if (!Number.isInteger(value)) continue;
    parts.push(svg("line", { class: "grid", x1: plot.left, x2: width - plot.right, y1: y(value), y2: y(value) }));
    parts.push(svg("text", { x: plot.left - 8, y: y(value) + 4, "text-anchor": "end" }, number(value)));
  }
  parts.push(svg("text", { x: plot.left, y: plot.height - 6 }, "5 min ago"));
  parts.push(svg("text", { x: width - plot.right, y: plot.height - 6, "text-anchor": "end" }, "Now"));
  for (const name of ["pending", "running"]) {
    // A gap longer than 10 s, such as while the tab was hidden, is left open.
    const d = samples.map((s, i) => `${i === 0 || s.time - samples[i - 1].time > 10000 ? "M" : "L"}${x(s.time).toFixed(1)} ${y(s[name]).toFixed(1)}`).join("");
    if (d) parts.push(svg("path", { class: name, d }));
  }
  const tip = $("tip");
  tip.hidden = plot.hover === null || samples.length === 0;
  if (!tip.hidden) {
    const near = samples.reduce((best, s) => (Math.abs(x(s.time) - plot.hover) < Math.abs(x(best.time) - plot.hover) ? s : best));
    parts.push(svg("line", { class: "cross", x1: x(near.time), x2: x(near.time), y1: plot.top, y2: bottom }));
    tip.textContent = `${new Date(near.time).toLocaleTimeString()}\nWaiting ${number(near.pending)}\nRunning ${number(near.running)}`;
    tip.style.left = `${Math.min(Math.max(0, x(near.time) + 10), width - tip.offsetWidth)}px`;
  }
  $("plot").replaceChildren(...parts);
  $("samples").replaceChildren(...samples.slice(-10).reverse().map((s) => {
    const row = element("tr");
    row.append(element("td", new Date(s.time).toLocaleTimeString()), element("td", number(s.pending)), element("td", number(s.running)));
    return row;
  }));
}

// ---- One job

// The table keeps a job's latest state, not its whole history, so this tells
// only what the fields can prove.
function story(job) {
  const events = [[job.created_at, "Saved in the database"]];
  if (job.started_at) {
    events.push([job.started_at, `Try ${job.attempts} started${job.attempts > 1 ? "; times of earlier tries are not kept" : ""}`]);
  }
  if (job.status === "running") {
    events.push([job.heartbeat_at, `Worker ${job.lease_owner} last confirmed that it is alive`]);
    events.push([job.lease_until, "If the worker goes silent, another may take the job from this time"]);
  } else if (job.status === "pending") {
    if (job.last_error) events.push([job.updated_at, `Back to waiting. Last problem: ${job.last_error}`]);
    if (since(job.run_at) < 0) events.push([job.run_at, `Try ${job.attempts + 1} may start`]);
  } else {
    events.push([job.completed_at, job.status === "done" ? "Finished successfully" : `Gave up: ${job.last_error}`]);
  }
  return events.map(([time, text]) => {
    const item = element("li");
    const clock = element("time", new Date(time).toLocaleTimeString());
    clock.title = new Date(time).toLocaleString();
    item.append(clock, element("span", text));
    return item;
  });
}

let drawnJob = "";

function drawJob(job) {
  setText($("job-title"), `Job ${job.id}: ${names[job.status].toLowerCase()}`);
  setText($("job-now"), happening(job));
  $("job-retry").hidden = job.status !== "dead";
  const state = JSON.stringify(job);
  if (state === drawnJob) return; // leave the user's text selection alone
  drawnJob = state;
  $("job-story").replaceChildren(...story(job));
  $("job-payload").textContent = JSON.stringify(job.payload, null, 2);
  $("job-fields").replaceChildren(...Object.entries(job).filter(([name]) => name !== "payload")
    .flatMap(([name, value]) => [element("dt", name), element("dd", value === null ? "none" : value)]));
}

// Returns null for a job that has been deleted since it was opened.
async function reloadJob(id) {
  try {
    return await api(`/v1/jobs/${id}`);
  } catch (error) {
    if (error.code === "not_found") return null;
    throw error;
  }
}

async function openJob(id) {
  try {
    const job = await api(`/v1/jobs/${id}`);
    view.openJob = id;
    $("job-error").textContent = "";
    drawJob(job);
    if (!$("job").open) $("job").showModal();
  } catch (error) {
    announce(error.code === "not_found" ? `There is no job ${id}.` : `Could not open job ${id}: ${error.message}`);
  }
}

// ---- Refreshing

function filterBy(status, queue) {
  Object.assign(view, { status, queue, before: null });
  $("filter-status").value = status;
  for (const stage of document.querySelectorAll(".stage")) {
    stage.setAttribute("aria-pressed", String(stage.dataset.status === status));
  }
  refresh();
}

function jobsPath() {
  const query = new URLSearchParams({ limit: pageSize });
  if (view.status) query.set("status", view.status);
  if (view.queue) query.set("queue", view.queue);
  if (view.before) query.set("cursor", view.before);
  return `/v1/jobs?${query}`;
}

let timer = 0;
let newestRefresh = 0;

async function refresh() {
  clearTimeout(timer);
  const mine = ++newestRefresh; // an answer that a newer request has overtaken is dropped
  const began = performance.now();
  const openId = view.openJob;
  try {
    const [queues, jobs, job] = await Promise.all([
      api("/v1/queues"), api(jobsPath()), openId === null ? null : reloadJob(openId),
    ]);
    if (mine !== newestRefresh) return;
    drawQueues(queues);
    drawJobs(jobs);
    if (openId !== null && view.openJob === openId) {
      if (job) drawJob(job);
      else $("job").close();
    }
    setText($("connection"), "Live");
    $("connection").className = "";
  } catch (error) {
    if (mine !== newestRefresh) return;
    setText($("connection"), error instanceof ApiError
      ? `Not updating: ${error.message}` : "Not updating: the API does not answer. Is it running?");
    $("connection").className = "bad";
  }
  // Never spend more than a tenth of the time asking, however slow the database.
  if (!document.hidden) timer = setTimeout(refresh, Math.max(1000, 9 * (performance.now() - began)));
}

// ---- Adding and retrying jobs

const email = { to: "asha@example.com" };
const examples = [
  ["Works at once", "Done within milliseconds", { payload: { ...email, subject: "Hello" } }],
  ["Takes 15 seconds", "Stays in Running while you watch", { payload: { ...email, subject: "Slow one", take_ms: 15000 } }],
  ["Fails twice, then works", "Goes back to Waiting between tries", { payload: { ...email, subject: "Third time lucky", fail_times: 2 } }],
  ["Always fails", "Dead after 3 tries", { payload: { ...email, subject: "Never arrives", fail_times: 100 }, max_attempts: 3 }],
  ["Broken data", "Dead at once: it has no recipient", { payload: { subject: "To nobody" } }],
  ["Starts in 10 seconds", "Planned for later", { payload: { ...email, subject: "Reminder" }, delay_ms: 10000 }],
];

function announce(text) {
  $("sent").textContent = text;
}

// A key makes it safe to send the same request again after a lost reply.
function newKey() {
  return `dashboard-${Array.from(crypto.getRandomValues(new Uint8Array(12)), (b) => b.toString(16).padStart(2, "0")).join("")}`;
}

async function enqueue(job) {
  const request = { ...job, idempotency_key: newKey() };
  let reply;
  try {
    reply = await api("/v1/jobs", request);
  } catch (error) {
    if (error instanceof ApiError && error.code !== "outcome_unknown") throw error;
    reply = await api("/v1/jobs", request);
  }
  if (view.before || view.status || (view.queue && view.queue !== (job.queue ?? "default"))) {
    filterBy("", ""); // or the new job would be out of sight
  } else {
    refresh();
  }
  return reply.id;
}

for (const [title, hint, job] of examples) {
  const button = element("button", title);
  button.type = "button";
  button.append(element("span", hint));
  button.addEventListener("click", async () => {
    try {
      announce(`Saved as job ${await enqueue({ type: "email_notification", ...job })}.`);
    } catch (error) {
      announce(`Not saved: ${error.message}`);
    }
  });
  $("examples").append(button);
}

$("new-form").addEventListener("submit", async (event) => {
  event.preventDefault();
  const problem = $("new-error");
  problem.textContent = "";
  let payload;
  try {
    payload = JSON.parse($("new-payload").value);
  } catch {
    problem.textContent = "The payload is not valid JSON.";
    return;
  }
  const submit = event.submitter;
  if (submit) submit.disabled = true;
  try {
    const id = await enqueue({
      type: $("new-type").value,
      queue: $("new-queue").value,
      payload,
      delay_ms: Math.round(Number($("new-delay").value) * 1000),
      priority: Number($("new-priority").value),
      max_attempts: Number($("new-attempts").value),
    });
    $("new").close();
    announce(`Saved as job ${id}.`);
  } catch (error) {
    problem.textContent = `Not saved: ${error.message}`;
  } finally {
    if (submit) submit.disabled = false;
  }
});

$("job-retry").addEventListener("click", async () => {
  $("job-retry").disabled = true;
  $("job-error").textContent = "";
  try {
    drawJob(await api(`/v1/jobs/${view.openJob}/retry`, { extra_attempts: 5 }));
    refresh();
  } catch (error) {
    $("job-error").textContent = `Not retried: ${error.message}`;
  } finally {
    $("job-retry").disabled = false;
  }
});

// ---- Controls

for (const stage of document.querySelectorAll(".stage")) {
  stage.addEventListener("click", () => filterBy(view.status === stage.dataset.status ? "" : stage.dataset.status, view.queue));
}
$("filter-status").addEventListener("change", (event) => filterBy(event.target.value, view.queue));
$("filter-queue").addEventListener("change", (event) => filterBy(view.status, event.target.value));
$("filters").addEventListener("submit", (event) => {
  event.preventDefault();
  const id = $("find-id").value.trim();
  if (/^[1-9]\d*$/.test(id)) openJob(id);
  else announce("Type a job number, such as 42.");
});
$("older").addEventListener("click", () => { view.before = $("older").dataset.cursor; refresh(); });
$("newest").addEventListener("click", () => { view.before = null; refresh(); });
$("open-new").addEventListener("click", () => { $("new-error").textContent = ""; $("new").showModal(); });
$("new-close").addEventListener("click", () => $("new").close());
$("job-close").addEventListener("click", () => $("job").close());
$("job").addEventListener("close", () => { view.openJob = null; });
$("plot").addEventListener("pointermove", (event) => { plot.hover = event.offsetX; drawChart(); });
$("plot").addEventListener("pointerleave", () => { plot.hover = null; drawChart(); });
document.addEventListener("visibilitychange", () => { if (!document.hidden) refresh(); });
new ResizeObserver(drawChart).observe($("chart"));

refresh();
