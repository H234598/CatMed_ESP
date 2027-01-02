"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const elements = new Map();
function element(id) {
  if (!elements.has(id)) elements.set(id, {
    id, disabled: false, hidden: false, textContent: "", value: "",
    classList: { toggle(name, enabled) { this[name] = enabled; } }, listeners: {}, dataset: {}, style: {},
    addEventListener(type, callback) { this.listeners[type] = callback; },
    children: [],
    querySelector(selector) { return selector === 'option[value="auto"]' ?
      this.children.find(child => child.value === "auto") || null : null; },
    appendChild(child) { child.parent = this; this.children.push(child); },
    remove() { if (this.parent) this.parent.children = this.parent.children.filter(child => child !== this); },
    querySelectorAll() { return []; }, reset() {}, replaceChildren() {}, append() {},
    focus() { document.activeElement = this; }, showModal() { this.open = true; }, close() { this.open = false; }
  });
  return elements.get(id);
}
const replies = [];
const calls = [];
const timers = [];
let scenario = null;
const document = {
  documentElement: { lang: "en", dir: "ltr" }, title: "Fixture",
  getElementById: element,
  querySelectorAll() { return []; },
  createElement(tag) { return element(`created-${tag}-${Math.random()}`); }
};
const windowEvents = {};
const window = { KATMED_I18N: {keys: [], values: {en: [], de: []}}, scrollY: 130, scrollTo(_x, y) { this.scrollY = y; },
  addEventListener(type, callback) { windowEvents[type] = callback; } };
const history = { pushState(state) { this.state = state; }, replaceState(state) { this.state = state; } };
const location = { hostname: "device.local", protocol: "http:", hash: "", pathname: "/", search: "" };
const script = fs.readFileSync(process.env.KATMED_UI_SCRIPT || path.join(__dirname,
  "../../firmware/components/katmed_web/ui/app.js"), "utf8");
replies.push({status:200,body:{language:"en"}});
vm.runInNewContext(script.replace("const state = {", "const state = window.__testState = {")
  .replace("void start();", "window.__testStartup=start();")
  .replace("async function loadRuntimeEinrichtung() {", "window.__loadRuntimeSetup=loadRuntimeEinrichtung; async function loadRuntimeEinrichtung() {")
  .replace("async function loadAcmeIdentifier(", "window.__loadAcmeIdentifier=loadAcmeIdentifier; async function loadAcmeIdentifier(")
  .replace("async function loadWifi() {", "window.__loadWifi=loadWifi; async function loadWifi() {")
  .replace("async function loadCatalog(append = false) {", "window.__loadCatalog=loadCatalog; async function loadCatalog(append = false) {")
  .replace("function renderConfig(config) {", "window.__renderConfig=renderConfig; window.__validConfig=validConfig; window.__saveField=saveField; function renderConfig(config) {")
  .replace("async function applyBootstrap(bootstrap) {", "window.__testApplyBootstrap=applyBootstrap; window.__testApi=api; async function applyBootstrap(bootstrap) {")
  .replace("function cancelResetOnLeave() {", "window.__testShow = show; function cancelResetOnLeave() {"), {
  document, window, history, location, TextEncoder, Blob,
  setTimeout: (callback, delay) => { callback.delay = delay; timers.push(callback); },
  fetch: async (url, options) => {
    calls.push({url, options});
    if (scenario) {
      const test = scenario;
      test.active++; test.peak = Math.max(test.peak, test.active);
      try {
        await new Promise(resolve => setImmediate(resolve));
        if (url === test.reject) throw new TypeError("synthetic network rejection");
        assert.ok(Object.hasOwn(test.bodies, url), `unexpected initial loader ${url}`);
        const status = test.statuses?.[url] || 200;
        return {ok:status < 400, status, headers:{get:()=>"application/json"},
          json:async()=>{
            await new Promise(resolve => setImmediate(resolve));
            test.active--; test.completed.push(url);
            return test.bodies[url];
          }};
      } catch (error) { test.active--; test.completed.push(url); throw error; }
    }
    const reply = replies.shift();
    assert.ok(reply, "unexpected request");
    await Promise.resolve();
    if (reply.hold) await reply.hold;
    if (reply.network) throw new TypeError("synthetic reboot disconnect");
    return { ok: reply.status < 400, status: reply.status,
      headers: { get: () => "application/json" }, json: async () => reply.body };
  }
});

async function click(id) {
  const button = element(id);
  const event = { currentTarget: button };
  const pending = button.listeners.click(event);
  assert.equal(button.disabled, true);
  event.currentTarget = null; // Browser clears currentTarget after dispatch.
  await pending;
  assert.equal(button.disabled, false);
}

async function invoke(id) {
  const button = element(id);
  return button.listeners.click({currentTarget: button});
}

async function submit(id) {
  const form = element(id);
  await form.listeners.submit({ currentTarget: form, preventDefault() {} });
}

async function checkImageUpload() {
  const form = element("image-upload-form");
  const button = element("submit-image");
  const photo = new Blob(["fixture"], {type: "image/jpeg"});
  const previous = element("media-usage");
  previous.textContent = "previous image list";
  element("image-upload").files = [photo];
  form.querySelectorAll = () => [button];
  let resets = 0;
  form.reset = () => { resets++; };
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  const firstCall = calls.length;
  for (const [status, code, message] of [
    [422, "invalid_image", "Unvollständiges oder ungültiges JPEG."],
    [400, "upload_interrupted", "Bildupload unterbrochen. Erneut versuchen."],
    [507, "storage_unavailable", "Der Bildspeicher ist voll oder derzeit nicht verfügbar."],
  ]) {
    replies.push({status, body: {error: code}});
    const pending = submit(form.id);
    assert.equal(button.disabled, true);
    await pending;
    assert.equal(button.disabled, false);
    assert.equal(element("notice").textContent, message);
    assert.equal(element("notice").classList.error, true);
    assert.equal(previous.textContent, "previous image list");
    assert.equal(resets, 0);
  }
  assert.equal(calls.length - firstCall, 3);
  for (const {url, options} of calls.slice(firstCall)) {
    assert.equal(url, "/api/images");
    assert.equal(options.method, "POST");
    assert.equal(options.headers["Content-Type"], "image/jpeg");
    assert.equal(options.headers["X-Katmed-CSRF"], "synthetic-csrf");
    assert.equal(options.body, photo);
  }
  replies.push({status: 201, body: {id: 1}},
    {status: 200, body: {images: [], used_bytes: 0, free_bytes: 1024, image_count: 0, generation: 7, next_offset: false}});
  await submit(form.id);
  assert.equal(calls.at(-1).url, "/api/images?offset=0");
  assert.equal(element("notice").textContent, "Bild geprüft und gespeichert.");
  assert.equal(element("notice").classList.error, false);
  assert.equal(resets, 1);
  const beforeRefreshFailure = calls.length;
  replies.push({status: 201, body: {id: 2}}, {status: 503, body: {error: "storage_busy"}});
  await submit(form.id);
  assert.deepEqual(calls.slice(beforeRefreshFailure).map(({url, options}) => [options.method, url]),
    [["POST", "/api/images"], ["GET", "/api/images?offset=0"]]);
  assert.equal(element("notice").textContent, "Bild geprüft und gespeichert.");
  assert.equal(element("notice").classList.error, false);
  assert.equal(previous.textContent, "Status unbekannt.");
  assert.equal(resets, 2);
  window.__testShow("private-view");
  replies.push({status: 201, body: {id: 3}}, {status: 401, body: {error: "session_expired"}},
    {status: 200, body: {setup_required: false, authenticated: false}});
  await submit(form.id);
  assert.equal(element("private-view").hidden, true);
  assert.equal(element("login-view").hidden, false);
  assert.equal(element("notice").textContent, "Die Anmeldung ist abgelaufen. Bitte erneut anmelden.");
  assert.equal(element("notice").classList.error, true);
  assert.equal(resets, 3);
  assert.equal(replies.length, 0);

  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  const picker = element("image-upload");
  const nextPhoto = new Blob(["second fixture"], {type: "image/jpeg"});
  const reset = form.reset;
  form.reset = () => { resets++; picker.files = []; };
  let release;
  const hold = new Promise(resolve => { release = resolve; });
  const queued = calls.length;
  replies.push({status: 201, body: {id: 4}, hold},
    {status: 200, body: {images: [], used_bytes: 0, free_bytes: 1024, image_count: 0, generation: 8, next_offset: false}});
  const pending = submit(form.id);
  picker.files = [nextPhoto];
  release();
  await pending;
  assert.equal(picker.files[0], nextPhoto);
  assert.equal(resets, 3);
  assert.equal(calls[queued].options.body, photo);

  let finishSecond;
  const secondHold = new Promise(resolve => { finishSecond = resolve; });
  const secondStart = calls.length;
  replies.push({status: 201, body: {id: 5}, hold: secondHold},
    {status: 200, body: {images: [], used_bytes: 0, free_bytes: 1024, image_count: 0, generation: 9, next_offset: false}});
  const second = submit(form.id);
  const duplicate = submit(form.id);
  finishSecond();
  await Promise.all([second, duplicate]);
  assert.deepEqual(calls.slice(secondStart).map(({url, options}) => [options.method, url]),
    [["POST", "/api/images"], ["GET", "/api/images?offset=0"]]);
  assert.equal(calls[secondStart].options.body, nextPhoto);
  assert.equal(resets, 4);
  assert.equal(button.disabled, false);
  assert.equal(replies.length, 0);
  form.reset = reset;
  console.log("Image upload preserves a newer file selection and guards duplicate submits: OK");
}

async function checkImageWriteRefresh() {
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  const handleDelete = element("image-list").listeners.click;
  const before = calls.length;
  const row = {remove() { assert.fail("unsuccessful delete must keep the list entry"); }};
  const button = {dataset: {imageId: "2"}, disabled: false, closest: () => row};
  replies.push({status: 507, body: {error: "storage_unavailable"}});
  await handleDelete({target: {closest: () => button}});
  assert.deepEqual(calls.slice(before).map(({options, url}) => [options.method, url]),
    [["DELETE", "/api/images?id=2"]]);
  assert.equal(element("notice").textContent, "Der Bildspeicher ist voll oder derzeit nicht verfügbar.");
  assert.equal(element("notice").classList.error, true);
  assert.equal(button.disabled, false);

  const cases = [
    {list: "image-list", selector: "button[data-image-id]", dataset: {imageId: "2"},
      request: ["DELETE", "/api/images?id=2"], result: {status: 200, body: {removed: true}},
      success: "Bild entfernt."},
    {list: "catalog-image-list", selector: "button[data-catalog-id]", dataset: {catalogId: "3", catalogProfile: "1"},
      request: ["POST", "/api/images/import?id=3&profile=1"], result: {status: 201, body: {id: 4}},
      success: "Mitgeliefertes Bild geprüft."},
  ];
  for (const action of cases) {
    for (const status of [503, 401]) {
      window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
      window.__testShow("private-view");
      const row = {removed: false, remove() { this.removed = true; }};
      const button = {dataset: action.dataset, disabled: false,
        closest: (query) => query === "li" ? row : null};
      const before = calls.length;
      replies.push(action.result, {status, body: {error: "storage_busy"}});
      if (status === 401) replies.push({status: 200, body: {setup_required: false, authenticated: false}});
      await element(action.list).listeners.click({
        target: {closest: (query) => query === action.selector ? button : null}
      });
      const expected = [action.request, ["GET", "/api/images?offset=0"]];
      if (status === 401) expected.push(["GET", "/api/bootstrap"]);
      assert.deepEqual(calls.slice(before).map(({options, url}) => [options.method, url]), expected);
      assert.equal(element("notice").textContent, status === 401 ?
        "Die Anmeldung ist abgelaufen. Bitte erneut anmelden." : action.success);
      assert.equal(element("notice").classList.error, status === 401);
      assert.equal(element("media-usage").textContent, "Status unbekannt.");
      assert.equal(row.removed, action.request[0] === "DELETE");
      assert.equal(element("private-view").hidden, status === 401);
      assert.equal(replies.length, 0);
    }
  }
  console.log("Image writes handle failed refresh and expired login without repeating the write: OK");
}

