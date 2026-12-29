// Small API helper for the Revere web UI.
//
// Every endpoint except /version, /auth_status, /login, /logout and
// /set_password requires a session from /login. The session reaches the server
// two ways:
//   - as a bearer token, which apiFetch() attaches. It is held in memory and
//     mirrored to localStorage so a reload keeps you signed in until it expires
//     server-side (24h);
//   - as the HttpOnly session cookie the server sets on /login (and on
//     /session), which the browser sends by itself with same-origin GETs: the
//     <img> snapshots, the MSE video fetches, the export download, and the
//     plain fetch() calls for timelines. The server honours the cookie only on
//     GET/HEAD, so every write goes through apiFetch().

import { ref } from 'vue'
import { eraseBody } from './utils/eraseBody.js'
import { setPasswordBody } from './utils/firstPassword.js'

const TOKEN_KEY = 'revere_token'

export const token = ref(localStorage.getItem(TOKEN_KEY) || null)

export function setToken(t) {
  token.value = t || null
  if (t) localStorage.setItem(TOKEN_KEY, t)
  else localStorage.removeItem(TOKEN_KEY)
}

export function isAuthed() {
  return !!token.value
}

// fetch() wrapper that attaches the bearer token and normalizes errors. On 401
// it clears the (now invalid/expired) token so the UI drops back to the login
// prompt.
export async function apiFetch(path, opts = {}) {
  const headers = { ...(opts.headers || {}) }
  if (token.value) headers['Authorization'] = `Bearer ${token.value}`

  const res = await fetch(path, { ...opts, headers })

  if (res.status === 401) {
    setToken(null)
    throw new Error('Session expired — please log in again.')
  }
  if (!res.ok) {
    let msg = `Request failed (${res.status})`
    let said = false
    try {
      const body = await res.json()
      if (body && body.error) { msg = body.error; said = true }
    } catch { /* body wasn't JSON */ }
    // The status, and whether the message is revere's own words, go with the error for a caller that words each
    // refusal itself.
    const err = new Error(msg)
    err.status = res.status
    err.said = said
    throw err
  }
  return res
}

export async function getCameras() {
  const res = await apiFetch('/cameras')
  return (await res.json()).cameras ?? []
}

// Whether discovery's replies look blocked: cameras answer direct probes but
// none answers network discovery (a firewall dropping them, so new cameras
// don't appear). { replies_blocked, warning }; warning is '' when they don't.
export async function getDiscoveryStatus() {
  const res = await apiFetch('/discovery_status')
  return await res.json()
}

// Which build this is (no auth needed):
// { version, build_number, build_time, git_revision, plugins: [{ name, version }] }
export async function getVersion() {
  const res = await fetch('/version')
  if (!res.ok) throw new Error(`version ${res.status}`)
  return res.json()
}

// --- auth ---

export async function getAuthStatus() {
  const res = await fetch('/auth_status')
  if (!res.ok) throw new Error(`auth_status ${res.status}`)
  return res.json() // { password_set: bool, appliance: bool, local: bool } (older Revere: password_set only)
}

// A token restored from localStorage has no cookie yet (or an expired one):
// have the server set it, so cookie-borne requests work again. Clears the
// token if the server no longer accepts it.
export async function ensureSessionCookie() {
  if (!token.value) return
  const res = await fetch('/session', {
    method: 'POST',
    headers: { Authorization: `Bearer ${token.value}` },
  })
  if (res.status === 401) setToken(null)
}

export async function login(password) {
  const res = await fetch('/login', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ password }),
  })
  if (res.status === 401) throw new Error('Invalid password.')
  if (!res.ok) throw new Error(`Login failed (${res.status}).`)
  const j = await res.json()
  setToken(j.token)
  return j
}

// Ends the session server-side and clears its cookie. The local state is
// dropped first so the UI signs out even if the server can't be reached.
export async function logout() {
  const t = token.value
  setToken(null)
  try {
    await fetch('/logout', {
      method: 'POST',
      headers: t ? { Authorization: `Bearer ${t}` } : {},
    })
  } catch { /* offline: the session just expires */ }
}

