<template>
  <div v-if="!authChecked" class="splash">Loading…</div>

  <LoginView
    v-else-if="!authed"
    :password-set="passwordSet"
    :appliance="appliance"
    :setup-code-asked="setupCodeAsked"
    :setup-code-file="setupCodeFile"
    :local="localBrowser"
    @authenticated="onAuthenticated"
  />

  <CameraView
    v-else-if="selectedCamera"
    :camera="selectedCamera"
    :initial-iso="selectedCameraIso"
    @close="closeCamera"
  />

  <div v-else class="app">
    <header class="header">
      <img src="/logos/revere-lockup-white.svg" alt="Revere" class="logo" />
      <nav class="tabs">
        <button :class="{ active: tab === 'manage' }" @click="goTab('manage')">Config</button>
        <button :class="{ active: tab === 'live' }" @click="goTab('live')">Live</button>
        <button :class="{ active: tab === 'timeline' }" @click="goTab('timeline')">Timeline</button>
        <button :class="{ active: tab === 'plugins' }" @click="goTab('plugins')">
          Plugins<span v-if="pluginBadge > 0" class="badge" :aria-label="`, ${pluginBadge} not running: needs an update`">{{ pluginBadge }}</span>
        </button>
      </nav>
      <span class="spacer"></span>
      <button class="signout" @click="leaveOrAsk(signOut, pendingLeave)">Sign out</button>
    </header>

    <main class="content">
      <ManageTab v-if="tab === 'manage'" />
      <StoreTab v-else-if="tab === 'plugins'" can-open-settings @badge="pluginBadge = $event" @settings="openSettings" />

      <template v-else>
        <div v-if="error" class="error">{{ error }}</div>
        <div v-else-if="liveCameras.length === 0" class="empty">
          No cameras are recording yet. Add one from the Config tab.
        </div>
        <TimelineView v-else-if="tab === 'timeline'" :cameras="liveCameras" @open="openCameraAt" />
        <div v-else class="camera-grid">
          <CameraCard
            v-for="(camera, index) in liveCameras"
            :key="camera.id"
            :camera="camera"
            :index="index"
            :total="liveCameras.length"
            @click="selectedCamera = camera"
          />
        </div>
      </template>
    </main>

    <footer v-if="versionLabel" class="footer" :title="versionDetails">{{ versionLabel }}</footer>
  </div>

  <!-- Leaving the camera properties with edits that aren't saved. -->
  <div v-if="pendingLeave" class="leave-overlay">
    <div class="leave-dialog" role="alertdialog" aria-label="Discard changes?">
      <h3>Discard changes?</h3>
      <p>This camera's properties have changes that aren't saved. Leave without saving them?</p>
      <div class="leave-actions">
        <button class="ghost" @click="pendingLeave = null">Keep editing</button>
        <button class="danger-solid" @click="discardAndLeave">Discard changes</button>
      </div>
    </div>
  </div>

  <!-- Asks to update a Revere Cloud built for an older Revere, over any view. -->
  <CloudUpdatePrompt v-if="authChecked && authed" />
</template>

<script setup>
import { ref, computed, onMounted, onUnmounted } from 'vue'
import { isAuthed, getAuthStatus, getCameras, getVersion, logout, ensureSessionCookie, getPluginStore } from './api.js'
import { badgeCount } from './utils/pluginStore.js'
import CameraCard from './components/CameraCard.vue'
import CameraView from './components/CameraView.vue'
import StoreTab from './components/StoreTab.vue'
import { openPluginSettings } from './pluginSettingsNav.js'
import ManageTab from './components/ManageTab.vue'
import TimelineView from './components/TimelineView.vue'
import LoginView from './components/LoginView.vue'
import CloudUpdatePrompt from './components/CloudUpdatePrompt.vue'
import { unsaved, leaveOrAsk } from './utils/unsaved.js'

const authChecked = ref(false)
const passwordSet = ref(true)
const appliance = ref(false)
const setupCodeAsked = ref(false)
const setupCodeFile = ref('')
// Whether this browser is on Revere's own computer (GET /auth_status; an older Revere doesn't say).
const localBrowser = ref(true)
const authed = computed(() => isAuthed())