async function checkImageWriteAfterSessionChange() {
  const state = window.__testState;
  const form = element("image-upload-form");
  const originalReset = form.reset;
  let resets = 0;
  let removed = 0;
  form.reset = () => { resets++; };
  element("image-upload").files = [new Blob(["fixture"], {type: "image/jpeg"})];
  const remove = {dataset: {imageId: "2"}, closest: () => ({remove() { removed++; }})};
  const catalog = {dataset: {catalogId: "3", catalogProfile: "1"}};
  const actions = [
    [() => submit(form.id), "/api/images"],
    [() => element("image-list").listeners.click({target: {closest: () => remove}}), "/api/images?id=2"],
    [() => element("catalog-image-list").listeners.click({target: {closest: () => catalog}}),
      "/api/images/import?id=3&profile=1"]
  ];
  for (const [action, url] of actions) {
    for (const stage of ["write-success", "write-failure", "readback"]) {
      state.bootstrap = {csrf_token: "previous"};
      let release;
      const hold = new Promise(resolve => { release = resolve; });
      const firstCall = calls.length;
      const beforeResets = resets;
      const beforeRemoval = removed;
      if (stage === "readback") {
        replies.push({status: 200, body: {}}, {status: 503, body: {error: "storage_busy"}, hold});
      } else {
        replies.push({status: stage === "write-success" ? 200 : 503, body: {}, hold});
      }
      const pending = action();
      await new Promise(resolve => setImmediate(resolve));
      const replacement = {csrf_token: "replacement"};
      state.bootstrap = replacement;
      element("notice").textContent = "Current session";
      element("media-usage").textContent = "Current image list";
      release();
      await pending;
      const expected = stage === "readback" ? [url, "/api/images?offset=0"] : [url];
      assert.deepEqual(calls.slice(firstCall).map(call => call.url), expected);
      assert.equal(state.bootstrap, replacement);
      assert.equal(element("notice").textContent, "Current session");
      assert.equal(element("media-usage").textContent, "Current image list");
      if (stage !== "readback") {
        assert.equal(resets, beforeResets);
        assert.equal(removed, beforeRemoval);
      }
      assert.equal(replies.length, 0);
    }
  }
  form.reset = originalReset;
  console.log("Retired image writes and readbacks leave the replacement session alone: OK");
}

async function checkInterruptedImagePagination() {
  const list = element("image-list");
  list.replaceChildren = () => { list.children = []; };
  list.append = (row) => list.appendChild(row);
  const items = (ids, count, next_offset, generation = 7) => ({
    images: ids.map(id => ({id, bytes: 42, width: 3, height: 4})),
    used_bytes: count * 42, free_bytes: 420 - count * 42, image_count: count, generation, next_offset
  });
  element("image-upload").files = [new Blob(["fixture"], {type: "image/jpeg"})];
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  replies.push({status: 201, body: {id: 3}}, {status: 200, body: items([1, 2, 3], 3, false)});
  await submit("image-upload-form");
  assert.equal(list.children.length, 3);
  const original = [...list.children];
  const before = calls.length;
  replies.push({status: 200, body: {removed: true}},
    {status: 200, body: items([2], 2, true)}, {status: 503, body: {error: "storage_busy"}});
  const remove = {dataset: {imageId: "1"}, closest: () => original[0]};
  await list.listeners.click({target: {closest: () => remove}});
  assert.deepEqual(calls.slice(before).map(({options, url}) => [options.method, url]), [
    ["DELETE", "/api/images?id=1"], ["GET", "/api/images?offset=0"], ["GET", "/api/images?offset=1"]
  ]);
  assert.deepEqual(list.children, original.slice(1));
  assert.equal(element("media-usage").textContent, "Status unbekannt.");
  assert.equal(element("notice").textContent, "Bild entfernt.");
  replies.push({status: 201, body: {id: 4}},
    {status: 200, body: items([2], 3, true)}, {status: 200, body: items([2, 4], 3, false)});
  await submit("image-upload-form");
  assert.deepEqual(list.children, original.slice(1));
  assert.equal(element("media-usage").textContent, "Status unbekannt.");

  replies.push({status: 201, body: {id: 5}},
    {status: 200, body: items([2], 3, true)}, {status: 200, body: items([3, 5], 3, false, 9)});
  await submit("image-upload-form");
  assert.deepEqual(list.children, original.slice(1));
  assert.equal(element("media-usage").textContent, "Status unbekannt.");

  replies.push({status: 201, body: {id: 5}},
    {status: 200, body: items([2], 3, true)}, {status: 200, body: items([3, 5], 3, false)});
  await submit("image-upload-form");
  assert.equal(list.children.length, 3);
  assert.ok(list.children.every(row => !original.includes(row)));
  assert.equal(replies.length, 0);
  console.log("Interrupted and mixed-generation pagination preserve the previous list and confirmed deletion: OK");
}

async function checkCatalogRefreshDuringPagination() {
  const page = (offset, ids) => ({
    offset, catalog_count: 4, images: ids.map(id => ({
      id, variants: [{profile: 0, bytes: 42, width: 3, height: 4}]
    }))
  });
  const button = element("catalog-more");
  replies.push({status: 200, body: page(0, [0])});
  await window.__loadCatalog();
  assert.equal(window.__testState.catalogOffset, 1);
  let release;
  const hold = new Promise(resolve => { release = resolve; });
  const before = calls.length;
  replies.push({status: 200, body: page(0, [0, 1]), hold},
    {status: 200, body: page(1, [1])});
  const refresh = window.__loadCatalog();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(button.disabled, true);
  const pagination = invoke(button.id);
  release();
  await Promise.all([refresh, pagination]);
  assert.deepEqual(calls.slice(before).map(({url}) => url), ["/api/catalog/images?offset=0"]);
  assert.equal(window.__testState.catalogOffset, 2);
  assert.equal(button.disabled, false);
  assert.equal(replies.length, 1);
  replies.pop();
  replies.push({status: 200, body: page(2, [2, 3])});
  await invoke(button.id);
  assert.equal(window.__testState.catalogOffset, 4);
  assert.equal(button.hidden, true);
  assert.equal(replies.length, 0);

  const firstHold = new Promise(resolve => { release = resolve; });
  let releaseSecond;
  const secondHold = new Promise(resolve => { releaseSecond = resolve; });
  replies.push({status: 200, body: page(0, [0]), hold: firstHold},
    {status: 200, body: page(0, [0, 1]), hold: secondHold});
  const first = window.__loadCatalog();
  const second = window.__loadCatalog();
  release();
  await first;
  assert.equal(button.disabled, true);
  releaseSecond();
  await second;
  assert.equal(button.disabled, false);
  assert.equal(window.__testState.catalogOffset, 2);
  assert.equal(replies.length, 0);

  const delayedAppend = new Promise(resolve => { release = resolve; });
  replies.push({status: 200, body: page(2, [2, 3]), hold: delayedAppend},
    {status: 503, body: {error: "catalog_unavailable"}});
  const oldPage = invoke(button.id);
  const failedRefresh = assert.rejects(window.__loadCatalog(), error => error.status === 503);
  release();
  await Promise.all([oldPage, failedRefresh]);
  assert.equal(window.__testState.catalogOffset, 2);
  assert.equal(button.hidden, false);
  assert.equal(button.disabled, false);

  const delayedFailure = new Promise(resolve => { release = resolve; });
  replies.push({status: 503, body: {error: "catalog_unavailable"}, hold: delayedFailure},
    {status: 200, body: page(0, [0, 1])});
  const superseded = window.__loadCatalog();
  const current = window.__loadCatalog();
  release();
  await Promise.all([superseded, current]);
  assert.equal(window.__testState.catalogOffset, 2);

  const delayedSession = new Promise(resolve => { release = resolve; });
  replies.push({status: 200, body: page(0, [0]), hold: delayedSession});
  const previousSession = window.__testState.bootstrap;
  const obsoleteSession = window.__loadCatalog();
  window.__testState.bootstrap = null;
  release();
  await obsoleteSession;
  assert.equal(window.__testState.catalogOffset, 2);
  assert.equal(button.disabled, false);
  window.__testState.bootstrap = previousSession;
  assert.equal(replies.length, 0);
  console.log("Catalog refresh discards superseded pages, errors and session replies: OK");
}

async function checkConcurrentImageRefresh() {
  const remove = (imageId) => element("image-list").listeners.click({
    target: {closest: () => ({dataset: {imageId}, closest: () => null})}
  });
  const image = (id) => ({id, bytes: 42, width: 3, height: 4});
  const page = (id, count, next_offset) => ({
    images: id ? [image(id)] : [], used_bytes: count * 42, free_bytes: 420 - count * 42,
    image_count: count, generation: 7, next_offset
  });
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  const before = calls.length;
  let release;
  const hold = new Promise((resolve) => { release = resolve; });
  replies.push({status: 200, body: {removed: true}}, {status: 200, body: page(2, 4, true), hold});
  const old = remove("1");
  await new Promise((resolve) => setImmediate(resolve));
  assert.deepEqual(calls.slice(before).map(({url}) => url), ["/api/images?id=1", "/api/images?offset=0"]);
  replies.push({status: 200, body: {removed: true}}, {status: 200, body: page(4, 3, true)},
    {status: 200, body: page(3, 1, false)}, {status: 200, body: page(5, 3, false)});
  const current = remove("2");
  release();
  await Promise.all([old, current]);
  assert.deepEqual(calls.slice(before).map(({url}) => url), [
    "/api/images?id=1", "/api/images?offset=0", "/api/images?id=2",
    "/api/images?offset=1", "/api/images?offset=0"
  ], "obsolete image list must not request another page once a new list starts");
  assert.equal(element("media-usage").textContent, "1 Bilder · 42 von 420 Byte belegt");
  assert.equal(replies.length, 1);
  replies.pop();
  console.log("New image list stops pagination from an older refresh: OK");
}

const keptWifi = {id: 1, ssid: "fixture-kept", priority: 1, secured: true};
const editedWifi = {id: 2, ssid: "fixture-edited", priority: 2, secured: false};

const initialWifiRevision = "a".repeat(32);
function wifiReply(profiles, revision = initialWifiRevision) {
  return {status: 200, body: {configured: true, recovery_available: true, profile_limit: 4, revision, profiles}};
}

async function wifiListAction(action, dataset) {
  const selector = `button[data-profile-${action}]`;
  await element("wifi-profile-list").listeners.click({
    target: {closest: (query) => query === selector ? {dataset} : null}
  });
}

async function loadWifiEdit() {
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  replies.push({status: 200, body: {configured: true, mode: 0, setup_open: false, revision: "online", time_source: ""}},
    wifiReply([keptWifi, editedWifi]));
  await window.__loadRuntimeSetup();
  await window.__loadWifi();
  await wifiListAction("edit", {profileEdit: "1"});
  assert.equal(element("wifi-profile-form").dataset.editId, "2");
  element("wifi-ssid").value = "fixture-user-edit";
}

async function checkWifiValidEdit() {
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  const atCapacity = wifiReply([keptWifi, editedWifi]);
  atCapacity.body.profile_limit = 2;
  replies.push(atCapacity);
  await window.__loadWifi();
  assert.equal(element("wifi-profile-save").disabled, true);
  await wifiListAction("edit", {profileEdit: "1"});
  assert.equal(element("wifi-profile-save").disabled, false, "existing profile remains editable at capacity");
  element("wifi-ssid").value = "fixture-user-edit";
  const before = calls.length;
  element("wifi-open").checked = false;
  for (const password of ["a".repeat(64), "é".repeat(32)]) {
    element("wifi-password").value = password;
    await submit("wifi-profile-form");
    assert.equal(calls.length, before, "keys longer than 63 UTF-8 bytes must not be sent");
    assert.equal(element("notice").textContent, "SSID oder WLAN-Schlüssel hat eine ungültige Länge.");
  }
  element("wifi-password").value = "";
  element("wifi-open").checked = true;
  replies.push({status: 200, body: {saved: true}}, wifiReply([keptWifi, editedWifi]));
  await submit("wifi-profile-form");
  assert.deepEqual(calls.slice(before).map(call => [call.options.method, call.url]),
    [["PUT", "/api/wifi/profiles"], ["GET", "/api/wifi"]]);
  assert.deepEqual(JSON.parse(calls[before].options.body).profiles, [
    {id: 1, ssid: keptWifi.ssid, priority: 1, credential: "keep", password: ""},
    {id: 2, ssid: "fixture-user-edit", priority: 2, credential: "open", password: ""}
  ]);
  assert.equal(calls[before].options.headers["X-Katmed-CSRF"], "synthetic-csrf");
  assert.equal(element("notice").classList.error, false);
  console.log("Wi-Fi valid edit preserves target ID, other profile and CSRF: OK");
}

async function checkWifiEditorPending() {
  const form = element("wifi-profile-form");
  const query = form.querySelectorAll;
  const reset = form.reset;
  const inputs = ["wifi-ssid", "wifi-password", "wifi-priority", "wifi-open"].map(element);
  let resets = 0;
  form.querySelectorAll = selector => selector === "input" ? inputs : query(selector);
  form.reset = () => {
    resets++;
    element("wifi-ssid").value = "";
    element("wifi-password").value = "";
    element("wifi-open").checked = false;
  };
  try {
    for (const status of [200, 503]) {
      await loadWifiEdit();
      const saved = status === 200;
      element("wifi-open").checked = saved;
      element("wifi-password").value = saved ? "" : "synthetic-passphrase";
      element("wifi-open").listeners.change();
      let release;
      const hold = new Promise((resolve) => { release = resolve; });
      replies.push({status, body: {}, hold});
      if (status === 200) replies.push(wifiReply([keptWifi, editedWifi]));
      const before = calls.length;
      const pending = submit(form.id);
      try {
        assert.ok(inputs.every(input => input.disabled), "Wi-Fi editor remains locked until the reply");
        await submit(form.id);
      } finally {
        release();
        await pending;
      }
      assert.equal(calls.slice(before).filter(call => call.options.method === "PUT").length, 1);
      assert.equal(element("wifi-ssid").disabled, false);
      assert.equal(element("wifi-priority").disabled, false);
      assert.equal(element("wifi-open").disabled, false);
      assert.equal(element("wifi-password").disabled, false);
      assert.equal(resets, 1, "only a confirmed write resets the editor");
      assert.equal(element("wifi-password").value, saved ? "" : "synthetic-passphrase");
    }
  } finally {
    form.querySelectorAll = query;
    form.reset = reset;
  }
  console.log("Wi-Fi profile editor guards input until write result: OK");
}