// Set or change the system password. On first run (no password set) this needs
// no auth; to change an existing password supply the current one (or be logged
// in, in which case the bearer token authorizes the change).
// The first password needs the setup code Revere wrote to a file on its machine.
export async function setSystemPassword(newPassword, currentPassword, setupCode) {
  const headers = { 'Content-Type': 'application/json' }
  if (token.value) headers['Authorization'] = `Bearer ${token.value}`
  const body = setPasswordBody(newPassword, currentPassword, setupCode)

  const res = await fetch('/set_password', {
    method: 'POST',
    headers,
    body: JSON.stringify(body),
  })
  if (!res.ok) {
    // Revere says why (a wrong or missing setup code, another machine, too many tries).
    let why = ''
    try { const b = await res.clone().json(); if (b && b.error) why = b.error } catch {}
    if (why) throw new Error(why)
  }
  if (res.status === 403) {
    throw new Error('The first password has to be set on the Revere machine itself (open the web UI there, or use the desktop app).')
  }
  if (!res.ok) {
    let msg = `Could not set password (${res.status}).`
    try { const b = await res.json(); if (b && b.error) msg = b.error } catch {}
    throw new Error(msg)
  }
  return res.json()
}

// --- record flow ---

const qs = (obj) =>
  Object.entries(obj)
    .filter(([, v]) => v !== undefined && v !== null && v !== '')
    .map(([k, v]) => `${encodeURIComponent(k)}=${encodeURIComponent(v)}`)
    .join('&')

export async function getCameraProfiles(cameraId, username, password) {
  const res = await apiFetch('/camera_profiles?' + qs({ camera_id: cameraId, username, password }))
  return (await res.json()).profiles ?? []
}

// Kicks off the (~15s) measurement and resolves with { byte_rate, video_codec,
// jpeg_b64 } once it completes. Calls onProgress(percent) while polling.
export async function measureCamera(cameraId, username, password, profileToken, onProgress) {
  const start = await apiFetch('/measure_camera?' + qs({
    camera_id: cameraId, username, password, profile_token: profileToken,
  }))
  const { id } = await start.json()

  for (;;) {
    await new Promise((r) => setTimeout(r, 1000))
    const pr = await (await apiFetch('/measure_progress?id=' + encodeURIComponent(id))).json()
    if (onProgress) onProgress(pr.percent_complete ?? 0)
    if (pr.failed) throw new Error(pr.error || 'Measurement failed.')
    if ((pr.percent_complete ?? 0) >= 100) break
  }

  return (await apiFetch('/measure_result?id=' + encodeURIComponent(id))).json()
}

// PTZ control. `cmd` is { action: 'move'|'stop'|'goto_preset'|'list_presets',
// pan?, tilt?, zoom?, timeout?, preset_token? }. Resolves with the server's
// JSON ({ status, presets }). Throws if the camera has no PTZ service.
export async function ptz(cameraId, cmd) {
  const res = await apiFetch('/ptz', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ camera_id: cameraId, ...cmd }),
  })
  return res.json()
}

// A camera's reboot (POST /reboot): `body` is { camera_id, action: 'get'|'reboot'|'set_auto', auto?, after_min? }.
// Resolves with the camera's reboot state as /cameras has it.
export async function cameraReboot(body) {
  const res = await apiFetch('/reboot', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  })
  return res.json()
}

// Convenience wrappers over ptz().
export const ptzMove = (cameraId, pan, tilt, zoom = 0, timeout = '') =>
  ptz(cameraId, { action: 'move', pan, tilt, zoom, timeout })
export const ptzStop = (cameraId) => ptz(cameraId, { action: 'stop' })
export const ptzGotoPreset = (cameraId, presetToken) =>
  ptz(cameraId, { action: 'goto_preset', preset_token: presetToken })
export const ptzListPresets = async (cameraId) =>
  (await ptz(cameraId, { action: 'list_presets' })).presets ?? []

export async function configureCamera(payload) {
  const res = await apiFetch('/configure_camera', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
  })
  return res.json()
}

// Stops recording the camera (it returns to Discovered). When deleteFiles is
// true the server also deletes its storage files, which takes a few seconds
// while recording handles are released, and wants the web password again. Files another camera entry uses are kept:
// files_deleted is false then, and files_kept_note says why.
export async function removeCamera(cameraId, deleteFiles, password) {
  const res = await apiFetch('/remove_camera', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(eraseBody({ camera_id: cameraId, delete_files: !!deleteFiles }, !!deleteFiles, password)),
  })
  return res.json()
}

// Stops recording an added camera, until it is started again (across restarts). Nothing it recorded is deleted.
export async function stopCamera(cameraId) {
  const res = await apiFetch('/stop_camera', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ camera_id: cameraId }),
  })
  return res.json()
}

