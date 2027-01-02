"use strict";

(() => {
  const $ = (id) => document.getElementById(id);
  const state = { bootstrap: null, config: null, preview: null, wifiProfiles: [],
    wifiLimit: null, wifiRevision: null, advancedScrollY: 0,
    catalogOffset: 0, language: "en" };
  let serverIdentityKey = null;
  const catalog = window.KATMED_I18N || { keys: [], values: {} };
  const translationIndex = new Map(catalog.keys.map((key, index) => [key, index]));
  const originalText = [];
  const originalAttrs = [];
  const originalTitle = document.title;

  function captureStaticCopy() {
    if (typeof document.createTreeWalker !== "function") return;
    const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
    for (let node = walker.nextNode(); node; node = walker.nextNode()) {
      const key = node.nodeValue.trim();
      if (translationIndex.has(key))
        originalText.push([node, key, node.nodeValue.match(/^\s*/)[0],
                           node.nodeValue.match(/\s*$/)[0]]);
    }
    for (const element of document.querySelectorAll("[placeholder],[title],[aria-label]"))
      for (const attr of ["placeholder", "title", "aria-label"]) {
        const key = element.getAttribute(attr);
        if (translationIndex.has(key))
          originalAttrs.push([element, attr, key]);
      }
  }

  function tr(source) {
    const index = translationIndex.get(source);
    return catalog.values[state.language]?.[index] ?? catalog.values.en?.[index] ?? source;
  }

  function trf(source, ...values) {
    return tr(source).replace(/\{(\d+)\}/g, (_all, index) => String(values[Number(index)] ?? ""));
  }

  function formatPreviewDate(value) {
    const match = /^(\d{2})\.(\d{2})\.(\d{4}) (\d{2}:\d{2})(?: (CEST|CET))?$/.exec(value);
    if (!match) return value;
    const [, day, month, year, time, zone] = match;
    const date = ["en", "zh-Hans", "ja", "tlh-Latn"].includes(state.language) ?
      `${year}-${month}-${day}` : ["fr", "es", "ar"].includes(state.language) ?
        `${day}/${month}/${year}` : `${day}.${month}.${year}`;
    return `${date} ${time}${zone ? ` ${zone}` : ""}`;
  }

  function applyLocale(language, previous = state.language) {
    if (!Object.hasOwn(catalog.values, language)) language = "en";
    const localeChanged = language !== state.language;
    state.language = language;
    document.documentElement.lang = language;
    document.documentElement.dir = language === "ar" ? "rtl" : "ltr";
    for (const [node, key, before, after] of originalText)
      node.nodeValue = before + tr(key) + after;
    for (const [element, attr, key] of originalAttrs)
      element.setAttribute(attr, tr(key));
    document.title = tr(originalTitle);
    const select = $("language-select");
    if (!select.value || select.value === previous) select.value = language;
    if (setup) renderSetupState();
    if (serverIdentityKey !== null)
      $("server-identity-state").textContent = tr(serverIdentityKey);
    if (localeChanged) resetPreview();
    document.body?.classList?.remove("i18n-loading");
  }

  async function loadLanguage() {
    const response = await api("/api/language");
    if (!response || typeof response.language !== "string") throw new Error("Invalid language response");
    applyLocale(response.language);
  }
  const views = ["setup-view", "login-view", "private-view"];
  const controls = {
    medication_hours: "medication-hours", image_hours: "image-hours",
    next_due_hhmm: "due-time", clock_style: "clock-style",
    orientation: "orientation", rotation: "rotation", brightness:"brightness",
    night_enabled:"night-enabled", night_start:"night-start", night_end:"night-end",
    system_datetime:"system-datetime"
  };
  const fields = Object.keys(controls);
  let advancedTouchStart = null;
  let resetPoll = 0;
  let resetPending = false, resetLeaving = false, resetCsrf = null;

  function notice(message, error = false) {
    const node = $("notice");
    node.textContent = message;
    node.classList.toggle("error", error);
    node.hidden = !message;
  }

  function show(view) {
    if (view !== "private-view") {
      $("setup-secret").value = "";
      $("runtime-password").value = "";
      resetWifiSession();
      acmeInput.value = "";
    }
    const dialog = $("factory-reset-dialog");
    if (view !== "private-view" && (resetPending || dialog.open)) {
      if (resetPending) resetLeaving = true;
      ++resetPoll;
      cancelResetOnLeave();
      if (dialog.open) dialog.close();
    }
    for (const id of views) $(id).hidden = id !== view;
  }

  function cancelResetOnLeave() {
    const csrf = resetCsrf || state.bootstrap?.csrf_token;
    if (!csrf) return;
    fetch("/api/factory-reset/cancel", {
      method: "POST", credentials: "same-origin", keepalive: true,
      headers: {"X-Katmed-CSRF": csrf}
    }).catch(() => {});
  }

  window.addEventListener("pagehide", () => {
    if (!resetPending && !$("factory-reset-dialog")?.open) return;
    resetLeaving = true;
    ++resetPoll;
    cancelResetOnLeave();
  });
  window.addEventListener("pageshow", () => {
    if (resetPending) return;
    resetLeaving = false;
    if ($("factory-reset-dialog").open) return refreshResetStatus(++resetPoll);
  });

  function renderDeviceName(name) {
    if (typeof name !== "string" || !name || !$("device-info")) return;
    $("device-info").textContent = trf("Gerät: {0}", name);
  }

  function setBusy(form, busy, selector = "button") {
    for (const control of form.querySelectorAll(selector)) control.disabled = busy;
  }

  const passwordDenied = error => error.status === 401 && error.code === "denied";

  function errorText(error) {
    if (error.name === "TypeError") return tr("Das Gerät ist derzeit nicht erreichbar.");
    if (error.status === 401) return tr("Die Anmeldung ist abgelaufen. Bitte erneut anmelden.");
    if (error.status === 403) return tr("Zugriff abgelehnt. Bitte Seite neu laden und erneut anmelden.");
    if (error.status === 409) return tr("Die Daten haben sich geändert. Aktuelle Werte wurden neu geladen.");
    if (error.status === 413) return tr("Die Eingabe ist zu groß.");
    if (error.status === 422 && error.code === "invalid_image")
      return tr("Unvollständiges oder ungültiges JPEG.");
    if (error.status === 400 && error.code === "upload_interrupted")
      return tr("Bildupload unterbrochen. Erneut versuchen.");
    if (error.status === 422) return tr("Ungültige Eingabe. Bitte Wert und Format prüfen.");
    if (error.status === 429) return tr("Zu viele Versuche. Bitte später erneut versuchen.");
    if (error.status === 503) return tr(error.code === "commit_unknown" ?
      "Status unbekannt." : "Speichern derzeit nicht verfügbar. Bitte später erneut versuchen.");
    if (error.status === 507) return tr("Der Bildspeicher ist voll oder derzeit nicht verfügbar.");
    return tr("Anfrage fehlgeschlagen. Bitte erneut versuchen.");
  }

  let apiTail = null;
  const retiredRequest = new Error();
  function api(path, method = "GET", body = null) {
    const bootstrap = state.bootstrap;
    const send = () => method !== "GET" && state.bootstrap !== bootstrap ?
      Promise.reject(retiredRequest) : apiRequest(path, method, body);
    const request = apiTail ? apiTail.then(send) : send();
    const finished = request.then(clear, clear);
    apiTail = finished;
    function clear() { if (apiTail === finished) apiTail = null; }
    return request;
  }

  async function apiRequest(path, method = "GET", body = null) {
    const headers = { Accept: "application/json" };
    const rawBody = typeof Blob !== "undefined" && body instanceof Blob;
    if (body !== null) headers["Content-Type"] = rawBody ? body.type : "application/json";
    if (method !== "GET" && state.bootstrap?.csrf_token)
      headers["X-Katmed-CSRF"] = state.bootstrap.csrf_token;
    const response = await fetch(path, {
      method, headers, credentials: "same-origin", cache: "no-store",
      redirect: "error", body: body === null ? undefined : rawBody ? body : JSON.stringify(body)
    });
    const contentType = response.headers.get("Content-Type") || "";
    const data = contentType.includes("application/json") ? await response.json() : null;
    if (!response.ok) {
      const error = new Error("HTTP request failed");
      error.status = response.status;
      error.code = data && typeof data.error === "string" ? data.error : "";
      throw error;
    }
    return data;
  }

  let previewGeneration = 0;
  function resetPreview() {
    ++previewGeneration;
    state.preview = null;
    $("save-due").disabled = true;
    $("due-preview").textContent = tr("Vor dem Speichern Vorschau prüfen.");
  }

  function validConfig(config) {
    if (!config || typeof config.revision !== "string" || !config.revision) return false;
    if (!fields.every(field => Object.hasOwn(config, field))) return false;
    if (typeof config.medication_hours !== "string" || typeof config.image_hours !== "string") return false;
    if (config.system_datetime !== null && (typeof config.system_datetime !== "string" ||
        !/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}$/.test(config.system_datetime))) return false;
    if (config.next_due_hhmm !== null && typeof config.next_due_hhmm !== "string") return false;
    if (!["none", "active", "paused_boot"].includes(config.next_due_state)) return false;
    if ((config.next_due_state === "none") !== (config.next_due_hhmm === null)) return false;
    if (config.next_due_regular_hhmm !== undefined &&
        typeof config.next_due_regular_hhmm !== "string") return false;
    if (!["none", "expired", "conflict"].includes(config.restore_status)) return false;
    if (!["digital_large", "digital_date", "analog"].includes(config.clock_style)) return false;
    if (![0, 90, 180, 270].includes(config.orientation)) return false;
    for (const key of ["orientation_auto_supported", "orientation_automatic"])
      if (key in config && typeof config[key] !== "boolean") return false;
    if (config.orientation_automatic && !config.orientation_auto_supported) return false;
    if(!/^(?:[1-9]|[1-9][0-9]|100)$/.test(config.brightness))return false;
    if(!["on","off"].includes(config.night_enabled))return false;
    for(const key of ["night_start","night_end"])
      if(!/^(?:[01][0-9]|2[0-3]):[0-5][0-9]$/.test(config[key]))return false;
    if(config.night_start===config.night_end)return false;
    const copy=config.night_copy;
    if(!copy || !["local_saved","active","finished","membership_known"].every(key=>typeof copy[key]==="boolean") ||
       !["expected","acknowledged","rejected"].every(key=>Number.isInteger(copy[key]) && copy[key]>=0 && copy[key]<=8) ||
       copy.acknowledged+copy.rejected>copy.expected)return false;
    return ["off", "name_order", "random"].includes(config.rotation);
  }

  function renderNightCopy(copy) {
    $("night-copy-status").textContent = !copy.local_saved ? tr("Noch keine globale Nachtkopie") :
      !copy.membership_known ? tr("Mesh-Ergebnis noch unbekannt") :
      trf(copy.finished ? "Mesh: {0}/{1} bestätigt, {2} abgelehnt, {3} ohne Bestätigung" :
          "Mesh: {0}/{1} bestätigt, {2} abgelehnt, {3} offen",
          copy.acknowledged,copy.expected,copy.rejected,copy.expected-copy.acknowledged-copy.rejected);
  }
  function configFieldValue(config, field) {
    if (field === "orientation" && config.orientation_automatic) return "auto";
    if (field === "next_due_hhmm" && config.next_due_regular_hhmm) return config.next_due_regular_hhmm;
    return String(config[field] ?? "");
  }

  function renderConfig(config) {
    if (!validConfig(config)) throw new Error("Invalid configuration response");
    state.config = config;
    const orientation = $(controls.orientation);
    let autoOption = orientation.querySelector('option[value="auto"]');
    if (config.orientation_auto_supported && !autoOption) {
      autoOption = document.createElement("option"); autoOption.value = "auto";
      autoOption.textContent = tr("Automatisch"); orientation.appendChild(autoOption);
    } else if (!config.orientation_auto_supported && autoOption) autoOption.remove();
    if (autoOption) autoOption.textContent = tr("Automatisch");
    for (const field of fields) $(controls[field]).value = configFieldValue(config, field);
    renderNightCopy(config.night_copy);
    $("due-current").textContent = config.next_due_state === "none" ?
      tr("Derzeit kein Termin verfügbar.") : config.next_due_state === "paused_boot" ?
      trf("Boot-Alarm aktiv; gespeicherter Termin {0} pausiert.", config.next_due_hhmm) :
      trf("Aktuell: {0}", config.next_due_hhmm);
    const restore = config.restore_status === "expired" ?
      tr("Gespeicherter HH:MM-Termin ist abgelaufen.") : config.restore_status === "conflict" ?
      tr("Gespeicherter HH:MM-Termin konnte nach Neustart nicht übernommen werden.") : "";
    $("due-restore").textContent = restore;
    $("due-restore").hidden = !restore;
    resetPreview();
  }

  function renderConfigPreservingDrafts(config, savedField, submittedInput) {
    const drafts = [];
    for (const field of fields) {
      const input = $(controls[field]);
      const value = input.value;
      const before = field === savedField ? submittedInput : configFieldValue(state.config, field);
      if (value !== before && !(field === "orientation" && value === "auto" && !config.orientation_auto_supported))
        drafts.push([input, value]);
    }
    renderConfig(config);
    for (const [input, value] of drafts) input.value = value;
  }

  let setup = null, setupPending = false;
  function setRuntimeSetupBusy(busy) {
    setupPending = busy;
    const unavailable = busy || !setup;
    setBusy($("runtime-setup-form"), unavailable, "button,input,select");
    $("runtime-setup-exit").disabled = unavailable;
    $("runtime-setup-refresh").disabled = busy;
    updateWifiActions();
  }

  function renderSetupState() {
    $("runtime-setup-state").textContent = setup.configured ?
      tr("Eingerichtet; Änderungen erfordern ausdrückliches Speichern.") :
      tr("Ersteinrichtung; Gruppe wählen oder Einrichtung offline verlassen. Ohne sichere Gruppe bleibt Mesh aus.");
  }

  async function loadRuntimeEinrichtung() {
    const bootstrap = state.bootstrap;
    const value = await api("/api/runtime-setup");
    if (state.bootstrap !== bootstrap) return;
    if (!value || typeof value.configured !== "boolean" || typeof value.setup_open !== "boolean" ||
        ![0,1,2].includes(value.mode) || typeof value.revision !== "string" || !value.revision ||
        typeof value.time_source !== "string" || value.time_source.length > 63) throw new Error("Invalid setup state");
    setup = value;
    $("network-mode").value = String(value.mode);
    $("runtime-time-source").value = value.time_source;
    $("group-action").value = value.configured ? "0" : "1";
    renderSetupState();
    $("runtime-setup-active").hidden = !value.setup_open;
    $("runtime-setup-exit").hidden = !value.setup_open;
    $("runtime-setup-refresh").hidden = true;
    setRuntimeSetupBusy(setupPending);
  }

  async function handleRuntimeSetupFailure(error, message) {
    if (error.status === 422) {
      notice(errorText(error), true);
      return;
    }
    setup = null;
    $("runtime-setup-refresh").hidden = false;
    if (error.status === 401) await handleFailure(error);
    else notice(tr(message), true);
  }

  $("runtime-setup-refresh").addEventListener("click", async () => {
    const bootstrap = state.bootstrap;
    if (setupPending || !bootstrap) return;
    setRuntimeSetupBusy(true);
    try {
      await loadRuntimeEinrichtung();
      if (state.bootstrap === bootstrap && setup) notice(tr("Aktuelle Werte geladen."));
    } catch (error) {
      if (state.bootstrap === bootstrap) await handleFailure(error);
    } finally { setRuntimeSetupBusy(false); }
  });

  async function loadConfig({preserveDrafts = false} = {}) {
    const bootstrap = state.bootstrap;
    const config = await api("/api/config");
    if (state.bootstrap !== bootstrap) return false;
    if (preserveDrafts && state.config) renderConfigPreservingDrafts(config);
    else renderConfig(config);
    return true;
  }
  let acmeIdentifier = null;
  const acmeInput = $("acme-identifier");
  async function loadAcmeIdentifier(draft = acmeInput.value) {
    const bootstrap = state.bootstrap;
    const value = await api("/api/acme-identifier");
    if (state.bootstrap !== bootstrap) return;
    if (!value || typeof value.identifier !== "string" || value.identifier.length > 253)
      throw new Error("Invalid identifier response");
    acmeIdentifier = value.identifier;
    if (acmeInput.value === draft) acmeInput.value = acmeIdentifier;
  }
  $("acme-identifier-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    const bootstrap = state.bootstrap;
    const current = () => state.bootstrap === bootstrap;
    const draft = acmeInput.value;
    setBusy(form, true);
    try {
      if (acmeIdentifier === null) {
        await loadAcmeIdentifier();
        if (current()) notice(tr("Aktuelle Werte geladen."));
        return;
      }
      const value = await api("/api/acme-identifier", "PUT", {
        identifier: draft.trim(), previous: acmeIdentifier
      });
      if (!current()) return;
      if (!value || typeof value.identifier !== "string") throw new Error("Invalid identifier response");
      acmeIdentifier = value.identifier;
      if (acmeInput.value === draft) acmeInput.value = acmeIdentifier;
      notice(tr("Einstellung gespeichert."));
    } catch (error) {
      if (!current()) return;
      if (error.status === 409) {
        acmeIdentifier = null;
        try { await loadAcmeIdentifier(draft); }
        catch (reloadError) { if (current()) await handleFailure(reloadError); return; }
      }
      if (current()) await handleFailure(error);
    }
    finally { if (current()) setBusy(form, false); }
  });

  function renderCertificate(certificate) {
    const enrolled = certificate && certificate.enrolled === true;
    $("cert-state").textContent = enrolled ?
      (certificate.subject ? trf("Freigegeben: {0}", certificate.subject) : tr("Freigegeben.")) :
      tr("Kein Clientzertifikat freigegeben.");
    $("cert-remove-form").hidden = !enrolled;
    $("cert-form").hidden = enrolled;
  }

  async function loadCertificate() {
    const bootstrap = state.bootstrap;
    const certificate = await api("/api/client-cert");
    if (state.bootstrap === bootstrap) renderCertificate(certificate);
  }

  async function loadServerIdentity() {
    const bootstrap = state.bootstrap;
    const result = await api("/api/server-identity");
    if (state.bootstrap !== bootstrap) return;
    const labels = {
      legacy: "Bisherige Serveridentität aktiv.",
      pending: "Übernahme ausstehend; die Verbindung kann kurz unterbrochen werden.",
      active: "Serveridentität aktiviert und gespeichert.",
      failed: "Übernahme fehlgeschlagen; die vorherige Identität wird wiederhergestellt.",
      uncertain: "Der Wechselzustand ist unklar. Der Dienst benötigt eine Wiederherstellung."
    };
    const key = Object.hasOwn(labels, result?.state) ? labels[result.state] : "Status unbekannt.";
    serverIdentityKey = key;
    $("server-identity-state").textContent = tr(serverIdentityKey);
  }

  let wifiWriting = false;
  async function loadWifi() {
    const bootstrap = state.bootstrap;
    const wifi = await api("/api/wifi");
    if (state.bootstrap !== bootstrap) return;
    if (!wifi || typeof wifi.configured !== "boolean" ||
        typeof wifi.recovery_available !== "boolean" ||
        typeof wifi.revision !== "string" || !/^[a-f0-9]{32}$/.test(wifi.revision) ||
        !Number.isSafeInteger(wifi.profile_limit) || wifi.profile_limit < 0 ||
        !Array.isArray(wifi.profiles) || wifi.profiles.length > wifi.profile_limit ||
        wifi.profiles.some((p) => !p || !Number.isSafeInteger(p.id) ||
          typeof p.ssid !== "string" || !p.ssid || !Number.isSafeInteger(p.priority) ||
          p.priority < 1 || typeof p.secured !== "boolean"))
      throw new Error("Invalid WLAN status response");
    state.wifiProfiles = wifi.profiles.map((p) => ({...p}));
    state.wifiLimit = wifi.profile_limit;
    state.wifiRevision = wifi.revision;
    $("wifi-state").textContent = tr("Wiederherstellungsweg ") +
      (wifi.recovery_available ? tr("verfügbar.") : tr("nicht verfügbar."));
    $("wifi-limit").textContent = trf("{0} von {1} WLAN-Profilen belegt. Priorität 1 ist die höchste.",
                                      wifi.profiles.length, wifi.profile_limit);
    $("wifi-reload").hidden = true;
    renderWifiProfiles();
  }

  function renderWifiProfiles() {
    const list = $("wifi-profile-list");
    list.replaceChildren();
    const ordered = state.wifiProfiles.map((profile, index) => ({profile, index}))
      .sort((a, b) => a.profile.priority - b.profile.priority || a.index - b.index);
    for (const {profile, index} of ordered) {
      const item = document.createElement("li");
      const summary = document.createElement("span");
      summary.textContent = trf("Priorität {0} · {1} · {2}", profile.priority,
                                profile.ssid, profile.secured ? tr("Schlüssel gespeichert") : tr("offenes WLAN"));
      const actions = document.createElement("span");
      actions.className = "actions";
      const edit = document.createElement("button");
      edit.type = "button";
      edit.className = "secondary";
      edit.textContent = tr("Bearbeiten");
      edit.dataset.profileEdit = String(index);
      const remove = document.createElement("button");
      remove.type = "button";
      remove.className = "danger";
      remove.textContent = tr("Entfernen");
      remove.dataset.profileDelete = String(profile.id);
      actions.append(edit, remove);
      item.append(summary, actions);
      list.append(item);
    }
    updateWifiActions();
  }

  function updateWifiActions() {
    const form = $("wifi-profile-form");
    const save = $("wifi-profile-save");
    setBusy(form, wifiWriting, "input");
    $("wifi-password").disabled = wifiWriting || $("wifi-open").checked;
    $("wifi-reconnect").disabled = wifiWriting || !state.wifiProfiles.length || setupPending ||
      !setup?.configured || setup.mode !== 0;
    save.textContent = form.dataset.editId ? tr("Profiländerung speichern") : tr("Profil zur Liste hinzufügen");
    save.disabled = wifiWriting || state.wifiLimit === null ||
      (state.wifiProfiles.length >= state.wifiLimit && !form.dataset.editId);
  }

  function clearWifiStatus() {
    state.wifiLimit = null;
    state.wifiRevision = null;
    state.wifiProfiles = [];
    $("wifi-state").textContent = tr("Status unbekannt.");
    $("wifi-limit").textContent = "";
    renderWifiProfiles();
  }

  function resetWifiSession() {
    resetWifiEditor($("wifi-profile-form"));
    $("wifi-password").value = "";
    clearWifiStatus();
    $("wifi-reload").hidden = true;
  }

  async function refreshWifiAfterWrite(bootstrap) {
    try {
      await loadWifi();
      return true;
    } catch (error) {
      if (state.bootstrap !== bootstrap) return;
      clearWifiStatus();
      $("wifi-reload").hidden = false;
      if (error.status === 401) throw error;
    }
    return false;
  }

  async function writeWifi(path, method, body, message, saved) {
    const bootstrap = state.bootstrap;
    wifiWriting = true;
    updateWifiActions();
    try {
      await api(path, method, body);
      if (state.bootstrap !== bootstrap) return;
      if (saved) {
        saved();
        await refreshWifiAfterWrite(bootstrap);
      }
      if (state.bootstrap === bootstrap) notice(tr(message));
    } catch (error) {
      if (state.bootstrap !== bootstrap) return;
      if (method === "PUT" && error.status === 409) {
        try {
          if (!await refreshWifiAfterWrite(bootstrap)) return;
        } catch (readbackError) {
          if (state.bootstrap === bootstrap) await handleFailure(readbackError);
          return;
        }
      }
      if (state.bootstrap === bootstrap) await handleFailure(error);
    } finally { wifiWriting = false; updateWifiActions(); }
  }

  $("wifi-reload").addEventListener("click", async (event) => {
    const button = event.currentTarget;
    const bootstrap = state.bootstrap;
    button.disabled = true;
    try { await loadWifi(); }
    catch (error) { if (state.bootstrap === bootstrap) await handleFailure(error); }
    finally { button.disabled = false; }
  });

  function openAdvanced() {
    void loadLanguage().catch(() => {});
    state.advancedScrollY = window.scrollY;
    $("main-settings").hidden = true;
    $("advanced-view").hidden = false;
    window.scrollTo(0, 0);
    history.pushState({katmedAdvanced: true}, "", "#advanced");
    $("advanced-view").focus({preventScroll: true});
  }

  function closeAdvanced(restore = true) {
    $("advanced-view").hidden = true;
    $("main-settings").hidden = false;
    if (location.hash === "#advanced") history.replaceState({}, "", location.pathname + location.search);
    if (restore) window.scrollTo(0, state.advancedScrollY);
  }

  function validateImagePage(page) {
    if (!page || !Array.isArray(page.images) ||
        !Number.isSafeInteger(page.used_bytes) || !Number.isSafeInteger(page.free_bytes) ||
        !Number.isSafeInteger(page.image_count) || !Number.isSafeInteger(page.generation) ||
        typeof page.next_offset !== "boolean" ||
        page.images.some((image) => !image || !Number.isSafeInteger(image.id) ||
          !Number.isSafeInteger(image.bytes) || !Number.isSafeInteger(image.width) ||
          !Number.isSafeInteger(image.height)))
      throw new Error("Invalid image list response");
  }

  function renderImages(page, images) {
    const list = $("image-list");
    list.replaceChildren();
    $("media-usage").textContent =
      page.image_count + tr(" Bilder · ") + page.used_bytes + tr(" von ") +
      (page.used_bytes + page.free_bytes) + tr(" Byte belegt");
    for (const image of images) {
      const item = document.createElement("li");
      const details = document.createElement("div");
      const preview = document.createElement("img");
      preview.className = "image-preview";
      preview.loading = "lazy";
      preview.alt = tr("Gespeichertes Bild");
      preview.referrerPolicy = "no-referrer";
      preview.src = "/api/images?id=" + encodeURIComponent(image.id);
      const description = document.createElement("span");
      description.className = "help";
      description.textContent = ((image.id >>> 31) ? tr("Mitgeliefertes Bild · ") : tr("Eigenes Bild · ")) +
        tr("JPEG ") + image.width + " × " + image.height +
        " · " + image.bytes + tr(" Byte");
      details.append(preview, description);
      const remove = document.createElement("button");
      remove.type = "button";
      remove.className = "danger";
      remove.textContent = tr("Entfernen");
      remove.dataset.imageId = String(image.id);
      remove.disabled = (image.id >>> 31) !== 0;
      item.append(details, remove);
      list.append(item);
    }
  }

  let imageListLoad = 0;
  async function loadImages() {
    const load = ++imageListLoad;
    const bootstrap = state.bootstrap;
    const isCurrent = () => load === imageListLoad && state.bootstrap === bootstrap;
    const images = new Map();
    let count;
    let generation;
    let page;
    try {
      do {
        page = await api(`/api/images?offset=${images.size}`);
        if (!isCurrent()) return;
        validateImagePage(page);
        count ??= page.image_count;
        generation ??= page.generation;
        const next = images.size + page.images.length;
        for (const image of page.images) images.set(image.id, image);
        if (images.size !== next || page.image_count !== count || page.generation !== generation || next > count ||
            page.next_offset !== (next < count) ||
            (page.next_offset && !page.images.length))
          throw new Error("Invalid image list pagination");
      } while (page.next_offset);
      renderImages(page, images.values());
    } catch (error) {
      if (isCurrent()) throw error;
    }
  }

  async function refreshImagesAfterWrite() {
    try {
      await loadImages();
    } catch (error) {
      $("media-usage").textContent = tr("Status unbekannt.");
      if (error.status === 401) throw error;
    }
  }

  function renderCatalog(page, append = false) {
    if (!page || !Array.isArray(page.images) || !Number.isSafeInteger(page.catalog_count) ||
        !Number.isSafeInteger(page.offset) ||
        page.images.some((image) => !image || !Number.isSafeInteger(image.id) ||
          !Array.isArray(image.variants) || image.variants.length < 1 ||
          image.variants.some((variant) => !variant || !Number.isSafeInteger(variant.profile) ||
            !Number.isSafeInteger(variant.bytes) || !Number.isSafeInteger(variant.width) ||
            !Number.isSafeInteger(variant.height))))
      throw new Error("Invalid catalog response");
    const list = $("catalog-image-list");
    if (!append) list.replaceChildren();
    for (const image of page.images) {
      const item = document.createElement("li");
      const details = document.createElement("span");
      details.className = "help";
      details.textContent = tr("GitHub-Katalogbild ") + (image.id + 1);
      const variants = document.createElement("span");
      variants.className = "actions";
      for (const variant of image.variants) {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "secondary";
        button.textContent = tr("Bild prüfen · ") + variant.width + " × " +
          variant.height;
        button.dataset.catalogId = String(image.id);
        button.dataset.catalogProfile = String(variant.profile);
        variants.append(button);
      }
      item.append(details, variants);
      list.append(item);
    }
    state.catalogOffset = page.offset + page.images.length;
    $("catalog-more").hidden = state.catalogOffset >= page.catalog_count;
  }

  let catalogLoad = 0;
  async function loadCatalog(append = false) {
    const button = $("catalog-more");
    if (append && button.disabled) return;
    const load = ++catalogLoad;
    const bootstrap = state.bootstrap;
    const isCurrent = () => load === catalogLoad && bootstrap === state.bootstrap;
    button.disabled = true;
    try {
      const offset = append ? state.catalogOffset : 0;
      const page = await api(`/api/catalog/images?offset=${offset}`);
      if (isCurrent()) renderCatalog(page, append);
    } catch (error) {
      if (isCurrent()) throw error;
    } finally {
      if (load === catalogLoad) button.disabled = false;
    }
  }

  async function applyBootstrap(bootstrap) {
    if (!bootstrap || typeof bootstrap.setup_required !== "boolean" ||
        typeof bootstrap.authenticated !== "boolean")
      throw new Error("Invalid bootstrap response");
    state.bootstrap = bootstrap;
    state.config = null;
    acmeIdentifier = null;
    setBusy($("acme-identifier-form"), false);
    setup = null;
    $("runtime-setup-refresh").hidden = !bootstrap.authenticated;
    setRuntimeSetupBusy(setupPending);
    resetPreview();
    renderDeviceName(bootstrap.device_name);
    if (bootstrap.setup_required) {
      show("setup-view");
      return;
    }
    if (!bootstrap.authenticated) {
      show("login-view");
      return;
    }
    resetWifiSession();
    show("private-view");
    $("save-status").textContent = tr("Aktuelle Werte werden geladen.");
    const [config, ...details] = await Promise.allSettled([
      loadConfig(), loadAcmeIdentifier(), loadRuntimeEinrichtung(), loadCertificate(),
      loadServerIdentity(), loadWifi().catch(error => {
        if (state.bootstrap === bootstrap) $("wifi-reload").hidden = false;
        throw error;
      }), loadImages().catch(error => {
        if (state.bootstrap === bootstrap) $("media-usage").textContent = tr("Status unbekannt.");
        throw error;
      }), loadCatalog()
    ]);
    if (state.bootstrap !== bootstrap) return;
    if ([config, ...details].some(result => result.status === "rejected" && result.reason.status === 401)) {
      state.bootstrap = null;
      state.config = null;
      show("login-view");
      notice(tr("Die Anmeldung ist abgelaufen. Bitte erneut anmelden."), true);
      return;
    }
    if (config.status === "rejected") {
      $("save-status").textContent = tr("Status unbekannt.");
      throw config.reason;
    }
    $("save-status").textContent = tr("Aktuelle Werte geladen.");
    if (details.some(result => result.status === "rejected")) notice(tr("Status unbekannt."), true);
  }

  async function refreshBootstrap() {
    await applyBootstrap(await api("/api/bootstrap"));
  }

  async function handleFailure(error, refresh = false) {
    if (error === retiredRequest) return;
    if (refresh && error.status === 409) {
      const bootstrap = state.bootstrap;
      try {
        if (!await loadConfig({preserveDrafts: true})) return;
      } catch (readbackError) {
        if (state.bootstrap !== bootstrap) return;
        if (readbackError.status !== 401) {
          notice(tr("Status unbekannt."), true);
          return;
        }
        error = readbackError;
      }
    }
    if (error.status === 401) {
      state.bootstrap = null;
      state.config = null;
      resetCsrf = null;
      show("login-view");
      try { await refreshBootstrap(); } catch (_) { /* Keep locked view. */ }
    }
    notice(errorText(error), true);
  }

  async function handleCertificateFailure(error) {
    if (passwordDenied(error)) notice(tr("Passwort zur Zertifikatsfreigabe ist falsch."), true);
    else await handleFailure(error);
  }

  async function handleLoginFailure(error) {
    if (error.status === 401) {
      notice(tr("Anmeldung fehlgeschlagen. Passwort oder Clientzertifikat prüfen."), true);
      return;
    }
    await handleFailure(error);
  }

  $("copy-night").addEventListener("click", async (event) => {
    const button=event.currentTarget;if(!state.config || button.disabled)return;
    const bootstrap=state.bootstrap;
    const revision=state.config.revision;
    button.disabled=true;
    try {
      let config=await api("/api/config","PUT",{field:"copy_night",value:"copy",revision});
      if(!state.config || state.bootstrap!==bootstrap)return;
      if(!validConfig(config))throw new Error("Invalid configuration response");
      // Copy uses only saved values.
      if(state.config.revision===revision){
        state.config={...state.config,revision:config.revision,night_copy:config.night_copy};
        if(config.revision!==revision)resetPreview();
        renderNightCopy(config.night_copy);
      }
      notice(tr("Lokal gespeichert; Mesh-Bestätigungen prüfen"));
      // Polling preserves drafts and the save revision.
      for(let count=0;config.night_copy.active && count<12;++count){
        await new Promise(resolve=>setTimeout(resolve,1000));
        if(!state.config || state.bootstrap!==bootstrap)return;
        config=await api("/api/config");if(!validConfig(config))throw new Error("Invalid configuration response");
        if(!state.config || state.bootstrap!==bootstrap)return;
        state.config.night_copy=config.night_copy;
        renderNightCopy(config.night_copy);
      }
    }catch(error){if(state.bootstrap===bootstrap)await handleFailure(error,true);}
    finally{button.disabled=false;}
  });

  function confirmedSave(committed, readback, field, requestedValue) {
    if (!validConfig(committed) || !validConfig(readback) ||
        committed.revision !== readback.revision) return false;
    if (field === "orientation")
      return committed.orientation_automatic === readback.orientation_automatic &&
        (readback.orientation_automatic || committed.orientation === readback.orientation);
    if (field === "system_datetime")
      return committed.accepted_system_datetime === requestedValue &&
        readback.system_datetime !== null;
    return committed[field] === readback[field];
  }

  async function saveField(form) {
    if (!state.config) return;
    const field = form.dataset.field;
    if (!fields.includes(field)) return;
    const input = form.elements.namedItem("value");
    if (!input || !form.reportValidity()) return;
    const bootstrap = state.bootstrap;
    const submittedInput = input.value;
    const value = field === "orientation" ? (submittedInput === "auto" ? "auto" : Number(submittedInput)) : submittedInput.trim();
    const request = { field, value, revision: state.config.revision };
    if (field === "next_due_hhmm") {
      if (!state.preview || state.preview.time !== value ||
          state.preview.revision !== state.config.revision) {
        notice(tr("Bitte die Fälligkeit erneut prüfen."), true);
        return;
      }
      request.preview_token = state.preview.token;
    }
    setBusy(form, true);
    $("save-status").textContent = tr("Speichern läuft …");
    notice("");
    try {
      const committed = await api("/api/config", "PUT", request);
      const readback = await api("/api/config");
      if (!state.config || state.bootstrap !== bootstrap) return;
      if (!confirmedSave(committed, readback, field, value))
        throw new Error("Readback differs from committed configuration");
      renderConfigPreservingDrafts(readback, field, submittedInput);
      $("save-status").textContent = tr("Gespeichert und bestätigt.");
      notice(tr("Einstellung gespeichert."));
    } catch (error) {
      if (!state.config || state.bootstrap !== bootstrap) return;
      $("save-status").textContent = tr("Speichern nicht bestätigt.");
      await handleFailure(error, true);
    } finally {
      setBusy(form, false);
      if (field === "next_due_hhmm" && !state.preview) $("save-due").disabled = true;
    }
  }

  async function previewDue() {
    const form = $("due-form");
    if (!state.config || !form.reportValidity()) return;
    const time = $("due-time").value.trim();
    const revision = state.config.revision;
    const bootstrap = state.bootstrap;
    resetPreview();
    const generation = previewGeneration;
    const isCurrent = () => generation === previewGeneration && state.bootstrap === bootstrap &&
      state.config?.revision === revision && $("due-time").value.trim() === time;
    setBusy(form, true);
    notice("");
    try {
      const preview = await api("/api/config/preview-time", "POST", { time, revision });
      if (!isCurrent()) return;
      if (!preview || preview.time !== time || typeof preview.preview_token !== "string" ||
          typeof preview.regular_local !== "string" ||
          typeof preview.effective_local !== "string")
        throw new Error("Invalid preview response");
      state.preview = { time, revision, token: preview.preview_token };
      let description = trf("Termin: {0}. Wirksam: {1}.",
                            formatPreviewDate(preview.regular_local),
                            formatPreviewDate(preview.effective_local));
      if (preview.skipped_nonexistent_time) description += tr(" Diese Uhrzeit entfällt durch die Zeitumstellung.");
      if (preview.night_advanced) description += tr(" Nachtvorziehung aktiv.");
      $("due-preview").textContent = description;
    } catch (error) {
      if (isCurrent() || (error.status === 401 && state.bootstrap === bootstrap))
        await handleFailure(error, true);
    } finally {
      setBusy(form, false);
      $("save-due").disabled = !state.preview;
    }
  }

  $("setup-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    const password = $("setup-password").value;
    if (password !== $("setup-confirm").value) {
      notice(tr("Die Passwörter stimmen nicht überein."), true);
      return;
    }
    setBusy(form, true);
    try {
      await api("/api/setup", "POST", {
        password, setup_nonce: state.bootstrap?.setup_nonce,
        setup_code: $("setup-code").value
      });
      form.reset();
      notice(tr("Passwort eingerichtet. Bitte anmelden."));
      await refreshBootstrap();
    } catch (error) {
      if (passwordDenied(error))
        notice(tr("Einmalcode ungültig oder abgelaufen. Bitte Code am Display prüfen."), true);
      else await handleFailure(error);
    } finally { setBusy(form, false); }
  });

  $("login-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    setBusy(form, true);
    try {
      const result = await api("/api/login", "POST", {
        method: "password", password: $("login-password").value
      });
      form.reset();
      notice("");
      await applyBootstrap(result);
    } catch (error) { await handleLoginFailure(error); }
    finally { setBusy(form, false); }
  });

  $("cert-login").addEventListener("click", async (event) => {
    const button = event.currentTarget;
    button.disabled = true;
    try {
      notice("");
      await applyBootstrap(await api("/api/login", "POST", { method: "certificate" }));
    } catch (error) { await handleLoginFailure(error); }
    finally { button.disabled = false; }
  });

  $("logout").addEventListener("click", async (event) => {
    const button = event.currentTarget;
    button.disabled = true;
    try {
      await api("/api/logout", "POST", {});
      state.bootstrap = null;
      state.config = null;
      // Hide private data even if the next bootstrap request fails.
      show("login-view");
      for (const id of ["cert-form", "cert-remove-form", "server-anchor-form", "server-identity-form"])
        $(id).reset();
      await refreshBootstrap();
      notice(tr("Abgemeldet."));
    } catch (error) { await handleFailure(error); }
    finally { button.disabled = false; }
  });

  for (const form of document.querySelectorAll("form[data-field]")) {
    form.addEventListener("submit", (event) => { event.preventDefault(); void saveField(form); });
  }
  $("due-time").addEventListener("input", resetPreview);
  $("preview-due").addEventListener("click", () => { void previewDue(); });

  $("cert-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    const file = $("cert-file").files[0];
    const pemLimit = 2000;
    if (!file || file.size > pemLimit) {
      notice(trf("Bitte ein öffentliches PEM-Zertifikat bis {0} Byte auswählen.", pemLimit), true);
      return;
    }
    setBusy(form, true);
    try {
      const certificate_pem = await file.text();
      if (!certificate_pem.includes("-----BEGIN CERTIFICATE-----") ||
          certificate_pem.includes("PRIVATE KEY")) {
        notice(tr("Die Datei muss ein öffentliches Clientzertifikat enthalten."), true);
        return;
      }
      await api("/api/client-cert", "POST", {
        certificate_pem, password: $("cert-password").value
      });
      form.reset();
      await loadCertificate();
      notice(tr("Clientzertifikat freigegeben."));
    } catch (error) {
      await handleCertificateFailure(error);
    }
    finally { setBusy(form, false); }
  });

  $("server-identity-refresh").addEventListener("click", async () => {
    try { await loadServerIdentity(); } catch (error) { await handleFailure(error); }
  });
  $("server-anchor-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget, file = $("server-anchor-file").files[0];
    if (!file || file.size > 2000) { notice(tr("CA-Zertifikat ist zu groß."), true); return; }
    setBusy(form, true);
    try {
      await api("/api/server-anchor", "POST", {
        anchor_pem: await file.text(), password: $("server-anchor-password").value
      });
      form.reset();
      notice(tr("Vertrauensanker gespeichert."));
    } catch (error) {
      await handleCertificateFailure(error);
    }
    finally { setBusy(form, false); }
  });
  $("server-identity-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget, file = $("server-chain-file").files[0];
    const key = $("server-key").value.trim();
    if (!file || file.size > 6143 || !/^[0-9a-fA-F]{64}$/.test(key)) {
      notice(tr("Zertifikatskette oder Schlüssel hat ein ungültiges Format."), true); return;
    }
    setBusy(form, true);
    try {
      await api("/api/server-identity", "POST", {
        chain_pem: await file.text(), key_hex: key, password: $("server-password").value
      });
      form.reset();
      serverIdentityKey = "Übernahme ausstehend; nach der Unterbrechung erneut anmelden und den Status aktualisieren.";
      $("server-identity-state").textContent = tr(serverIdentityKey);
    } catch (error) {
      if (passwordDenied(error))
        notice(tr("Passwort zur Zertifikatsfreigabe ist falsch."), true);
      else if (error.code === "time_unavailable") notice(tr("Für die Zertifikatsprüfung ist eine synchronisierte Uhr erforderlich."), true);
      else if (error.code === "anchor_unavailable") notice(tr("Ein separat gespeicherter Vertrauensanker fehlt."), true);
      else if (error.code === "invalid_identity") notice(tr("Zertifikatskette, DNS-Name, Schlüssel oder Gültigkeit konnte nicht bestätigt werden."), true);
      else await handleFailure(error);
    }
    finally { $("server-key").value = ""; $("server-password").value = ""; setBusy(form, false); }
  });

  $("cert-remove-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    setBusy(form, true);
    try {
      await api("/api/client-cert", "DELETE", { password: $("cert-remove-password").value });
      form.reset();
      await loadCertificate();
      notice(tr("Clientzertifikat-Freigabe entfernt."));
    } catch (error) {
      if (passwordDenied(error))
        notice(tr("Passwort zum Entfernen der Zertifikatsfreigabe ist falsch."), true);
      else await handleFailure(error);
    }
    finally { setBusy(form, false); }
  });

  $("open-advanced").addEventListener("click", openAdvanced);
  $("language-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    const bootstrap = state.bootstrap;
    const language = $("language-select").value;
    setBusy(form, true);
    let saved = false;
    try {
      const response = await api("/api/language", "PUT", {language});
      if (state.bootstrap !== bootstrap) return;
      if (typeof response?.language !== "string") throw new Error("Invalid language response");
      saved = true;
      applyLocale(response.language, language);
      if (state.config) renderConfigPreservingDrafts(state.config);
      const results = await Promise.allSettled([loadWifi(), loadImages(), loadCatalog()]);
      if (state.bootstrap !== bootstrap) return;
      const failures = results.filter(result => result.status === "rejected");
      const expired = failures.find(result => result.reason.status === 401);
      if (expired) throw expired.reason;
      if (failures.length) throw failures[0].reason;
      notice(tr("Einstellung gespeichert."));
    } catch (error) {
      if (state.bootstrap !== bootstrap || error === retiredRequest) return;
      if (!saved) applyLocale(state.language, language);
      if (!saved || error.status === 401) await handleFailure(error);
      else notice(`${tr("Einstellung gespeichert.")} ${tr("Status unbekannt.")}`, true);
    } finally { setBusy(form, false); }
  });
  $("advanced-back").addEventListener("click", () => closeAdvanced());
  window.addEventListener("popstate", (event) => {
    if (!event.state?.katmedAdvanced && !$("advanced-view").hidden) closeAdvanced();
  });
  window.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && !$("advanced-view").hidden) closeAdvanced();
  });
  $("advanced-view").addEventListener("touchstart", (event) => {
    if (event.touches.length !== 1) { advancedTouchStart = null; return; }
    advancedTouchStart = {x: event.touches[0].clientX, y: event.touches[0].clientY};
  }, {passive: true});
  $("advanced-view").addEventListener("touchend", (event) => {
    if (!advancedTouchStart || event.changedTouches.length !== 1) return;
    const dx = event.changedTouches[0].clientX - advancedTouchStart.x;
    const dy = event.changedTouches[0].clientY - advancedTouchStart.y;
    advancedTouchStart = null;
    if (dx > 64 && Math.abs(dx) > Math.abs(dy) * 1.4) closeAdvanced();
  }, {passive: true});

  $("runtime-setup-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    if (!setup || setupPending) return;
    const mode = Number($("network-mode").value);
    const group_action = Number($("group-action").value);
    if (![0,1,2].includes(mode) || ![0,1,2].includes(group_action)) return;
    const body = {mode, group_action, revision: setup.revision,
      group: $("setup-group").value, secret: $("setup-secret").value,
      ssid: mode === 0 ? $("runtime-ssid").value : "",
      password: mode === 0 ? $("runtime-password").value : "",
      time_source: mode === 0 ? $("runtime-time-source").value : "",
      local_datetime: $("runtime-datetime").value};
    if (mode !== 0 && !/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}$/.test(body.local_datetime)) {
      notice(tr("Vollständiges Berliner Datum und Uhrzeit eingeben; mehrdeutige oder fehlende Sommerzeitminuten sind ungültig.")); return;
    }
    const bootstrap = state.bootstrap;
    setRuntimeSetupBusy(true);
    try {
      const result = await api("/api/runtime-setup", "PUT", body);
      if (state.bootstrap !== bootstrap) return;
      if (result?.saved !== true || result.connection_will_close !== true)
        throw new Error("Invalid setup save confirmation");
      setup = null;
      $("runtime-setup-state").textContent = tr("Gespeichert. Das Gerät startet neu; die Einrichtungsverbindung endet.");
    } catch (error) {
      if (state.bootstrap === bootstrap) await handleRuntimeSetupFailure(error,
        "Einrichtung nicht bestätigt. Vor erneutem Speichern aktuellen Zustand laden; kein Rücksetzen annehmen.");
    } finally {
      if (state.bootstrap === bootstrap) {
        $("setup-secret").value = "";
        $("runtime-password").value = "";
      }
      body.secret = ""; body.password = "";
      setRuntimeSetupBusy(false);
    }
  });

  $("runtime-setup-exit").addEventListener("click", async () => {
    if (!setup || setupPending) return;
    const bootstrap = state.bootstrap;
    setRuntimeSetupBusy(true);
    try {
      const result = await api("/api/runtime-setup/exit", "POST", {revision: setup.revision});
      if (state.bootstrap !== bootstrap) return;
      if (result?.connection_will_close !== true) throw new Error("Invalid setup exit confirmation");
      $("runtime-setup-state").textContent = setup.configured ?
        tr("Einrichtung verlassen. Das Gerät startet mit den gespeicherten Profilen neu.") :
        tr("Einrichtung verlassen. Das Gerät startet offline; Mesh benötigt eine sichere Gruppe. Fehlende Uhrzeit lokal einstellen.");
      setup = null;
    } catch (error) {
      if (state.bootstrap === bootstrap) await handleRuntimeSetupFailure(error, "Status unbekannt.");
    } finally { setRuntimeSetupBusy(false); }
  });

  $("wifi-open").addEventListener("change", () => {
    if ($("wifi-open").checked) $("wifi-password").value = "";
    updateWifiActions();
  });

  function resetWifiEditor(form) {
    form.reset();
    delete form.dataset.editId;
    $("wifi-priority").value = "1";
  }

  $("wifi-profile-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    if (wifiWriting || state.wifiLimit === null) return;
    const form = event.currentTarget;
    const editId = form.dataset.editId ? Number(form.dataset.editId) : null;
    const previous = editId === null ? null : state.wifiProfiles.find((p) => p.id === editId);
    if (editId !== null && !previous) {
      resetWifiEditor(form);
      renderWifiProfiles();
      notice(errorText({ status: 409 }), true);
      return;
    }
    const ssid = $("wifi-ssid").value;
    const password = $("wifi-password").value;
    const isOpen = $("wifi-open").checked;
    const encoder = new TextEncoder();
    const ssidBytes = encoder.encode(ssid);
    const passwordBytes = encoder.encode(password);
    if (!ssidBytes.length || ssidBytes.length > 32 || passwordBytes.length > 63 ||
        (!isOpen && !password.length && !previous?.secured) ||
        (!isOpen && passwordBytes.length > 0 && passwordBytes.length < 8)) {
      notice(tr("SSID oder WLAN-Schlüssel hat eine ungültige Länge."), true);
      return;
    }
    if (!editId && state.wifiProfiles.length >= state.wifiLimit) {
      notice(tr("Der vom Gerätespeicher erlaubte Profilplatz ist ausgeschöpft."), true);
      return;
    }
    const priority = Number($("wifi-priority").value);
    if (!Number.isSafeInteger(priority) || priority < 1) {
      notice(tr("Die Priorität muss eine positive ganze Zahl sein."), true);
      return;
    }
    const candidate = {id: editId || undefined, ssid, priority, password,
      credential: isOpen ? "open" : password ? "replace" : "keep"};
    const profiles = state.wifiProfiles.map(({id, ssid, priority}) => id === editId ?
      candidate : {id, ssid, priority, credential: "keep", password: ""});
    if (!editId) profiles.push(candidate);
    return writeWifi("/api/wifi/profiles", "PUT", {profiles, revision: state.wifiRevision},
      "WLAN-Profile dauerhaft gespeichert. Zum Anwenden die Prioritäten bewusst neu bewerten lassen.",
      () => resetWifiEditor(form));
  });

  $("wifi-profile-list").addEventListener("click", async (event) => {
    if (wifiWriting || state.wifiLimit === null) return;
    const edit = event.target.closest("button[data-profile-edit]");
    if (edit) {
      const profile = state.wifiProfiles[Number(edit.dataset.profileEdit)];
      if (!profile) return;
      const form = $("wifi-profile-form");
      form.dataset.editId = String(profile.id);
      $("wifi-ssid").value = profile.ssid;
      $("wifi-password").value = "";
      $("wifi-open").checked = !profile.secured;
      $("wifi-priority").value = String(profile.priority);
      updateWifiActions();
      $("wifi-ssid").focus();
      return;
    }
    const remove = event.target.closest("button[data-profile-delete]");
    if (!remove) return;
    const id = remove.dataset.profileDelete;
    remove.disabled = true;
    try {
      await writeWifi(`/api/wifi/profiles?id=${encodeURIComponent(id)}`, "DELETE", null,
        "WLAN-Profil entfernt. Die aktive Verbindung wird dadurch nicht automatisch gewechselt.", () => {
          const form = $("wifi-profile-form");
          if (form.dataset.editId === id) resetWifiEditor(form);
        });
    } finally { remove.disabled = false; }
  });

  $("wifi-reconnect").addEventListener("click", async () => {
    if ($("wifi-reconnect").disabled) return;
    return writeWifi("/api/wifi/reconnect", "POST", {},
      "Prioritäten werden bei der bewussten Neuverbindung neu bewertet. Die Geräteadresse kann sich ändern.");
  });

  $("factory-reset-start").addEventListener("click", async () => {
    if (resetPending) return;
    const dialog = $("factory-reset-dialog");
    const status = $("reset-status");
    const poll = ++resetPoll;
    status.textContent = tr("Displaykachel öffnet.");
    resetPending = true;
    resetCsrf = state.bootstrap?.csrf_token;
    try {
      await api("/api/factory-reset/prepare", "POST", {});
    } catch (error) {
      resetPending = false;
      if (resetLeaving) { resetLeaving = false; return; }
      if (poll !== resetPoll) return;
      return handleFailure(error);
    }
    resetPending = false;
    if (resetLeaving) { cancelResetOnLeave(); resetLeaving = false; return; }
    if (poll !== resetPoll) return;
    dialog.showModal();
    $("factory-reset-no").focus();
    await refreshResetStatus(poll);
  });

  async function refreshResetStatus(poll = resetPoll) {
    if (poll !== resetPoll) return;
    try {
      const result = await api("/api/factory-reset/status");
      if (poll !== resetPoll) return;
      const display = result.display;
      $("reset-status").textContent = display === "press_reset" ?
        tr("Kachel offen: Physische RESET-Taste drücken.") :
        display === "confirm_on_display" ? tr("Warnfrage: Am Display Nein oder neu Ja wählen.") :
        display === "reset_stop_pending" ? tr("Reset am Display bestätigt. Der Webdienst muss vor der Löschung schließen; bislang keine Daten gelöscht.") :
        display === "reset_committed" ? tr("Reset bestätigt; Löschung läuft oder steht an.") :
        display === "preparing" ? tr("Displaykachel öffnet.") :
        display === "idle" ? tr("Keine aktive Resetvorbereitung.") :
        tr("Kachel nicht geöffnet. Display prüfen.");
      if (["preparing", "press_reset", "confirm_on_display", "reset_stop_pending"].includes(display) && $("factory-reset-dialog").open)
        setTimeout(() => refreshResetStatus(poll), display === "preparing" ? 500 : 5000);
    } catch (error) {
      if (poll !== resetPoll) return;
      if (error.status === 401) return handleFailure(error);
      $("reset-status").textContent = errorText(error);
    }
  }

  $("factory-reset-no").addEventListener("click", async () => {
    const poll = resetPoll;
    const dialog = $("factory-reset-dialog");
    try {
      await api("/api/factory-reset/cancel", "POST", {});
      if (poll !== resetPoll) return;
      ++resetPoll;
      dialog.close();
      $("reset-status").textContent = tr("Vorbereitung abgebrochen.");
    } catch (error) {
      if (poll !== resetPoll || error === retiredRequest) return;
      if (error.status === 401) return handleFailure(error);
      if (error.status === 409 && error.code === "reset_not_prepared") {
        ++resetPoll;
        dialog.close();
        const message = tr("Keine aktive Resetvorbereitung.");
        $("reset-status").textContent = message;
        notice(message);
        return;
      }
      $("reset-status").textContent = error.code === "reset_already_confirmed" ?
        tr("Reset am Display bestätigt; Abbrechen ist nicht mehr möglich.") : errorText(error);
    }
  });

  $("factory-reset-dialog").addEventListener("cancel", (event) => {
    event.preventDefault();
    $("factory-reset-no").click();
  });

  $("factory-reset-status").addEventListener("click", async () => {
    await refreshResetStatus();
  });

  let imageUploadPending = false;
  $("image-upload-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    if (imageUploadPending) return;
    const form = event.currentTarget;
    const picker = $("image-upload");
    const file = picker.files[0];
    if (!file || file.type !== "image/jpeg" || file.size === 0 || file.size > 131072) {
      notice(tr("Bitte eine JPEG-Datei bis 128 KiB auswählen."), true);
      return;
    }
    imageUploadPending = true;
    setBusy(form, true);
    try {
      await api("/api/images", "POST", file);
      if (picker.files[0] === file) form.reset();
      await refreshImagesAfterWrite();
      notice(tr("Bild geprüft und gespeichert."));
    } catch (error) { await handleFailure(error); }
    finally {
      imageUploadPending = false;
      setBusy(form, false);
    }
  });

  $("image-list").addEventListener("click", async (event) => {
    const button = event.target.closest("button[data-image-id]");
    if (!button) return;
    button.disabled = true;
    try {
      await api("/api/images?id=" + encodeURIComponent(button.dataset.imageId), "DELETE");
      button.closest("li")?.remove();
      await refreshImagesAfterWrite();
      notice(tr("Bild entfernt."));
    } catch (error) { await handleFailure(error); }
    finally { button.disabled = false; }
  });

  $("catalog-image-list").addEventListener("click", async (event) => {
    const button = event.target.closest("button[data-catalog-id]");
    if (!button) return;
    button.disabled = true;
    try {
      const query = "?id=" + encodeURIComponent(button.dataset.catalogId) +
        "&profile=" + encodeURIComponent(button.dataset.catalogProfile);
      await api("/api/images/import" + query, "POST");
      await refreshImagesAfterWrite();
      notice(tr("Mitgeliefertes Bild geprüft."));
    } catch (error) { await handleFailure(error); }
    finally { button.disabled = false; }
  });

  $("catalog-more").addEventListener("click", async () => {
    try { await loadCatalog(true); }
    catch (error) { await handleFailure(error); }
  });

  captureStaticCopy();
  applyLocale("en");
  async function start() {
    try { await loadLanguage(); } catch (_) { /* English is the safe default. */ }
    const loopback = ["localhost", "127.0.0.1", "[::1]"].includes(location.hostname);
    if (location.protocol !== "https:" && !loopback) {
      $("connection").textContent = tr("HTTPS erforderlich");
      notice(tr("Diese Konfiguration ist nur über HTTPS erreichbar."), true);
    } else {
      $("connection").textContent = loopback && location.protocol === "http:" ?
        tr("Lokaler Test") : tr("Sichere lokale Verbindung");
      refreshBootstrap().catch((error) => notice(errorText(error), true));
    }
  }
  void start();
})();