async function checkWifiWriteRefresh() {
  const request = (call) => [call.options.method, call.url];
  for (const action of ["save", "delete"]) {
    await loadWifiEdit();
    window.__testShow("private-view");
    const before = calls.length;
    const deleting = action === "delete";
    replies.push({status: 200, body: deleting ? {removed: true} : {saved: true}},
      {status: 503, body: {error: "wifi_unavailable"}});
    if (deleting) await wifiListAction("delete", {profileDelete: "2"});
    else await submit("wifi-profile-form");
    assert.deepEqual(calls.slice(before).map(request), [
      deleting ? ["DELETE", "/api/wifi/profiles?id=2"] : ["PUT", "/api/wifi/profiles"],
      ["GET", "/api/wifi"]
    ]);
    assert.equal(element("notice").classList.error, false, "confirmed Wi-Fi mutation stays successful");
    assert.equal(element("wifi-state").textContent, "Status unbekannt.");
    assert.equal(element("wifi-profile-save").disabled, true);
    assert.equal(element("wifi-reconnect").disabled, true);
    assert.equal(element("wifi-reload").hidden, false);
    await submit("wifi-profile-form");
    await wifiListAction("delete", {profileDelete: "1"});
    await invoke("wifi-reconnect");
    assert.equal(calls.length, before + 2, "stale list cannot trigger a write or reconnect");
    const updated = deleting ? [keptWifi] : [keptWifi, {...editedWifi, ssid: "fixture-user-edit"}];
    replies.push(wifiReply(updated));
    await invoke("wifi-reload");
    assert.deepEqual(calls.slice(before + 2).map(request), [["GET", "/api/wifi"]]);
    assert.equal(element("wifi-profile-form").dataset.editId, undefined);
    assert.equal(element("wifi-profile-save").disabled, false);
    assert.equal(element("wifi-reconnect").disabled, false);
    assert.equal(element("wifi-reload").hidden, true);
    assert.equal(replies.length, 0);
  }
  for (const action of ["save", "delete"]) {
    await loadWifiEdit();
    window.__testShow("private-view");
    const before = calls.length;
    const deleting = action === "delete";
    element("wifi-password").value = "fixture-secret";
    replies.push({status: 200, body: deleting ? {removed: true} : {saved: true}},
      {status: 401, body: {error: "expired"}},
      {status: 200, body: {setup_required: false, authenticated: false}});
    if (deleting) await wifiListAction("delete", {profileDelete: "1"});
    else await submit("wifi-profile-form");
    assert.deepEqual(calls.slice(before).map(request), [
      deleting ? ["DELETE", "/api/wifi/profiles?id=1"] : ["PUT", "/api/wifi/profiles"],
      ["GET", "/api/wifi"], ["GET", "/api/bootstrap"]
    ]);
    assert.equal(element("private-view").hidden, true);
    assert.equal(element("login-view").hidden, false);
    assert.equal(element("notice").textContent, "Die Anmeldung ist abgelaufen. Bitte erneut anmelden.");
    assert.equal(element("notice").classList.error, true);
    assert.equal(element("wifi-password").value, "");
    assert.equal(replies.length, 0);
  }
  console.log("Wi-Fi save and delete handle failed refresh and expired login without repeating the write: OK");
}

async function checkWifiListConflictPreservesDraft() {
  await loadWifiEdit();
  window.__testShow("private-view");
  const password = element("wifi-password");
  const ssid = element("wifi-ssid");
  const form = element("wifi-profile-form");
  const editId = form.dataset.editId;
  password.value = "synthetic-still-editing";
  const updatedRevision = "b".repeat(32);
  const addedProfile = {id: 3, ssid: "Other fallback", priority: 3, secured: false};
  const profiles = [keptWifi, editedWifi, addedProfile];
  const before = calls.length;
  replies.push({status: 409, body: {error: "stale"}}, wifiReply(profiles, updatedRevision));
  await submit(form.id);
  assert.deepEqual(calls.slice(before).map(call => call.options.method), ["PUT", "GET"]);
  assert.equal(JSON.parse(calls[before].options.body).revision, initialWifiRevision);
  assert.equal(password.value,"synthetic-still-editing");
  assert.equal(ssid.value,"fixture-user-edit");
  assert.equal(form.dataset.editId,editId);
  assert.equal(window.__testState.wifiProfiles.length,3);
  assert.equal(element("notice").classList.error,true);
  replies.push({status: 200, body: {saved: true}}, wifiReply(profiles, updatedRevision));
  await submit(form.id);
  const retryBody = JSON.parse(calls[before + 2].options.body);
  assert.equal(retryBody.revision,updatedRevision);
  assert.ok(retryBody.profiles.some(profile => profile.id === addedProfile.id));
  assert.equal(replies.length,0);
  console.log("WLAN list conflict refreshes the new fallback and preserves the user's draft: OK");
}

async function checkWifiCompletionAfterSessionChange() {
  const cases = [
    {action: "save", method: "PUT", status: 200},
    {action: "delete", method: "DELETE", status: 200},
    {action: "reconnect", method: "POST", status: 200},
    {action: "reconnect", method: "POST", status: 401},
    {action: "save", method: "PUT", status: 503, duringRefresh: true},
    {action: "delete", method: "DELETE", status: 401, duringRefresh: true},
    {action: "reload", method: "GET", status: 401}
  ];
  for (const {action, method, status, duringRefresh} of cases) {
    await loadWifiEdit();
    window.__testShow("private-view");
    const before = calls.length;
    let release;
    const hold = new Promise(resolve => { release = resolve; });
    if (duringRefresh) replies.push({status: 200, body: {saved: true}});
    replies.push({status, hold, body: status === 401 ? {error: "expired"} : {}});
    const actions = {
      save: () => submit("wifi-profile-form"),
      delete: () => wifiListAction("delete", {profileDelete: "2"}),
      reconnect: () => invoke("wifi-reconnect"),
      reload: () => invoke("wifi-reload")
    };
    const pending = actions[action]();
    await new Promise(resolve => setImmediate(resolve));
    const expected = duringRefresh ? [method, "GET"] : [method];
    assert.deepEqual(calls.slice(before).map(call => call.options.method), expected);
    const current = {authenticated: true, csrf_token: "fixture-new-session"};
    const profileList = [keptWifi];
    window.__testState.bootstrap = current;
    window.__testState.wifiProfiles = profileList;
    element("wifi-profile-form").dataset.editId = "2";
    element("wifi-priority").value = "4";
    element("wifi-state").textContent = "Current profile list";
    element("notice").textContent = "Current session feedback";
    release();
    await pending;
    assert.deepEqual(calls.slice(before).map(call => call.options.method), expected,
      "the old action must not refresh or reauthenticate the new session");
    assert.equal(window.__testState.bootstrap, current);
    assert.equal(window.__testState.wifiProfiles, profileList);
    assert.equal(element("wifi-profile-form").dataset.editId, "2");
    assert.equal(element("wifi-priority").value, "4");
    assert.equal(element("wifi-state").textContent, "Current profile list");
    assert.equal(element("notice").textContent, "Current session feedback");
    assert.equal(replies.length, 0);
  }
  console.log("Wi-Fi responses from a previous session leave the current session untouched: OK");
}

async function checkWifiReconnectCanBeRequestedAgain() {
  await loadWifiEdit();
  window.__testShow("private-view");
  const button = element("wifi-reconnect");
  const setup = {configured: true, mode: 1, setup_open: false, revision: "mesh-only", time_source: ""};
  replies.push({status: 200, body: setup});
  await window.__loadRuntimeSetup();
  assert.equal(button.disabled, true, "stored mesh-only mode must disable the reconnect button");
  element("network-mode").value = "0";
  const beforeDisabledClick = calls.length;
  await invoke(button.id);
  assert.equal(calls.length, beforeDisabledClick, "an unsaved online selection cannot issue a reconnect");
  assert.equal(element("wifi-profile-save").disabled, false, "saved profiles remain editable in mesh-only mode");
  replies.push({status: 200, body: {...setup, mode: 2}});
  await window.__loadRuntimeSetup();
  assert.equal(button.disabled, true, "stored offline mode must disable the reconnect button");
  replies.push({status: 200, body: {...setup, mode: 0, configured: false}});
  await window.__loadRuntimeSetup();
  assert.equal(button.disabled, true, "an unconfigured device cannot schedule a reconnect");
  replies.push({status: 200, body: {...setup, mode: 0}});
  await window.__loadRuntimeSetup();
  assert.equal(button.disabled, false);

  let finishModeRead;
  const modeRead = new Promise(resolve => { finishModeRead = resolve; });
  replies.push({status: 200, body: {...setup, mode: 0}, hold: modeRead});
  const beforeModeRead = calls.length;
  const pendingMode = invoke("runtime-setup-refresh");
  assert.equal(button.disabled, true, "reconnect stays disabled while the stored mode is being checked");
  await invoke(button.id);
  finishModeRead();
  await pendingMode;
  assert.deepEqual(calls.slice(beforeModeRead).map(call => call.url), ["/api/runtime-setup"]);
  assert.equal(button.disabled, false);
  console.log("WLAN reconnect respects saved online, mesh-only and offline modes: OK");

  const before = calls.length;
  const accepted = {status: 202, body: {scheduled: true, reevaluate_priority: true, address_may_change: true}};
  replies.push(accepted);
  const first = invoke(button.id);
  assert.equal(button.disabled, true);
  await first;
  assert.equal(button.disabled, false, "HTTP 202 must not leave the reconnect button permanently disabled");

  let release;
  const hold = new Promise(resolve => { release = resolve; });
  replies.push(wifiReply([keptWifi]), {...accepted, hold});
  const refresh = window.__loadWifi();
  const second = invoke(button.id);
  let duplicate;
  try {
    await refresh;
    assert.equal(button.disabled, true, "status refresh must not enable an in-flight reconnect");
    duplicate = invoke(button.id);
  } finally { release(); await second; }
  await duplicate;
  assert.equal(button.disabled, false);
  assert.deepEqual(calls.slice(before).map(({options, url}) => [options.method, url]), [
    ["POST", "/api/wifi/reconnect"], ["GET", "/api/wifi"], ["POST", "/api/wifi/reconnect"]
  ]);
  assert.equal(replies.length, 0);
  console.log("Wi-Fi reconnect is available again after acceptance and guarded until its reply: OK");
}

async function checkWifiStaleEdit() {
  await loadWifiEdit();
  replies.push(wifiReply([keptWifi]));
  await window.__loadWifi();
  const beforeSubmit = calls.length;
  await submit("wifi-profile-form");
  assert.deepEqual(calls.slice(beforeSubmit), [], "stale Wi-Fi edit after reload must not send a request");
  assert.equal(element("notice").classList.error, true);
  assert.equal(element("notice").textContent, "Die Daten haben sich geändert. Aktuelle Werte wurden neu geladen.");
  assert.equal(element("wifi-profile-form").dataset.editId, undefined);

  replies.push(wifiReply([{...editedWifi, priority: 1}]));
  await window.__loadWifi();
  await wifiListAction("edit", {profileEdit: "0"});
  const beforeDelete = calls.length;
  replies.push({status: 200, body: {removed: true}}, wifiReply([]));
  await wifiListAction("delete", {profileDelete: "2"});
  assert.deepEqual(calls.slice(beforeDelete).map(call => [call.options.method, call.url]),
    [["DELETE", "/api/wifi/profiles?id=2"], ["GET", "/api/wifi"]]);
  assert.equal(element("wifi-profile-form").dataset.editId, undefined);
  assert.equal(element("wifi-profile-save").textContent, "Profil zur Liste hinzufügen");
  assert.equal(element("wifi-reconnect").disabled, true);
  assert.equal(element("wifi-limit").textContent, "0 von 4 WLAN-Profilen belegt. Priorität 1 ist die höchste.");
  assert.equal(element("wifi-state").textContent, "Wiederherstellungsweg verfügbar.");
  assert.equal(element("notice").classList.error, false);

  const replacement = {id: 3, ssid: "fixture-deliberate-new", priority: 1, secured: false};
  element("wifi-ssid").value = replacement.ssid;
  element("wifi-open").checked = true;
  const before = calls.length;
  replies.push({status: 200, body: {saved: true}}, wifiReply([replacement]));
  await submit("wifi-profile-form");
  assert.deepEqual(calls.slice(before).map(call => [call.options.method, call.url]),
    [["PUT", "/api/wifi/profiles"], ["GET", "/api/wifi"]]);
  assert.deepEqual(JSON.parse(calls[before].options.body).profiles, [
    {ssid: replacement.ssid, priority: 1, credential: "open", password: ""}
  ]);
  assert.equal(element("wifi-reconnect").disabled, false);
  assert.equal(element("notice").classList.error, false);
  assert.equal(replies.length, 0);
  console.log("Wi-Fi delete closes its editor, reload rejects stale edits, and adding a replacement works: OK");
}