// Starts a stopped camera recording again.
export async function startCamera(cameraId) {
  const res = await apiFetch('/start_camera', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ camera_id: cameraId }),
  })
  return res.json()
}

// Updates a recording camera's settings (motion detection, motion pruning,
// minimum continuous retention hours). The server bounces the camera so the
// change applies live.
export async function updateCameraProperties(cameraId, props) {
  const res = await apiFetch('/update_camera_properties', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ camera_id: cameraId, ...props }),
  })
  return res.json()
}

// A doorbell's press source, each source's last press and its "Press the doorbell now" test (GET /doorbell_presses).
export async function getDoorbellPresses(cameraId) {
  const res = await apiFetch(`/doorbell_presses?camera_id=${encodeURIComponent(cameraId)}`)
  return res.json()
}

// What to type in a Reolink doorbell's email settings, and how the listener is doing (GET /doorbell_mail_setup).
// login: false leaves the user and password out, for the status read every few seconds.
export async function getDoorbellMailSetup(cameraId, { login = true } = {}) {
  const res = await apiFetch(`/doorbell_mail_setup?camera_id=${encodeURIComponent(cameraId)}${login ? '' : '&login=0'}`)
  return res.json()
}

// A new password for the doorbells' email (POST /doorbell_mail_login), and the setup with it. A doorbell's presses by
// email stop until the new password is typed in its app.
export async function newDoorbellMailLogin(cameraId) {
  const res = await apiFetch(`/doorbell_mail_login?camera_id=${encodeURIComponent(cameraId)}`, { method: 'POST' })
  return res.json()
}

// "Press the doorbell now": a minute in which each of the doorbell's reports of a press is noted; that press doesn't
// ring the phones.
export async function startDoorbellPressTest(cameraId) {
  const res = await apiFetch(`/doorbell_press_test?camera_id=${encodeURIComponent(cameraId)}`, { method: 'POST' })
  return res.json()
}

// Drops a discovered camera. If it's still on the network it will be
// re-discovered on the next poll (mirrors the desktop "Forget" button).
export async function forgetCamera(cameraId) {
  const res = await apiFetch('/forget_camera', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ camera_id: cameraId }),
  })
  return res.json()
}

// Manually adds a (non-ONVIF) camera by its RTSP URL, or corrects the address
// of one (camera_id). It is in the Discovered list until it records; the
// answer's camera_id is the one to set up. Mirrors the desktop's dialog.
export async function addRtspCamera(fields) {
  const res = await apiFetch('/add_rtsp_camera', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(fields),
  })
  return res.json()
}

// --- system plugins (the desktop's Plugins section) ---

// [{ name, display_name, version, enabled, status: { label, tone } | null,
//    lines: [{ text, url?, copy?, warn?, choice? } | { tiles, title? } | { qr, qr_svg }] }]
// A choice is { value, action, options: [{ value, name, subtitle?, cost?, warn? }] } (utils/pluginChoice.js).
export async function getSystemPlugins() {
  const res = await apiFetch('/system_plugins')
  return (await res.json()).plugins ?? []
}

export async function setSystemPluginEnabled(name, enabled) {
  const res = await apiFetch('/system_plugin_enabled', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ name, enabled }),
  })
  return res.json()
}

// A plugin's action, as pressing its button or radio row in the desktop's panel does: { name, action } is the
// plugin and the action id one of its lines offers (a choice's action followed by the option's value).
export async function runSystemPluginAction(name, action) {
  const res = await apiFetch('/system_plugin_action', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ name, action }),
  })
  return res.json()
}

// A plugin's settings, from its setup declaration (utils/pluginSetup.js):
// { name, setup_api, understood, setup: { settings, actions, status }, state }. null when it declares none.
export async function getSystemPluginSetup(name) {
  try {
    const res = await apiFetch(`/system_plugin_setup?name=${encodeURIComponent(name)}`)
    return await res.json()
  } catch (e) {
    if (/\(404\)|No plugin with a setup/.test(e.message)) return null
    throw e
  }
}

// A change to a plugin's settings from this page ({ set | do | add | edit | remove, camera?, item?, value? }). revere
// checks it and queues it for the plugin: { queued: true }, or throws with revere's reason.
export async function changeSystemPluginSetup(name, change) {
  const res = await apiFetch('/system_plugin_setup', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ name, change }),
  })
  return res.json()
}