const tab = ref('manage')
// Plugins that aren't running because they need an update: the badge on the Plugins tab, read without a network
// request (GET /plugin_store never fetches the plugin list).
const pluginBadge = ref(0)
async function loadPluginBadge() {
  if (!authed.value) return
  try { pluginBadge.value = badgeCount(await getPluginStore()) } catch { /* an older Revere: no badge */ }
}
// What to do once the person has said to discard their unsaved camera properties (see utils/unsaved.js).
const pendingLeave = ref(null)
function goTab(t) {
  if (t === tab.value) return
  leaveOrAsk(() => { tab.value = t }, pendingLeave)
}
// The Plugins tab's Settings for an installed plugin: the Manage tab, with that plugin's settings open.
function openSettings(name) {
  goTab('manage')
  openPluginSettings(name)
}
function discardAndLeave() {
  const go = pendingLeave.value
  pendingLeave.value = null
  unsaved.value = false
  if (go) go()
}
const liveCameras = ref([])
const error = ref(null)
const selectedCamera = ref(null)
// ISO time the single-camera view should open at (null = live). Set by the
// Timeline tab so a tile click lands on the shared playhead.
const selectedCameraIso = ref(null)

// ?camera=<id> opens that camera once the camera list has loaded (the desktop
// app's "Open in web UI"). Closing the camera view drops the parameter, so a
// reload goes back to the grid.
let pendingCameraId = new URLSearchParams(window.location.search).get('camera')

function clearCameraParam() {
  const url = new URL(window.location.href)
  if (!url.searchParams.has('camera')) return
  url.searchParams.delete('camera')
  window.history.replaceState(window.history.state, '', url.pathname + url.search + url.hash)
}

function openPendingCamera() {
  if (!pendingCameraId) return
  const camera = liveCameras.value.find((c) => c.id === pendingCameraId)
  pendingCameraId = null
  if (camera) selectedCamera.value = camera
  else clearCameraParam() // not a recording camera: stay on the grid
}

function openCameraAt(camera, iso) {
  selectedCameraIso.value = iso ?? null
  selectedCamera.value = camera
}

function closeCamera() {
  selectedCamera.value = null
  selectedCameraIso.value = null
  clearCameraParam()
}

let pollId = null

// Which build this is, for support: "Revere 0.0.31 (build 273)", with the
// build time and plugin versions on hover.
const version = ref(null)
const versionLabel = computed(() =>
  version.value ? `Revere ${version.value.version} (build ${version.value.build_number})` : '')
const versionDetails = computed(() => {
  const v = version.value
  if (!v) return ''
  const plugins = (v.plugins ?? []).map((p) => `${p.name} ${p.version ?? '(version unknown)'}`)
  return [`Built ${v.build_time}`, `Revision ${v.git_revision}`, ...plugins].join('\n')
})

async function loadLive() {
  loadPluginBadge()
  if (!authed.value) return
  try {
    const cams = await getCameras() // apiFetch attaches the token; clears it on 401
    liveCameras.value = cams.filter((c) => c.state === 'assigned')
    error.value = null
    openPendingCamera()
  } catch (e) {
    // A 401 clears the token (api.js) -> the gate flips back to the login screen.
    error.value = `Could not reach Revere: ${e.message}`
  }
}

function onAuthenticated() {
  passwordSet.value = true
  loadLive()
}

function signOut() {
  logout()
  selectedCamera.value = null
  selectedCameraIso.value = null
  clearCameraParam()
  liveCameras.value = []
  tab.value = 'manage'
}