async function checkRuntimeSetupActions(first) {
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  const form = element("runtime-setup-form");
  const saveButton = element("runtime-setup-save-fixture");
  const exitButton = element("runtime-setup-exit");
  const inputIds = ["setup-group", "setup-secret", "runtime-ssid", "runtime-password",
    "runtime-time-source", "runtime-datetime"];
  const fields = [...inputIds, "network-mode", "group-action"].map(element);
  form.querySelectorAll = selector => {
    const tags = selector.split(",").map(tag => tag.trim());
    return [...(tags.includes("button") ? [saveButton] : []),
      ...(tags.includes("input") ? inputIds.map(element) : []),
      ...(tags.includes("select") ? [element("network-mode"), element("group-action")] : [])];
  };
  const save = () => submit("runtime-setup-form");
  const exit = () => invoke("runtime-setup-exit");
  const stateText = element("runtime-setup-state");
  const notice = element("notice");
  const actions = {
    save: {run: save, other: exit, method: "PUT", url: "/api/runtime-setup",
      response: {saved: true, connection_will_close: true}, success: /^Gespeichert\./,
      failure: /^Einrichtung nicht bestätigt\./},
    exit: {run: exit, other: save, method: "POST", url: "/api/runtime-setup/exit",
      response: {connection_will_close: true}, success: /^Einrichtung verlassen\./,
      failure: /^Status unbekannt\./}
  };
  const action = actions[first];
  const revision = "synthetic-runtime-r1";
  const load = async () => {
    replies.push({status: 200, body: {configured: true, mode: 2, setup_open: true,
      clock_required: false, revision, time_source: ""}});
    await window.__loadRuntimeSetup();
  };
  const assertControls = (disabled) => {
    assert.equal(saveButton.disabled, disabled, "Save control availability");
    assert.equal(exitButton.disabled, disabled, "Leave control availability");
    assert.ok(fields.every(field => field.disabled === disabled), "Runtime Setup field availability");
  };
  const requestsSince = (start) => calls.slice(start).map(({url, options}) =>
    [options.method, url, JSON.parse(options.body).revision]);
  const expected = [[action.method, action.url, revision]];

  await load();
  const date = element("runtime-datetime");
  date.value = "";
  const invalidAt = calls.length;
  await save();
  assert.equal(calls.length, invalidAt, "offline input without local date must not submit");
  assert.match(notice.textContent, /^Vollständiges Berliner Datum und Uhrzeit eingeben/);
  assertControls(false);
  date.value = "2026-11-01T12:00";

  for (const failure of [null,{network:true},{status:200,body:{}},
    {status:503,body:{error:"commit_unknown"}}]) {
    const fails=failure!==null;
    if (fails) await load();
    const initialState = stateText.textContent;
    const initialNotice = notice.textContent;
    const start = calls.length;
    let release;
    const hold = new Promise(resolve => { release = resolve; });
    replies.push({...(failure || {status:200,body:action.response}), hold},
      {status: 409, body: {error: "conflict"}}, {status: 409, body: {error: "conflict"}});
    const pending = action.run();
    const controlsWhilePending = [saveButton, exitButton, ...fields].every(control => control.disabled);
    const overlap = action.other();
    const duplicate = action.run();
    assert.deepEqual(requestsSince(start), expected, "only the first fetch may start while held");
    assert.equal(stateText.textContent, initialState, "do not confirm a pending operation");
    release();
    await Promise.all([pending, overlap, duplicate]);
    assert.deepEqual(requestsSince(start), expected, `${first} overlap/duplicate queued a stale request`);
    assert.ok(controlsWhilePending, "Runtime Setup fields and controls remain disabled while waiting");
    assert.equal(replies.splice(0).length, 2, "conflict replies must stay unused");
    assertControls(true);
    assert.equal(element("runtime-setup-refresh").hidden,!fails);

    if (fails) {
      assert.equal(stateText.textContent, initialState, "failed action must not announce a reboot");
      assert.match(notice.textContent, action.failure);
      const afterFailure=calls.length;
      replies.push({status: 409, body: {error: "stale"}}, {status: 409, body: {error: "stale"}});
      await save();
      await exit();
      assert.equal(calls.length,afterFailure,"an unconfirmed setup mutation blocks both write actions until readback");
      assert.equal(replies.splice(0).length,2,"neither stale write was sent");
      let finishRead;
      const readHold = new Promise(resolve => { finishRead = resolve; });
      replies.push({status: 200, hold: readHold, body: {configured: true,mode: 2,setup_open: true,
        clock_required: false,revision:"synthetic-runtime-r2",time_source:""}});
      const reading = invoke("runtime-setup-refresh");
      const fieldsDisabled = fields.every(field => field.disabled);
      finishRead();
      await reading;
      assert.ok(fieldsDisabled, "a pending read must not allow edits that its reply could overwrite");
      assert.deepEqual(calls.slice(afterFailure).map(({url,options})=>[url,options.method]),
        [["/api/runtime-setup","GET"]],"refresh only reads the current state");
      assertControls(false);
      replies.push({status: 200, body: action.response});
      await action.run();
      const last=calls.at(-1);
      assert.equal(last.url,action.url);
      assert.equal(last.options.method,action.method);
      assert.equal(JSON.parse(last.options.body).revision,"synthetic-runtime-r2","an explicit retry uses the fresh revision");
    } else {
      assert.equal(notice.textContent, initialNotice, "no late error after successful reboot confirmation");
    }
    assert.match(stateText.textContent, action.success);
    const afterSuccess = calls.length;
    await save();
    await exit();
    assert.equal(calls.length, afterSuccess, "success consumes the revision for both actions");
  }
  await load();
  const rejected=calls.length;
  replies.push({status:422,body:{error:"invalid"}});
  await action.run();
  assert.match(notice.textContent,/^Ungültige Eingabe\./);
  assertControls(false);
  assert.equal(element("runtime-setup-refresh").hidden,true);
  replies.push({status:200,body:action.response});
  await action.run();
  assert.deepEqual(requestsSince(rejected),[...expected,...expected],
    "a confirmed validation rejection permits a correction with the same revision");

  await load();
  element("setup-secret").value="synthetic-group-secret";
  element("runtime-password").value="synthetic-wifi-password";
  replies.push({status:401,body:{error:"login_required"}},
    {status:200,body:{setup_required:false,authenticated:false}});
  await action.run();
  assert.equal(element("login-view").hidden,false);
  assert.equal(element("setup-secret").value,"","group input is cleared when authentication is lost");
  assert.equal(element("runtime-password").value,"","Wi-Fi input is cleared when authentication is lost");
  assert.equal(replies.length, 0);
  console.log(`runtime setup ${first}: field availability, mutual exclusion, validation and uncertainty readback PASS`);
}