// Revere Cloud's in-app install:
// { state: 'not_installed'|'installing'|'installed'|'needs_update'|'failed_check',
//   detail, can_install, terms_accepted, terms_url, terms_version,
//   error_kind: ''|'not_available'|'download_failed'|'check_failed'|'write_failed'|'load_failed',
//   error_detail, download_url,
//   update_check: 'not_checked'|'checking'|'available'|'unavailable' (for needs_update),
//   update_version, update_detail }
export async function getRevereCloudInstall() {
  const res = await apiFetch('/revere_cloud_install')
  return res.json()
}

// Starts the install. acceptTermsVersion: the terms version the user just agreed
// to, or null when they agreed to the current one before.
export async function startRevereCloudInstall(acceptTermsVersion) {
  const res = await apiFetch('/revere_cloud_install', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(acceptTermsVersion ? { accept_terms_version: acceptTermsVersion } : {}),
  })
  return res.json()
}

// The Plugins page (GET /plugin_store; see utils/pluginStore.js for the words). Nothing here fetches the plugin list
// except openPluginStore(): the page was opened, or Try again.
// { load: 'not_opened'|'loading'|'ready'|'unavailable', unavailable_text, release_version, restart_needed,
//   not_running: [plugin names that need an update], auto_updated: ['Revere Cloud, from release v0.0.41'],
//   entries: [{ id, type: 'plugin'|'link', name, description, source: 'open'|'closed', beta, state, installed_version,
//     installing, needs_terms, terms_url, terms_version, error_kind, error_text, can_install, can_update, can_remove,
//     can_undo, update_blocked: ''|'terms'|'more', removes_settings, url, plugin_name }] }
export async function getPluginStore() {
  const res = await apiFetch('/plugin_store')
  return res.json()
}

async function postPluginStore(path, body) {
  const res = await apiFetch(`/plugin_store/${path}`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body ?? {}),
  })
  return res.json()
}

export const openPluginStore = () => postPluginStore('open')
// acceptTermsVersion: the entry's terms_version, when the person just accepted it.
export const installPlugin = (id, acceptTermsVersion) =>
  postPluginStore('install', acceptTermsVersion ? { id, accept_terms_version: acceptTermsVersion } : { id })
export const removePlugin = (id) => postPluginStore('remove', { id })
export const undoRemovePlugin = (id) => postPluginStore('undo', { id })
export const restartRevere = () => postPluginStore('restart')

// "Keep this computer awake":
// { enabled, on_battery, power: 'ac'|'battery'|'unknown', wanted, held,
//   problem, unavailable, events: [{ what: 'asleep'|'paused', start_ms, end_ms }] newest first }
export async function getKeepAwake() {
  const res = await apiFetch('/keep_awake')
  return res.json()
}

// Either or both of { enabled, on_battery }; returns the same as getKeepAwake.
export async function setKeepAwake(changes) {
  const res = await apiFetch('/keep_awake', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(changes),
  })
  return res.json()
}

// --- storage operations (the desktop's Move storage / Change retention) ---

// { record_file_path, byte_rate, file_size_text, retention_days }, plus
// new_file_size_text for days when given (what Change retention would make).
export async function getStorageInfo(cameraId, days) {
  const res = await apiFetch('/storage_info?' + qs({ camera_id: cameraId, days }))
  return res.json()
}

// Moves the camera's files to newDir, a folder on the machine Revere runs on;
// with startFresh, deletes its recordings and creates empty files there (and
// wants the web password again).
export async function moveStorage(cameraId, newDir, startFresh, deleteConfirmed, password) {
  const res = await apiFetch('/storage_move', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(eraseBody({ camera_id: cameraId, new_dir: newDir, start_fresh: startFresh, delete_confirmed: deleteConfirmed }, !!startFresh, password)),
  })
  return res.json()
}

// Recreates the recording file for days of video at the current bitrate,
// deleting the camera's recordings (so it wants the web password again).
export async function changeRetention(cameraId, days, deleteConfirmed, password) {
  const res = await apiFetch('/storage_change_retention', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(eraseBody({ camera_id: cameraId, days, delete_confirmed: deleteConfirmed }, true, password)),
  })
  return res.json()
}

// The running (or last) storage operation:
// { kind, camera_id, running, done, error, progress (0..1), status }.
export async function getStorageOp() {
  const res = await apiFetch('/storage_op')
  return res.json()
}

export async function cancelStorageOp() {
  const res = await apiFetch('/storage_op_cancel', { method: 'POST' })
  return res.json()
}