onMounted(async () => {
  try {
    const status = await getAuthStatus()
    passwordSet.value = !!status.password_set
    appliance.value = status.appliance === true
    setupCodeAsked.value = status.setup_code === true
    setupCodeFile.value = typeof status.setup_code_file === 'string' ? status.setup_code_file : ''
    localBrowser.value = status.local !== false
  } catch {
    passwordSet.value = true
  }
  // Verify a stored token (if any) before showing the app, and make sure the
  // browser holds its session cookie (snapshots and video rely on it).
  if (authed.value) {
    try { await getCameras() } catch { /* invalid token cleared by api.js */ }
  }
  if (authed.value) {
    try { await ensureSessionCookie() } catch { /* offline: the grid shows the error */ }
  }
  authChecked.value = true
  getVersion().then((v) => { version.value = v }).catch(() => { /* older Revere: no footer */ })

  if (authed.value) loadLive()
  pollId = setInterval(loadLive, 5000)
})

onUnmounted(() => clearInterval(pollId))
</script>

<style scoped>
.leave-overlay { position: fixed; inset: 0; background: rgba(0, 0, 0, 0.6); display: flex; align-items: center; justify-content: center; z-index: 200; }
.leave-dialog { width: 380px; max-width: calc(100vw - 2rem); background: #1e1e1e; border: 1px solid #363636; border-radius: 8px; padding: 1.1rem; }
.leave-dialog h3 { font-size: 1rem; font-weight: 600; margin: 0 0 0.5rem; }
.leave-dialog p { font-size: 0.9rem; color: #bbb; margin: 0 0 1rem; }
.leave-actions { display: flex; justify-content: flex-end; gap: 0.6rem; }
.leave-actions button { padding: 0.45rem 1rem; font-size: 0.9rem; }
.leave-actions .danger-solid { background: #b83232; border-color: #b83232; color: #fff; }
.leave-actions .danger-solid:hover { background: #c83c3c; }
.app {
  display: flex;
  flex-direction: column;
  min-height: 100vh;
}

.header {
  display: flex;
  align-items: center;
  gap: 1.5rem;
  padding: 0.75rem 1.5rem;
  background: #1e1e1e;
  border-bottom: 1px solid #363636;
}

.header .logo {
  height: 26px;
  display: block;
}

.tabs {
  display: flex;
  gap: 0.25rem;
}

.tabs button {
  background: none;
  border: none;
  color: #888;
  padding: 0.4rem 0.9rem;
  font-size: 0.9rem;
  border-radius: 4px;
  cursor: pointer;
}

.tabs button:hover { color: #ccc; }
.tabs button.active { color: #fff; background: #363636; }
.badge {
  display: inline-block;
  margin-left: 0.4rem;
  min-width: 1.1rem;
  padding: 0 0.3rem;
  border-radius: 9px;
  background: #e0a83a;
  color: #1a1a1a;
  font-size: 0.7rem;
  font-weight: 700;
  line-height: 1.1rem;
  text-align: center;
}

.header .spacer { flex: 1; }

.signout {
  background: none;
  border: 1px solid #333;
  color: #ccc;
  padding: 0.35rem 0.8rem;
  font-size: 0.8rem;
  border-radius: 4px;
  cursor: pointer;
}
.signout:hover { color: #fff; border-color: #4a4a4a; }

.content {
  flex: 1;
  padding: 1.5rem;
}

.footer {
  padding: 0.5rem 1.5rem;
  color: #666;
  font-size: 0.75rem;
  border-top: 1px solid #262626;
}

.camera-grid {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(320px, 1fr));
  gap: 1rem;
}

.empty,
.error {
  text-align: center;
  margin-top: 4rem;
  color: #888;
  font-size: 0.95rem;
}

.error { color: #e05555; }

.splash {
  position: fixed;
  inset: 0;
  display: flex;
  align-items: center;
  justify-content: center;
  color: #888;
  background: #111;
}

/* A phone: the logo and Sign out share the first row and the tabs take the second, so the page doesn't scroll
   sideways. The tabs scroll inside their own row if a longer set ever doesn't fit. */
@media (max-width: 700px) {
  .header { flex-wrap: wrap; gap: 0.5rem 0.75rem; padding: 0.6rem 0.75rem; }
  .header .spacer { display: none; }
  .signout { order: 1; margin-left: auto; }
  .tabs { order: 2; flex-basis: 100%; min-width: 0; overflow-x: auto; }
  .tabs button { white-space: nowrap; padding: 0.4rem 0.7rem; }
}
</style>