(async () => {
  await window.__testStartup;
  if (process.argv[2] === "image_upload") {
    await checkImageUpload();
    await checkImageWriteRefresh();
    await checkImageWriteAfterSessionChange();
    await checkConcurrentImageRefresh();
    await checkInterruptedImagePagination();
    await checkCatalogRefreshDuringPagination();
    console.log("image upload errors, request body and successful retry PASS");
    return;
  }
  if (process.argv[2] === "runtime_setup_save" || process.argv[2] === "runtime_setup_exit") {
    await checkRuntimeSetupActions(process.argv[2] === "runtime_setup_save" ? "save" : "exit");
    return;
  }
  if (process.argv[2] === "wifi_session_completion") {
    await checkWifiCompletionAfterSessionChange();
    return;
  }
  if (process.argv[2] === "wifi_valid_edit") {
    await checkWifiValidEdit();
    return;
  }
  if (process.argv[2] === "setup_time_source") {
    replies.push({status: 200, body: {configured: true, mode: 0, setup_open: false,
      revision: "synthetic-setup", time_source: "ntp-readback-162.example.test"}});
    await window.__loadRuntimeSetup();
    assert.equal(element("runtime-time-source").value, "ntp-readback-162.example.test");
    replies.push({status: 200, body: {configured: false, mode: 2, setup_open: true,
      revision: "synthetic-empty", time_source: ""}});
    await window.__loadRuntimeSetup();
    assert.equal(element("runtime-time-source").value, "");
    for (const invalid of [undefined, null, 42, "x".repeat(64)]) {
      replies.push({status: 200, body: {configured: true, mode: 0,
        revision: "synthetic-invalid", time_source: invalid}});
      await assert.rejects(window.__loadRuntimeSetup(), /Invalid setup state/);
    }
    console.log("setup time_source: saved input prefill, empty state and bounded response PASS");
    return;
  }
  if (process.argv[2] === "system_datetime") {
    window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
    const config = {revision: "synthetic-before", medication_hours: "6", image_hours: "8",
      next_due_hhmm: null, next_due_state: "none", restore_status: "none",
      clock_style: "digital_large", orientation: 0, rotation: "off",
      orientation_auto_supported: true, orientation_automatic: true,
      brightness: "40", night_enabled: "off", night_start: "22:00", night_end: "07:00",
      system_datetime: "2026-11-01T12:00",
      night_copy: {local_saved: false, active: false, finished: false,
        membership_known: false, expected: 0, acknowledged: 0, rejected: 0}};
    window.__renderConfig(config);
    const input = element("system-datetime");
    input.value = "2026-11-01T12:34";
    const button = {disabled: false};
    const form = {dataset: {field: "system_datetime"},
      elements: {namedItem: () => input}, reportValidity: () => true,
      querySelectorAll: () => [button]};
    const before = calls.length;
    replies.push({status: 200, body: {...config, revision: "synthetic-after",
      system_datetime: "2026-11-01T12:34", accepted_system_datetime: input.value}},
      {status: 200, body: {...config, revision: "synthetic-after", system_datetime: "2026-11-01T12:35"}});
    await window.__saveField(form);
    assert.equal(calls.length, before + 2, "independent clock save must reach PUT and current-clock GET");
    assert.deepEqual(JSON.parse(calls[before].options.body), {
      field: "system_datetime", value: "2026-11-01T12:34", revision: "synthetic-before"});
    assert.equal(calls[before].url, "/api/config");
    assert.equal(calls[before].options.method, "PUT");
    assert.equal(calls[before].options.headers["X-Katmed-CSRF"], "synthetic-csrf");
    assert.equal(calls[before + 1].options.method, "GET");
    assert.equal(element("save-status").textContent, "Gespeichert und bestätigt.");
    assert.equal(input.value, "2026-11-01T12:35", "readback is the advancing clock, not an input echo");
    assert.equal(button.disabled, false);
    for (const badReadback of ["missing-ack", "unknown-clock", "wrong-ack"]) {
      const current = {...config, revision: "synthetic-after", system_datetime: "2026-11-01T12:35"};
      window.__renderConfig(current);
      input.value = "2026-11-01T13:00";
      const committed = {...current};
      if (badReadback !== "missing-ack") committed.accepted_system_datetime =
        badReadback === "wrong-ack" ? "2026-11-01T12:00" : input.value;
      replies.push({status: 200, body: committed}, {status: 200, body: {
        ...current, system_datetime: badReadback === "unknown-clock" ? null : current.system_datetime}});
      await window.__saveField(form);
      assert.equal(element("save-status").textContent, "Speichern nicht bestätigt.", badReadback);
      assert.equal(button.disabled, false);
    }
    window.__renderConfig({...config, system_datetime: null});
    assert.equal(input.value, "", "unknown clock must not prefill a guessed time");
    assert.equal(window.__validConfig({...config, system_datetime: undefined}), false);
    input.value = "2026-03-29T02:30";
    replies.push({status: 422, body: {error: "invalid"}});
    await window.__saveField(form);
    assert.equal(element("save-status").textContent, "Speichern nicht bestätigt.");
    assert.equal(input.value, "2026-03-29T02:30");
    input.value = "2026-11-01T14:00";
    const beforeUnknown = calls.length;
    replies.push({status: 503, body: {error: "commit_unknown"}});
    await window.__saveField(form);
    assert.equal(element("save-status").textContent, "Speichern nicht bestätigt.");
    assert.equal(element("notice").textContent, "Status unbekannt.");
    assert.equal(input.value, "2026-11-01T14:00");
    assert.equal(window.__testState.config.revision, config.revision);
    assert.equal(calls.length, beforeUnknown + 1, "an uncertain save sends no automatic retry");
    assert.equal(button.disabled, false);
    assert.ok(calls.slice(before).every(call => call.url === "/api/config"), "no setup/network/reset endpoint");
    console.log("independent system datetime: real saveField PUT/current readback passed");
    return;
  }
  window.__testState.bootstrap={csrf_token:"synthetic-csrf"};
  if (process.argv[2] !== "display_contract") {
  replies.push({status:200,body:{identifier:""}});
  await window.__loadAcmeIdentifier();
  assert.equal(element("acme-identifier").value,"");
  element("acme-identifier").value="device.example.invalid";
  replies.push({status:200,body:{identifier:"device.example.invalid"}});
  await submit("acme-identifier-form");
  assert.equal(calls.at(-1).url,"/api/acme-identifier");
  assert.equal(calls.at(-1).options.method,"PUT");
  assert.equal(calls.at(-1).options.headers["X-Katmed-CSRF"],"synthetic-csrf");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body),{identifier:"device.example.invalid",previous:""});
  element("acme-identifier").value="";
  replies.push({status:200,body:{identifier:""}});
  await submit("acme-identifier-form");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body),{identifier:"",previous:"device.example.invalid"});
  // A different authenticated client changed the token after this form loaded.
  let identifierCalls=calls.length;
  element("acme-identifier").value="wanted.example.invalid";
  replies.push({status:409,body:{error:"stale"}},
    {status:200,body:{identifier:"other.example.invalid"}});
  await submit("acme-identifier-form");
  assert.equal(calls.length,identifierCalls+2,"409 must GET the identifier endpoint");
  assert.equal(calls.at(-1).url,"/api/acme-identifier");
  assert.equal(calls.at(-1).options.method,"GET");
  assert.equal(element("acme-identifier").value,"other.example.invalid");
  element("acme-identifier").value="wanted.example.invalid";
  replies.push({status:200,body:{identifier:"wanted.example.invalid"}});
  await submit("acme-identifier-form");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body),{
    identifier:"wanted.example.invalid",previous:"other.example.invalid"});
  element("acme-identifier").value="new.example.invalid";
  replies.push({status:409,body:{error:"stale"}},{network:true});
  await submit("acme-identifier-form");
  assert.doesNotMatch(element("notice").textContent,/Aktuelle Werte wurden neu geladen/);
  identifierCalls=calls.length;
  replies.push({status:200,body:{identifier:"latest.example.invalid"}});
  await submit("acme-identifier-form");
  assert.equal(calls.length,identifierCalls+1,"failed reload invalidates the previous token; recover with GET only");
  assert.equal(calls.at(-1).options.method,"GET");
  assert.equal(element("acme-identifier").value,"latest.example.invalid");
  const identifier = element("acme-identifier");
  async function submitIdentifierWhileEditing(submitted, draft, response, followup) {
    identifier.value = submitted;
    let finish;
    const hold = new Promise(resolve => { finish = resolve; });
    replies.push({...response, hold});
    if (followup) replies.push(followup);
    const saving = submit("acme-identifier-form");
    identifier.value = draft;
    finish();
    await saving;
    assert.equal(identifier.value, draft, "a newer identifier draft stays in the input");
  }
  await submitIdentifierWhileEditing("saved.example.invalid", "new-draft.example.invalid",
    {status:200,body:{identifier:"saved.example.invalid"}});
  replies.push({status:200,body:{identifier:"new-draft.example.invalid"}});
  await submit("acme-identifier-form");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body), {
    identifier:"new-draft.example.invalid", previous:"saved.example.invalid"
  });
  await submitIdentifierWhileEditing("stale.example.invalid", "conflict-draft.example.invalid",
    {status:409,body:{error:"stale"}}, {status:200,body:{identifier:"external.example.invalid"}});
  replies.push({status:200,body:{identifier:"conflict-draft.example.invalid"}});
  await submit("acme-identifier-form");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body), {
    identifier:"conflict-draft.example.invalid", previous:"external.example.invalid"
  });
  for (const response of [
    {status:200,body:{identifier:"old-session.example.invalid"}},
    {status:409,body:{error:"stale"}},
    {status:401,body:{error:"unauthorized"}},
  ]) {
    window.__testState.bootstrap = {csrf_token:"previous-session"};
    replies.push({status:200,body:{identifier:"old-base.example.invalid"}});
    await window.__loadAcmeIdentifier();
    identifier.value = "old-session.example.invalid";
    let release;
    replies.push({...response,hold:new Promise(resolve => { release = resolve; })});
    const before = calls.length;
    const pending = submit("acme-identifier-form");
    await new Promise(resolve => setImmediate(resolve));
    await window.__testApplyBootstrap({authenticated:false,setup_required:false});
    assert.equal(identifier.value,"","leaving the private view clears the identifier draft");
    window.__testState.bootstrap = {csrf_token:"new-session"};
    identifier.value = "old-session.example.invalid";
    element("notice").textContent = "Current session";
    release();
    await pending;
    assert.equal(element("notice").textContent,"Current session");
    assert.deepEqual(calls.slice(before).map(call => call.url),["/api/acme-identifier"],
      "the retired save must not read or reload the replacement session");
    assert.equal(window.__testState.bootstrap.csrf_token,"new-session");
  }
  replies.push({status:200,body:{identifier:"current.example.invalid"}});
  const firstInNewSession = calls.length;
  await submit("acme-identifier-form");
  assert.deepEqual(calls.slice(firstInNewSession).map(call => call.options.method),["GET"],
    "the previous session's identifier is not available as a save revision");
  console.log("ACME identifier saves and conflict reloads preserve newer drafts: OK");
  }
  const config={revision:"synthetic-r1",medication_hours:"6",image_hours:"8",
    system_datetime:null,
    next_due_hhmm:null,next_due_state:"none",restore_status:"none",
    clock_style:"digital_large",orientation:0,rotation:"off",
    orientation_auto_supported:false,orientation_automatic:false,
    brightness:"100",night_enabled:"off",night_start:"22:00",night_end:"07:00",
    night_copy:{local_saved:false,active:false,finished:false,membership_known:false,expected:0,acknowledged:0,rejected:0}};
  assert.equal(window.__validConfig({...config,brightness:"0"}),false);
  assert.equal(window.__validConfig({...config,night_end:"22:00"}),false);
  window.__renderConfig({...config,next_due_state:"active",
    next_due_hhmm:"00:00",next_due_regular_hhmm:"02:30"});
  assert.equal(element("due-time").value,"02:30");
  assert.match(element("due-current").textContent,/00:00/);
  window.__renderConfig({...config,next_due_state:"paused_boot",next_due_hhmm:"02:30"});
  assert.equal(element("due-time").value,"02:30");
  window.__renderConfig(config);
  const dueTime = element("due-time");
  const previewButton = element("preview-due");
  element("due-form").reportValidity = () => true;
  const previewBody = (time) => ({time, preview_token:"synthetic-preview",
    regular_local:`01.01.2027 ${time}`, effective_local:`01.01.2027 ${time}`});
  for (const change of ["input", "revision", "failure"]) {
    let releasePreview;
    const holdPreview = new Promise(resolve => { releasePreview = resolve; });
    dueTime.value = "08:15";
    replies.push(change === "failure" ? {status:503,body:{error:"busy"},hold:holdPreview} :
      {status:200,body:previewBody("08:15"),hold:holdPreview});
    previewButton.listeners.click();
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(calls.at(-1).url,"/api/config/preview-time");
    if (change !== "revision") {
      dueTime.value = "09:15";
      dueTime.listeners.input();
    } else {
      window.__renderConfig({...config,revision:"synthetic-fresh"});
    }
    releasePreview();
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(window.__testState.preview,null,`a change to ${change} invalidates the pending preview`);
    assert.equal(element("save-due").disabled,true);
    assert.equal(element("due-preview").textContent,"Vor dem Speichern Vorschau prüfen.");
    if (change !== "revision") assert.equal(dueTime.value,"09:15");
    assert.equal(element("notice").hidden,true);
  }
  dueTime.value = "09:15";
  replies.push({status:200,body:previewBody("09:15")});
  previewButton.listeners.click();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(window.__testState.preview.time,"09:15");
  assert.equal(window.__testState.preview.revision,"synthetic-fresh");
  assert.equal(element("save-due").disabled,false);
  assert.match(element("due-preview").textContent,/09:15/);
  console.log("Due preview discards outdated replies and accepts a fresh one: OK");
  const brightness = element("brightness");
  const brightnessForm = element("brightness-form");
  brightnessForm.dataset.field = "brightness";
  brightnessForm.elements = {namedItem:() => brightness};
  brightnessForm.reportValidity = () => true;
  element("night-start").value = "21:45";
  brightness.value = "70";
  const beforeSave = calls.length;
  const confirmed = {...window.__testState.config,brightness:"70",revision:"synthetic-saved",
    system_datetime:"2026-12-31T19:58"};
  let releaseSave;
  const holdSave = new Promise(resolve => { releaseSave = resolve; });
  replies.push({status:200,body:confirmed,hold:holdSave},{status:200,body:confirmed});
  const pendingSave = window.__saveField(brightnessForm);
  await new Promise(resolve => setImmediate(resolve));
  brightness.value = "100"; // A new edit can return to the value saved before the request.
  releaseSave();
  await pendingSave;
  assert.deepEqual(calls.slice(beforeSave).map(call => call.options.method),["PUT","GET"]);
  assert.deepEqual(JSON.parse(calls[beforeSave].options.body),{field:"brightness",value:"70",revision:"synthetic-fresh"});
  assert.equal(window.__testState.config.brightness,"70");
  assert.equal(window.__testState.config.revision,"synthetic-saved");
  assert.equal(brightness.value,"100","a newer edit to the saved field remains unsaved");
  assert.equal(element("night-start").value,"21:45","saving brightness preserves a night draft");
  assert.equal(dueTime.value,"09:15","saving brightness preserves a due time draft");
  assert.equal(element("system-datetime").value,"2026-12-31T19:58","an untouched field adopts the readback");
  assert.equal(window.__testState.preview,null,"the newer revision requires a new due preview");
  assert.equal(element("save-due").disabled,true);
  console.log("Confirmed configuration save preserves draft inputs: OK");
  brightness.value = "55";
  const conflictStart = calls.length;
  const conflictWinner = {...confirmed, revision:"synthetic-conflict-winner",
    brightness:"68", image_hours:"9"};
  replies.push({status:409, body:{error:"stale"}}, {status:200, body:conflictWinner});
  await window.__saveField(brightnessForm);
  assert.deepEqual(calls.slice(conflictStart).map(call => call.options.method), ["PUT", "GET"]);
  assert.equal(window.__testState.config.revision, conflictWinner.revision);
  assert.equal(window.__testState.config.brightness, "68");
  assert.equal(brightness.value, "55", "a conflict must keep the attempted value as a draft");
  assert.equal(element("night-start").value, "21:45");
  assert.equal(dueTime.value, "09:15");
  assert.equal(element("image-hours").value, "9", "an untouched field adopts the current device value");
  assert.equal(element("save-status").textContent, "Speichern nicht bestätigt.");

  const retried = {...conflictWinner, revision:"synthetic-retried", brightness:"55"};
  const retryStart = calls.length;
  replies.push({status:200, body:retried}, {status:200, body:retried});
  await window.__saveField(brightnessForm);
  assert.deepEqual(JSON.parse(calls[retryStart].options.body), {
    field:"brightness", value:"55", revision:conflictWinner.revision});
  assert.equal(element("save-status").textContent, "Gespeichert und bestätigt.");

  brightness.value = "100";
  const failedRefreshStart = calls.length;
  replies.push({status:409, body:{error:"stale"}}, {status:503, body:{error:"busy"}});
  await window.__saveField(brightnessForm);
  assert.deepEqual(calls.slice(failedRefreshStart).map(call => call.options.method), ["PUT", "GET"]);
  assert.equal(window.__testState.config.revision, retried.revision);
  assert.equal(brightness.value, "100");
  assert.equal(element("notice").textContent, "Status unbekannt.");
  assert.equal(element("notice").classList.error, true);
  const conflictSession = window.__testState.bootstrap;
  const expiredRefreshStart = calls.length;
  window.__testShow("private-view");
  replies.push({status:409, body:{error:"stale"}}, {status:401, body:{error:"expired"}},
    {status:200, body:{setup_required:false, authenticated:false}});
  await window.__saveField(brightnessForm);
  assert.deepEqual(calls.slice(expiredRefreshStart).map(call => call.url),
    ["/api/config", "/api/config", "/api/bootstrap"]);
  assert.equal(window.__testState.config, null);
  assert.equal(element("private-view").hidden, true);
  assert.match(element("notice").textContent, /Anmeldung ist abgelaufen/);
  window.__testState.bootstrap = conflictSession;
  window.__renderConfig(retried);
  brightness.value = "100";
  console.log("Configuration conflict reload preserves drafts and reports failed readback: OK");
  const savingSession = window.__testState.bootstrap;
  const beforeReadback = calls.length;
  let releaseReadback;
  const holdReadback = new Promise(resolve => { releaseReadback = resolve; });
  const finalCommit = {...confirmed,brightness:"100",revision:"synthetic-finished"};
  replies.push({status:200,body:finalCommit},{status:200,body:finalCommit,hold:holdReadback});
  const endingSave = window.__saveField(brightnessForm);
  await new Promise(resolve => setImmediate(resolve));
  assert.deepEqual(calls.slice(beforeReadback).map(call => call.options.method),["PUT","GET"]);
  window.__testState.bootstrap = null;
  window.__testState.config = null;
  releaseReadback();
  await endingSave;
  assert.equal(window.__testState.config,null,"a late readback cannot restore a signed-out configuration");
  window.__testState.bootstrap = savingSession;
  window.__renderConfig(config);
  const nightStatus=element("night-copy-status");
  assert.equal(nightStatus.textContent,"Noch keine globale Nachtkopie");
  const beforeCopy=calls.length;
  element("night-start").value="21:30";
  element("due-time").value="08:15";
  element("brightness").value="75";
  window.__testState.preview={time:"08:15",revision:config.revision,token:"synthetic-preview"};
  element("save-due").disabled=false;
  const copied={...config,revision:"synthetic-copy-r2",
    night_copy:{local_saved:true,active:true,finished:false,membership_known:true,expected:3,acknowledged:1,rejected:1}};
  replies.push({status:200,body:copied});
  const copying=click("copy-night");
  await new Promise(resolve=>setImmediate(resolve));
  assert.equal(calls.length,beforeCopy+1);
  assert.equal(JSON.parse(calls.at(-1).options.body).field,"copy_night");
  assert.equal(JSON.parse(calls.at(-1).options.body).value,"copy");
  assert.equal(JSON.parse(calls.at(-1).options.body).revision,config.revision);
  assert.equal(nightStatus.textContent,"Mesh: 1/3 bestätigt, 1 abgelehnt, 1 offen");
  assert.equal(element("night-start").value,"21:30","starting the copy preserves an unsaved night schedule");
  assert.equal(element("due-time").value,"08:15","starting the copy preserves an unsaved due time");
  assert.equal(element("brightness").value,"75","starting the copy preserves unrelated input");
  assert.equal(window.__testState.config.night_start,config.night_start,"only saved values are copied");
  assert.equal(window.__testState.config.revision,copied.revision,"the accepted copy advances the save revision");
  assert.equal(window.__testState.preview,null,"a preview tied to the old revision must be repeated");
  assert.equal(element("save-due").disabled,true);
  assert.equal(timers.length,1);
  replies.push({status:200,body:{...copied,revision:"synthetic-concurrent",night_start:"23:00",
    night_copy:{...copied.night_copy,active:false,finished:true}}});
  timers.shift()();
  await copying;
  assert.deepEqual(calls.slice(beforeCopy).map(call=>call.options.method),["PUT","GET"]);
  assert.equal(nightStatus.textContent,"Mesh: 1/3 bestätigt, 1 abgelehnt, 1 ohne Bestätigung");
  assert.equal(element("night-start").value,"21:30","status polling preserves an unsaved night schedule");
  assert.equal(element("due-time").value,"08:15","status polling preserves an unsaved due time");
  assert.equal(window.__testState.config.revision,copied.revision,
    "a status poll must not adopt a newer save revision behind the editor");
  window.__renderConfig(window.__testState.config); // Language changes rerender this snapshot.
  assert.equal(nightStatus.textContent,"Mesh: 1/3 bestätigt, 1 abgelehnt, 1 ohne Bestätigung");
  let releaseCopyResponse;
  const copyResponse=new Promise(resolve=>{releaseCopyResponse=resolve;});
  const terminalCopy={...copied,revision:"synthetic-copy-r3",
    night_copy:{...copied.night_copy,active:false,finished:true,expected:0,acknowledged:0,rejected:0}};
  replies.push({status:200,body:terminalCopy,hold:copyResponse});
  const concurrentCopy=click("copy-night");
  await new Promise(resolve=>setImmediate(resolve));
  const readbackTime="2026-12-31T19:41";
  window.__renderConfig({...window.__testState.config,system_datetime:readbackTime});
  element("night-end").value="08:30";
  releaseCopyResponse();
  await concurrentCopy;
  assert.equal(window.__testState.config.revision,terminalCopy.revision,
    "a concurrent readback of the request revision still permits the accepted copy revision");
  assert.equal(window.__testState.config.system_datetime,readbackTime,"the concurrent readback stays current");
  assert.equal(element("night-end").value,"08:30","the terminal copy does not reset a new draft");
  assert.equal(nightStatus.textContent,"Mesh: 0/0 bestätigt, 0 abgelehnt, 0 ohne Bestätigung");
  assert.equal(timers.length,0,"a copy with no reachable followers completes without polling");
  replies.push({status:200,body:{...terminalCopy,night_copy:{...copied.night_copy,active:true,finished:false}}});
  const interruptedCopy=click("copy-night");
  await new Promise(resolve=>setImmediate(resolve));
  const beforeInterruptedPoll=calls.length;
  const session=window.__testState.bootstrap;
  window.__testState.bootstrap=null;
  window.__testState.config=null;
  assert.equal(timers.length,1);
  timers.shift()();
  await interruptedCopy;
  assert.equal(calls.length,beforeInterruptedPoll,"a scheduled status poll stops after logout");
  window.__testState.bootstrap=session;
  window.__renderConfig({...config,night_copy:{...config.night_copy,local_saved:true,finished:true}});
  assert.equal(nightStatus.textContent,"Mesh-Ergebnis noch unbekannt");
  window.__renderConfig(config);
  assert.equal(element("orientation").querySelector('option[value="auto"]'),null);
  assert.equal(window.__validConfig({...config,orientation_automatic:true}),false);
  const autoConfig={...config,orientation_auto_supported:true,orientation_automatic:true};
  window.__renderConfig(autoConfig);
  assert.equal(element("orientation").value,"auto");
  assert.ok(element("orientation").querySelector('option[value="auto"]'));
  window.__renderConfig({...autoConfig,orientation_automatic:false,orientation:90});
  assert.equal(element("orientation").value,"90");
  window.__renderConfig(autoConfig);
  const form=element("orientation-form");form.dataset.field="orientation";
  form.elements={namedItem:()=>element("orientation")};form.reportValidity=()=>true;
  // A transient sensor pose can change between commit and readback without
  // changing the accepted automatic policy or its revision.
  replies.push({status:200,body:autoConfig},{status:200,body:{...autoConfig,orientation:90}});
  await window.__saveField(form);
  assert.equal(JSON.parse(calls[calls.length-2].options.body).value,"auto");
  assert.equal(element("orientation").value,"auto");
  assert.match(element("save-status").textContent,/Gespeichert/);
  window.__renderConfig(config);
  assert.equal(element("orientation").querySelector('option[value="auto"]'),null);
  if (process.argv[2] === "display_contract") {
    console.log("display contract: night copy/local settings/C6-auto/manual selection passed");
    return;
  }
  replies.push({ status: 401, body: { error: "denied" } });
  await click("cert-login");
  assert.match(element("notice").textContent, /Anmeldung fehlgeschlagen/);
  replies.push({ status: 200, body: {} }, { status: 200,
    body: { setup_required: true, authenticated: false, setup_nonce: "test" } });
  await click("logout");
  assert.equal(element("notice").textContent, "Abgemeldet.");
  element("setup-password").value = "synthetic-long-password";
  element("setup-confirm").value = "synthetic-long-password";
  replies.push({ status: 401, body: { error: "denied" } });
  await submit("setup-form");
  assert.match(element("notice").textContent, /Einmalcode ungültig/);
  const certPem = "-----BEGIN CERTIFICATE-----\nsynthetic\n-----END CERTIFICATE-----";
  let oversizedCertificateRead = false;
  const beforeOversizedCertificate = calls.length;
  element("cert-file").files = [{ size: 2001, text: async () => {
    oversizedCertificateRead = true;
    return certPem.padEnd(2001);
  } }];
  await submit("cert-form");
  assert.equal(oversizedCertificateRead, false, "an oversized certificate must be rejected before reading it");
  assert.equal(calls.length, beforeOversizedCertificate, "an oversized certificate must never be sent");
  assert.match(element("notice").textContent, /2000 Byte/);
  const beforeBoundaryCertificate = calls.length;
  element("cert-file").files = [{ size: 2000,
    text: async () => certPem.padEnd(2000) }];
  replies.push({ status: 401, body: { error: "denied" } });
  await submit("cert-form");
  assert.deepEqual(calls.slice(beforeBoundaryCertificate).map(call => call.url), ["/api/client-cert"]);
  assert.match(element("notice").textContent, /Zertifikatsfreigabe ist falsch/);
  replies.push({ status: 401, body: { error: "denied" } });
  await submit("cert-remove-form");
  assert.match(element("notice").textContent, /Entfernen der Zertifikatsfreigabe/);
  for (const [form, field, endpoint] of [
    ["server-anchor-form", "server-anchor-file", "/api/server-anchor"],
    ["server-identity-form", "server-chain-file", "/api/server-identity"]
  ]) {
    const bootstrap = {csrf_token:"synthetic-confirmation"};
    element(field).files = element("cert-file").files;
    window.__testState.bootstrap = bootstrap;
    element("server-key").value = "ab".repeat(32);
    element("private-view").hidden = false;
    element("login-view").hidden = true;
    const beforeDenied = calls.length;
    replies.push({status:401, body:{error:"denied"}});
    await submit(form);
    assert.deepEqual(calls.slice(beforeDenied).map(call => call.url), [endpoint]);
    assert.equal(window.__testState.bootstrap, bootstrap,
      `invalid confirmation on ${endpoint} must preserve the authenticated session`);
    assert.equal(element("private-view").hidden, false);
    assert.equal(element("login-view").hidden, true);
    assert.match(element("notice").textContent, /Passwort zur Zertifikatsfreigabe ist falsch/);

    element("server-key").value = "ab".repeat(32);
    const beforeExpired = calls.length;
    replies.push({status:401, body:{error:"authentication_required"}}, {network:true});
    await submit(form);
    assert.deepEqual(calls.slice(beforeExpired).map(call => call.url), [endpoint,"/api/bootstrap"]);
    assert.equal(window.__testState.bootstrap, null);
    assert.equal(element("private-view").hidden, true);
    assert.equal(element("login-view").hidden, false);
    assert.match(element("notice").textContent, /Die Anmeldung ist abgelaufen/);
  }
  // Advanced owns the three interval fields and restores the parent scroll.
  await invoke("open-advanced");
  assert.equal(element("main-settings").hidden, true);
  assert.equal(element("advanced-view").hidden, false);
  window.scrollY = 0;
  await invoke("advanced-back");
  assert.equal(element("main-settings").hidden, false);
  assert.equal(window.scrollY, 130);

  // The real setup UI only offers Exit for a configured device in active AP
  // mode. The POST carries the current revision and leaves profile fields out.
  window.__testState.bootstrap={csrf_token:"synthetic-csrf"};
  replies.push({status:200,body:{configured:true,mode:0,setup_open:true,
    revision:"synthetic-setup-r1",time_source:"time.test"}});
  await window.__loadRuntimeSetup();
  assert.equal(element("runtime-setup-exit").hidden,false);
  assert.equal(element("runtime-setup-active").hidden,false);
  replies.push({status:200,body:{connection_will_close:true}});
  await invoke("runtime-setup-exit");
  assert.equal(calls.at(-1).url,"/api/runtime-setup/exit");
  assert.equal(calls.at(-1).options.method,"POST");
  assert.equal(calls.at(-1).options.headers["X-Katmed-CSRF"],"synthetic-csrf");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body),{revision:"synthetic-setup-r1"});
  replies.push({status:200,body:{configured:false,mode:2,setup_open:true,
    revision:"synthetic-fresh-r2",time_source:""}});
  await window.__loadRuntimeSetup();
  assert.equal(element("runtime-setup-exit").hidden,false);
  assert.equal(element("runtime-setup-active").hidden,false);
  replies.push({status:200,body:{connection_will_close:true}});
  await invoke("runtime-setup-exit");
  assert.equal(calls.at(-1).url,"/api/runtime-setup/exit");
  assert.deepEqual(JSON.parse(calls.at(-1).options.body),{revision:"synthetic-fresh-r2"});
  assert.match(element("runtime-setup-state").textContent,/Mesh benötigt eine sichere Gruppe/);
  await invoke("open-advanced");
  element("advanced-view").listeners.touchstart({touches: [{clientX: 8, clientY: 45}]});
  element("advanced-view").listeners.touchend({changedTouches: [{clientX: 100, clientY: 52}]});
  assert.equal(element("advanced-view").hidden, true);
  assert.equal(window.scrollY, 130);

  // Web may only open the physical-button tile, inspect status, or cancel.
  replies.push({status: 202, body: {display: "preparing"}},
    {status: 200, body: {display: "preparing"}});
  await invoke("factory-reset-start");
  assert.equal(element("factory-reset-dialog").open, true);
  assert.equal(document.activeElement, element("factory-reset-no"));
  assert.equal(calls.at(-1).url, "/api/factory-reset/status");
  assert.doesNotMatch(element("reset-status").textContent, /RESET-Taste/);
  replies.push({status: 200, body: {display: "press_reset"}});
  await timers.shift()();
  assert.match(element("reset-status").textContent, /RESET-Taste/);
  assert.equal(calls.some((call) => call.url === "/api/factory-reset/confirm"), false);
  replies.push({status: 200, body: {display: "idle"}});
  await invoke("factory-reset-no");
  assert.equal(element("factory-reset-dialog").open, false);
  const beforeStalePoll = calls.length;
  await timers.shift()();
  assert.equal(calls.length, beforeStalePoll);
  assert.equal(calls.some((call) => call.url === "/api/factory-reset/confirm"), false);

  replies.push({status: 200, body: {display: "press_reset"}});
  await invoke("factory-reset-status");
  assert.match(element("reset-status").textContent, /RESET-Taste/);
  replies.push({status: 202, body: {display: "preparing"}},
    {status: 200, body: {display: "preparing"}});
  await invoke("factory-reset-start");
  replies.push({status: 200, body: {display: "confirm_on_display"}});
  await timers.shift()();
  assert.match(element("reset-status").textContent, /neu Ja/);
  assert.ok(timers.length && timers[0].delay >= 3000);
  replies.push({status: 200, body: {display: "reset_stop_pending"}});
  await timers.shift()();
  assert.match(element("reset-status").textContent, /bislang keine Daten gelöscht/);
  assert.ok(timers.length && timers[0].delay >= 3000);
  replies.push({status: 409, body: {error: "reset_already_confirmed"}});
  await invoke("factory-reset-no");
  assert.equal(element("factory-reset-dialog").open, true);
  assert.match(element("reset-status").textContent, /Abbrechen ist nicht mehr möglich/);
  replies.push({status: 200, body: {display: "reset_committed"}});
  await timers.shift()();
  assert.match(element("reset-status").textContent, /Löschung/);
  assert.equal(calls.at(-1).url, "/api/factory-reset/status");
  element("factory-reset-dialog").close();
  replies.push({status: 202, body: {display: "preparing"}},
    {status: 200, body: {display: "unavailable"}});
  await invoke("factory-reset-start");
  assert.match(element("reset-status").textContent, /nicht geöffnet/);
  assert.doesNotMatch(element("reset-status").textContent, /RESET-Taste/);
  replies.push({status: 409, body: {error: "reset_not_prepared"}});
  await invoke("factory-reset-no");
  assert.match(element("reset-status").textContent, /Keine aktive Resetvorbereitung/);
  assert.equal(element("factory-reset-dialog").open, false);
  assert.match(element("notice").textContent, /Keine aktive Resetvorbereitung/);
  replies.push({status: 202, body: {display: "preparing"}}, {network: true});
  await invoke("factory-reset-start");
  assert.match(element("reset-status").textContent, /nicht erreichbar/);

  // Display cancels after Web has already shown the physical-button prompt.
  element("factory-reset-dialog").close();
  replies.push({status: 202, body: {display: "preparing"}},
    {status: 200, body: {display: "press_reset"}});
  await invoke("factory-reset-start");
  assert.match(element("reset-status").textContent, /RESET-Taste/);
  assert.ok(timers.length && timers[0].delay >= 3000);
  replies.push({status: 200, body: {display: "idle"}});
  await timers.shift()();
  assert.match(element("reset-status").textContent, /Keine aktive Resetvorbereitung/);
  assert.doesNotMatch(element("reset-status").textContent, /RESET-Taste/);
  assert.equal(timers.length, 0);

  // Leaving while Prepare is in flight must cancel before dialog opening;
  // a late accepted response must not resurrect the dialog.
  element("factory-reset-dialog").close();
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  let releasePrepare;
  const hold = new Promise((resolve) => { releasePrepare = resolve; });
  replies.push({status: 202, body: {display: "preparing"}, hold},
    {status: 409, body: {error: "reset_not_prepared"}},
    {status: 200, body: {display: "idle"}});
  const cancelBefore = calls.filter((call) => call.url === "/api/factory-reset/cancel").length;
  const statusBefore = calls.filter((call) => call.url === "/api/factory-reset/status").length;
  const pendingPrepare = invoke("factory-reset-start");
  assert.equal(element("factory-reset-dialog").open, false);
  windowEvents.pagehide();
  const leaveCancel = calls.at(-1);
  assert.equal(leaveCancel.url, "/api/factory-reset/cancel");
  assert.equal(leaveCancel.options.keepalive, true);
  assert.equal(leaveCancel.options.headers["X-Katmed-CSRF"], "synthetic-csrf");
  releasePrepare();
  await pendingPrepare;
  assert.equal(element("factory-reset-dialog").open, false);
  assert.equal(calls.filter((call) => call.url === "/api/factory-reset/cancel").length,
    cancelBefore + 2);
  assert.equal(calls.filter((call) => call.url === "/api/factory-reset/status").length,
    statusBefore);

  // A session loss can clear bootstrap while Prepare is still in flight.
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  let releaseViewPrepare;
  const viewHold = new Promise((resolve) => { releaseViewPrepare = resolve; });
  replies.push({status: 202, body: {display: "preparing"}, hold: viewHold},
    {status: 409, body: {error: "reset_not_prepared"}},
    {status: 200, body: {display: "idle"}});
  const viewCancelBefore = calls.filter((call) => call.url === "/api/factory-reset/cancel").length;
  const viewStatusBefore = calls.filter((call) => call.url === "/api/factory-reset/status").length;
  const pendingViewPrepare = invoke("factory-reset-start");
  window.__testState.bootstrap = null;
  window.__testShow("login-view");
  assert.equal(element("login-view").hidden, false);
  assert.equal(calls.at(-1).url, "/api/factory-reset/cancel");
  assert.equal(calls.at(-1).options.headers["X-Katmed-CSRF"], "synthetic-csrf");
  releaseViewPrepare();
  await pendingViewPrepare;
  assert.equal(element("factory-reset-dialog").open, false);
  assert.equal(calls.filter((call) => call.url === "/api/factory-reset/cancel").length,
    viewCancelBefore + 2);
  assert.equal(calls.filter((call) => call.url === "/api/factory-reset/status").length,
    viewStatusBefore);

  // A restored document with an open dialog must refresh its invalidated poll.
  window.__testState.bootstrap = {csrf_token: "synthetic-csrf"};
  element("factory-reset-dialog").showModal();
  replies.push({status: 200, body: {display: "press_reset"}});
  await invoke("factory-reset-status");
  assert.match(element("reset-status").textContent, /RESET-Taste/);
  replies.push({status: 200, body: {display: "idle"}},
    {status: 200, body: {display: "idle"}});
  windowEvents.pagehide();
  await windowEvents.pageshow();
  assert.match(element("reset-status").textContent, /Keine aktive Resetvorbereitung/);
  const afterRestore = calls.length;
  await timers.shift()();
  assert.equal(calls.length, afterRestore);
  element("factory-reset-dialog").close();
  assert.equal(calls.some((call) => call.url === "/api/factory-reset/confirm"), false);
  assert.equal(replies.length, 0);
  for (const [phase, control] of [
    ["prepare", "factory-reset-start"], ["status", "factory-reset-status"], ["cancel", "factory-reset-no"]
  ]) {
    window.__testState.bootstrap = {authenticated: true, csrf_token: "reset-session"};
    window.__testState.config = config;
    element("private-view").hidden = false;
    element("login-view").hidden = true;
    if (phase !== "prepare") {
      replies.push({status: 202, body: {display: "preparing"}},
        {status: 200, body: {display: "press_reset"}});
      await invoke("factory-reset-start");
      assert.equal(element("factory-reset-dialog").open, true);
    }
    const beforeExpiry = calls.length;
    replies.push({status: 401, body: {error: "authentication_required"}},
      {status: 200, body: {authenticated: false, setup_required: false}});
    await invoke(control);
    assert.deepEqual(calls.slice(beforeExpiry).map(call => call.url),
      [`/api/factory-reset/${phase}`, "/api/bootstrap"]);
    assert.equal(element("private-view").hidden, true);
    assert.equal(element("login-view").hidden, false);
    assert.equal(element("factory-reset-dialog").open, false);
    assert.equal(window.__testState.config, null);
    assert.match(element("notice").textContent, /Die Anmeldung ist abgelaufen/);
    if (phase !== "prepare") await timers.shift()();
    assert.equal(calls.length, beforeExpiry + 2, "stale reset polls must not make requests");
    assert.equal(replies.length, 0);
  }
  console.log("Expired reset session closes the dialog and stops polling: OK");
  // Execute the real authenticated initial loader path, not scheduler internals.
  const bodies = {
    "/api/config": config, "/api/acme-identifier": {identifier:""},
    "/api/runtime-setup": {configured:true,mode:0,revision:"setup-r1",setup_open:false,time_source:"time.test"},
    "/api/client-cert": {enrolled:false},
    "/api/server-identity": {state:"active"},
    "/api/wifi": {configured:true,recovery_available:true,profile_limit:8,revision:initialWifiRevision,profiles:[]},
    "/api/images?offset=0": {images:[],used_bytes:0,free_bytes:1024,image_count:0,generation:7,next_offset:false},
    "/api/catalog/images?offset=0": {images:[],catalog_count:0,offset:0},
    "/api/probe-after-failure": {ok:true}
  };
  const initialPaths = Object.keys(bodies).filter(url=>url!=="/api/probe-after-failure").sort();
  scenario = {bodies,active:0,peak:0,completed:[]};
  const initialCallStart = calls.length;
  await window.__testApplyBootstrap({setup_required:false,authenticated:true,device_name:"Synthetic"});
  assert.equal(scenario.peak,1,"authenticated initial API burst must be bounded");
  assert.deepEqual([...scenario.completed].sort(),initialPaths,"all intended loaders complete");
  assert.deepEqual(calls.slice(initialCallStart).map(call=>[call.options.method,call.url]), [
    ["GET", "/api/config"], ["GET", "/api/acme-identifier"],
    ["GET", "/api/runtime-setup"], ["GET", "/api/client-cert"],
    ["GET", "/api/server-identity"], ["GET", "/api/wifi"],
    ["GET", "/api/images?offset=0"], ["GET", "/api/catalog/images?offset=0"]
  ], "authenticated initial loaders retain their serialized order");
  const identityRead = calls.slice(initialCallStart).find(call=>call.url==="/api/server-identity");
  assert.equal(identityRead.options.credentials, "same-origin");
  assert.equal(identityRead.options.body, undefined);
  assert.equal(element("server-identity-state").textContent, "Serveridentität aktiviert und gespeichert.");
  assert.equal(element("clock-style").value,config.clock_style);
  assert.equal(element("brightness").value,config.brightness);
  assert.equal(element("network-mode").value,"0");
  scenario = {bodies,active:0,peak:0,completed:[],statuses:{"/api/images?offset=0":503}};
  await window.__testApplyBootstrap({setup_required:false,authenticated:true});
  assert.equal(element("private-view").hidden,false);
  assert.equal(element("save-status").textContent,"Aktuelle Werte geladen.");
  assert.equal(element("media-usage").textContent,"Status unbekannt.");
  assert.equal(window.__testState.config,config);
  assert.equal(scenario.peak,1);
  assert.deepEqual([...scenario.completed].sort(),initialPaths);

  const wifiForm = element("wifi-profile-form");
  const resetWifiForm = wifiForm.reset;
  wifiForm.reset = () => { element("wifi-ssid").value = ""; };
  wifiForm.dataset.editId = "1";
  element("wifi-ssid").value = "Previous Wi-Fi draft";
  window.__testState.wifiProfiles = [keptWifi];
  window.__testState.wifiRevision = "0".repeat(32);
  element("wifi-profile-save").disabled = false;
  scenario = {bodies,active:0,peak:0,completed:[],statuses:{"/api/wifi":503}};
  const beforeWifiLogin = calls.length;
  const replacementSession = window.__testApplyBootstrap({setup_required:false,authenticated:true});
  assert.equal(element("wifi-profile-save").disabled,true,"Wi-Fi editor stays locked during new session readback");
  await replacementSession;
  assert.equal(window.__testState.wifiProfiles.length,0);
  assert.equal(window.__testState.wifiRevision,null);
  assert.equal(wifiForm.dataset.editId,undefined);
  assert.equal(element("wifi-ssid").value,"");
  assert.equal(element("wifi-profile-save").disabled,true,"failed readback leaves Wi-Fi editor locked");
  assert.equal(element("wifi-reload").hidden,false,"a failed first read can be retried");
  await submit(wifiForm.id);
  assert.equal(calls.slice(beforeWifiLogin).some(call => call.options.method !== "GET"),false);
  scenario.statuses = {};
  await invoke("wifi-reload");
  assert.equal(element("wifi-profile-save").disabled,false);
  wifiForm.reset = resetWifiForm;
  console.log("WLAN draft and list do not cross authenticated sessions: OK");

  scenario = {bodies,active:0,peak:0,completed:[],statuses:{
    "/api/images?offset=0":503, "/api/catalog/images?offset=0":401}};
  await window.__testApplyBootstrap({setup_required:false,authenticated:true});
  assert.equal(element("private-view").hidden,true);
  assert.equal(element("login-view").hidden,false);
  assert.equal(window.__testState.bootstrap,null);
  assert.equal(window.__testState.config,null);
  assert.deepEqual([...scenario.completed].sort(),initialPaths);

  scenario = {bodies,active:0,peak:0,completed:[],reject:"/api/config"};
  await assert.rejects(window.__testApplyBootstrap({setup_required:false,authenticated:true}),
    error=>error.name==="TypeError");
  assert.equal(element("save-status").textContent,"Status unbekannt.");
  await window.__testApi("/api/probe-after-failure");
  assert.equal(scenario.peak,1);
  assert.deepEqual(scenario.completed.filter(url=>url!=="/api/probe-after-failure").sort(),initialPaths,
    "one failed loader must not poison or discard the independent queued loaders");
  assert.equal(scenario.completed.at(-1),"/api/probe-after-failure");
  scenario = null;

  // Replace an authenticated view while one of its original responses is held.
  // A stale private 401 must not lock the newer view, and successful stale
  // responses must not update its fields while the newer requests are pending.
  let finishOld, finishNew;
  const oldResponse = new Promise(resolve => { finishOld = resolve; });
  const newResponse = new Promise(resolve => { finishNew = resolve; });
  const olderBootstrap = {setup_required:false,authenticated:true,csrf_token:"older"};
  const newerBootstrap = {setup_required:false,authenticated:true,csrf_token:"newer"};
  const firstHydration = Object.keys(bodies).filter(url => url !== "/api/probe-after-failure");
  for (const url of firstHydration) {
    if (url === "/api/config") replies.push({status:401,body:{error:"session_expired"},hold:oldResponse});
    else if (url === "/api/acme-identifier") replies.push({status:200,body:{identifier:"older.invalid"}});
    else if (url === "/api/client-cert") replies.push({status:200,body:{enrolled:true,subject:"Older certificate"}});
    else if (url === "/api/server-identity") replies.push({status:200,body:{state:"pending"}});
    else if (url === "/api/images?offset=0") replies.push({status:200,body:{...bodies[url],used_bytes:100}});
    else if (url === "/api/wifi") replies.push({status:200,body:{...bodies[url],
      profiles:[{id:1,ssid:"Old network",priority:1,secured:true}]}});
    else replies.push({status:200,body:bodies[url]});
  }
  for (const url of firstHydration)
    replies.push({status:200,body:bodies[url],hold:url === "/api/config" ? newResponse : undefined});
  const acmeIdentifier = element("acme-identifier");
  acmeIdentifier.value = "";
  const detailIds = ["cert-state", "server-identity-state", "media-usage"];
  const detailsBefore = detailIds.map(id => element(id).textContent);
  const oldHydration = window.__testApplyBootstrap(olderBootstrap);
  const newHydration = window.__testApplyBootstrap(newerBootstrap);
  finishOld();
  await oldHydration;
  assert.equal(window.__testState.bootstrap,newerBootstrap,
    "a stale private 401 must not invalidate the newer authenticated view");
  assert.equal(element("private-view").hidden,false);
  assert.equal(acmeIdentifier.value,"","the old ACME reply must not populate the new view");
  assert.equal(window.__testState.wifiProfiles.length,0,"the old WLAN reply must not populate the new view");
  assert.deepEqual(detailIds.map(id => element(id).textContent),detailsBefore,
    "the older certificate and image responses must not replace the details");
  assert.equal(element("save-status").textContent,"Aktuelle Werte werden geladen.");
  finishNew();
  await newHydration;
  assert.equal(window.__testState.config,config);
  assert.equal(element("save-status").textContent,"Aktuelle Werte geladen.");
  assert.equal(replies.length,0);

  let finishQueueHead;
  const queueHead = new Promise(resolve => { finishQueueHead = resolve; });
  replies.push(wifiReply([keptWifi]));
  await window.__loadWifi();
  const queuedStart = calls.length;
  const savedNotice = element("notice").textContent;
  replies.push({status:200,body:{},hold:queueHead}, {status:200,body:{}});
  window.__testState.bootstrap = olderBootstrap;
  const headRequest = window.__testApi("/api/probe-before-session-change");
  const oldReconnect = invoke("wifi-reconnect");
  window.__testState.bootstrap = newerBootstrap;
  finishQueueHead();
  await headRequest;
  await oldReconnect;
  assert.deepEqual(calls.slice(queuedStart).map(call => call.url),["/api/probe-before-session-change"],
    "queued WLAN changes from the previous session must never be transmitted");
  assert.equal(element("notice").textContent,savedNotice,"a discarded action must not change the new view");
  await invoke("wifi-reconnect");
  const currentReconnect = calls.at(-1);
  assert.equal(currentReconnect.url,"/api/wifi/reconnect");
  assert.equal(currentReconnect.options.method,"POST");
  assert.equal(currentReconnect.options.headers["X-Katmed-CSRF"],"newer");
  assert.equal(replies.length,0);

  // Execute the ACTUAL registered language submit handler in the real app VM.
  // Minimal synthetic catalog only enables a second locale; translation quality
  // is not the subject of this host regression.
  const languageForm = element("language-form");
  const languageButton = {disabled:false};
  const oldLanguageButtons = languageForm.querySelectorAll;
  languageForm.querySelectorAll = selector => selector === "button" ? [languageButton] : [];
  for (const failedLoader of ["/api/wifi", "/api/images?offset=0",
                              "/api/catalog/images?offset=0", null]) {
    window.__testState.bootstrap = {csrf_token:"synthetic-csrf"};
    window.__testState.config = config;
    const unchangedConfig = JSON.stringify(config);
    const drafts = {"brightness":"73", "night-start":"21:45", "due-time":"23:14",
                    "system-datetime":"2026-12-31T21:16"};
    for (const [id, value] of Object.entries(drafts)) element(id).value = value;
    element("language-select").value = "de";
    const beforeLanguage = calls.length;
    scenario = {bodies:{...bodies,"/api/language":{language:"de"}},
                statuses:failedLoader ? {[failedLoader]:503} : {},
                active:0,peak:0,completed:[]};
    const pendingLanguage = languageForm.listeners.submit({currentTarget:languageForm,preventDefault(){}});
    assert.equal(languageButton.disabled,true,"language submit must retain its busy guard");
    await pendingLanguage;
    assert.equal(languageButton.disabled,false,"all completion paths release the busy guard");
    // A dependent failure must leave the request queue usable.
    await window.__testApi("/api/probe-after-failure");
    const actual = calls.slice(beforeLanguage);
    assert.deepEqual(actual.map(call=>call.url),["/api/language","/api/wifi",
      "/api/images?offset=0","/api/catalog/images?offset=0","/api/probe-after-failure"]);
    assert.equal(actual.filter(call=>call.options.method==="PUT").length,1,"never retry the committed locale");
    assert.deepEqual(JSON.parse(actual[0].options.body),{language:"de"});
    assert.equal(actual[0].options.headers["X-Katmed-CSRF"],"synthetic-csrf");
    assert.equal(window.__testState.language,"de","dependent failure must not roll back committed locale");
    assert.equal(document.documentElement.lang,"de");
    assert.equal(element("language-select").value,"de");
    assert.equal(JSON.stringify(window.__testState.config),unchangedConfig);
    for (const [id, value] of Object.entries(drafts))
      assert.equal(element(id).value,value,"changing language must preserve drafts");
    assert.equal(window.__testState.bootstrap.csrf_token,"synthetic-csrf");
    assert.equal(scenario.peak,1);
    assert.equal(scenario.completed.length,5,"all queued consumers and recovery request complete");
    if (failedLoader) {
      assert.equal(element("notice").classList.error,true,"dependent failure must remain visibly an error");
      assert.equal(element("notice").textContent,"Einstellung gespeichert. Status unbekannt.");
    } else {
      assert.equal(element("notice").classList.error,false);
      assert.equal(element("notice").textContent,"Einstellung gespeichert.");
    }
  }
  const languageBootstrap = {setup_required:false,authenticated:true,csrf_token:"language-session"};
  window.__testState.bootstrap = languageBootstrap;
  window.__testState.config = config;
  window.__testShow("private-view");
  element("language-select").value = "de";
  scenario = {bodies:{...bodies,"/api/language":{language:"de"},
    "/api/bootstrap":{setup_required:false,authenticated:false}},
    statuses:{"/api/wifi":503,"/api/catalog/images?offset=0":401},
    active:0,peak:0,completed:[]};
  const expiryStart = calls.length;
  await submit("language-form");
  assert.equal(element("private-view").hidden,true,
    "a Wi-Fi read failure must not mask a later expired session");
  assert.equal(element("login-view").hidden,false);
  assert.equal(window.__testState.config,null);
  assert.equal(document.documentElement.lang,"de","expiry does not undo the committed language");
  assert.match(element("notice").textContent,/Die Anmeldung ist abgelaufen/);
  assert.deepEqual(calls.slice(expiryStart).map(call => [call.options.method,call.url]), [
    ["PUT","/api/language"], ["GET","/api/wifi"], ["GET","/api/images?offset=0"],
    ["GET","/api/catalog/images?offset=0"], ["GET","/api/bootstrap"]
  ]);
  assert.equal(languageButton.disabled,false);

  scenario = null;
  let releaseOldLanguage;
  const oldLanguage = new Promise(resolve => { releaseOldLanguage = resolve; });
  window.__testState.bootstrap = languageBootstrap;
  window.__testState.config = config;
  window.__testState.language = "en";
  element("language-select").value = "de";
  replies.push({status:200,body:{language:"de"},hold:oldLanguage});
  const staleStart = calls.length;
  const staleLanguage = submit("language-form");
  await new Promise(resolve => setImmediate(resolve));
  window.__testState.bootstrap = newerBootstrap;
  element("notice").textContent = "Current session";
  releaseOldLanguage();
  await staleLanguage;
  assert.deepEqual(calls.slice(staleStart).map(call => call.url),["/api/language"],
    "an old save response must not start loaders for a replacement session");
  assert.equal(window.__testState.language,"en");
  assert.equal(element("notice").textContent,"Current session");
  assert.equal(languageButton.disabled,false);
  languageForm.querySelectorAll = oldLanguageButtons;
  scenario = null;
  console.log("Language save remains confirmed after Wi-Fi or image reload failure: OK");
  // A confirmed logout invalidates the private view even if its follow-up
  // bootstrap request fails. Execute the real logout click handler.
  window.__testState.bootstrap={csrf_token:"synthetic-csrf"};
  window.__testState.config=config;
  window.__testShow("private-view");
  element("wifi-profile-form").dataset.editId = "1";
  element("wifi-password").value = "discarded-fixture-password";
  window.__testState.wifiProfiles = [keptWifi];
  window.__testState.wifiRevision = "0".repeat(32);
  const beforeLogout=calls.length;
  replies.push({status:200,body:{authenticated:false}},{network:true});
  await click("logout");
  assert.deepEqual(calls.slice(beforeLogout).map(call=>call.url),["/api/logout","/api/bootstrap"]);
  assert.equal(window.__testState.bootstrap,null);
  assert.equal(window.__testState.config,null);
  assert.equal(element("private-view").hidden,true,"confirmed logout must hide private data before bootstrap retry-free failure");
  assert.equal(element("login-view").hidden,false);
  assert.equal(element("wifi-password").value,"");
  assert.equal(element("wifi-profile-form").dataset.editId,undefined);
  assert.equal(window.__testState.wifiProfiles.length,0);
  assert.equal(window.__testState.wifiRevision,null);
  assert.equal(replies.length,0);
  console.log("confirmed logout hides private view despite follow-up bootstrap failure: OK");
  await checkWifiValidEdit();
  await checkWifiStaleEdit();
  await checkWifiEditorPending();
  await checkWifiWriteRefresh();
  await checkWifiListConflictPreservesDraft();
  await checkWifiCompletionAfterSessionChange();
  await checkWifiReconnectCanBeRequestedAgain();
  await checkRuntimeSetupActions("save");
  await checkRuntimeSetupActions("exit");
  await checkImageUpload();
  await checkImageWriteRefresh();
  await checkImageWriteAfterSessionChange();
  await checkConcurrentImageRefresh();
  await checkCatalogRefreshDuringPagination();
  console.log("bounded real initial loaders, completion and rejection recovery: OK");
  console.log("async buttons, Advanced scroll restore and physical reset web flow: OK");
})().catch((error) => { console.error(error); process.exitCode = 1; });
