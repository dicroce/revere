<template>
  <section class="plugins">
    <h2>Plugins <span v-if="authed" class="count">{{ plugins.length }}</span></h2>
    <p v-if="!authed" class="empty">Sign in to see and manage plugins.</p>
    <p v-else-if="error" class="error">{{ error }}</p>
    <p v-else-if="loaded && plugins.length === 0 && !showCloud" class="empty">No system plugins loaded.</p>

    <!-- Revere Cloud until it's loaded: install it, or update one built for an older Revere. -->
    <div v-if="showCloud" class="plugin cloud">
      <div class="head">
        <span class="dot" :class="cloudTone"></span>
        <span class="name">Revere Cloud</span>
        <span class="state">{{ cloudLabel }}</span>
      </div>
      <div class="lines">
        <p class="text">Revere Cloud is an optional plugin that connects this system to the Revere Cloud infrastructure, so the Revere mobile app can reach your cameras remotely. Some of its features are paid. It is not open source, and Revere works fully without it.</p>
        <p v-if="cloudStateText" class="text">{{ cloudStateText }}</p>
        <p v-if="cloudErrorText" class="error">{{ cloudErrorText }}<span v-if="cloud.error_detail" class="muted"> ({{ cloud.error_detail }})</span></p>
        <p v-if="cloudStartError" class="error">{{ cloudStartError }}</p>

        <div v-if="showingTerms && cloud.can_install" class="terms">
          <p class="text">Revere Cloud connects this system to Revere's servers. By installing it you agree to the
            <a :href="safeUrl(cloud.terms_url)" target="_blank" rel="noopener noreferrer">Revere Cloud terms</a>
            (version {{ cloud.terms_version }}).</p>
          <div class="actions">
            <button class="primary small" :disabled="cloudBusy" @click="installCloud(true)">Agree and install</button>
            <button class="ghost small" @click="showingTerms = false">Cancel</button>
          </div>
        </div>
        <div v-else class="actions">
          <button v-if="cloud.can_install" class="primary small" :disabled="cloudBusy" @click="onInstallClick">{{ cloudActionLabel }}</button>
          <a v-if="offerDownload" :href="safeUrl(cloud.download_url)" target="_blank" rel="noopener noreferrer">Download page</a>
        </div>
      </div>
    </div>

    <div v-for="p in plugins" :key="p.name" class="plugin">
      <div class="head">
        <span class="dot" :class="p.status ? p.status.tone : 'neutral'"></span>
        <span class="name">{{ p.display_name || shortName(p.name) }}</span>
        <span v-if="p.version" class="version">{{ p.version }}</span>
        <span class="state">{{ p.status ? p.status.label : (p.enabled ? 'Enabled' : 'Disabled') }}</span>
        <label class="switch" :title="p.enabled ? 'Turn this plugin off' : 'Turn this plugin on'">
          <input
            type="checkbox"
            :checked="p.enabled"
            :disabled="busy === p.name"
            @change="toggle(p, $event.target.checked)"
          />
          <span class="track"><span class="knob"></span></span>
          <span class="switch-label">Enabled</span>
        </label>
        <button v-if="p.has_setup" class="ghost small settings-toggle" :aria-expanded="settingsOpen.has(p.name) ? 'true' : 'false'"
                @click="toggleSettings(p.name)">Settings</button>
      </div>

      <div v-if="p.lines.length" class="lines">
        <PluginLines :lines="p.lines" :plugin-name="p.name" :busy="actionBusy" :radio-key="radioKey"
                     @pick="(line, option) => pick(p, line, option)" @run="(action) => runAction(p, action)" />
      </div>
      <p v-if="toggleError && toggleError.name === p.name" class="error">{{ toggleError.message }}</p>
      <PluginSettings v-if="p.has_setup && settingsOpen.has(p.name)" :plugin-name="p.name" :enabled="p.enabled" />
    </div>
  </section>
</template>

<script setup>
import { ref, computed, watch, onMounted, onUnmounted } from 'vue'
import { getSystemPlugins, setSystemPluginEnabled, runSystemPluginAction, getRevereCloudInstall, startRevereCloudInstall } from '../api.js'
import { pickChoice, runAndSettle } from '../utils/pluginChoice.js'
import PluginLines from './PluginLines.vue'
import PluginSettings from './PluginSettings.vue'
import { settingsTarget } from '../pluginSettingsNav.js'
import { nextTick } from 'vue'

const props = defineProps({ authed: { type: Boolean, default: false } })

const plugins = ref([])
const loaded = ref(false)
const error = ref('')
const busy = ref(null)
const toggleError = ref(null)

// Revere Cloud's in-app install (GET /revere_cloud_install).
const cloud = ref(null)
const showingTerms = ref(false)
const cloudBusy = ref(false)
const cloudStartError = ref('')

// The same words as the desktop (apps/revere cloud_download.cpp).
const CLOUD_ERRORS = {
  not_available: "Revere Cloud isn't available for this version of Revere yet. You can get it from the download page instead.",
  download_failed: "Revere Cloud couldn't be downloaded. Check this computer's internet connection and try again.",
  check_failed: "The downloaded Revere Cloud failed its integrity check, so it wasn't installed.",
  write_failed: "Revere Cloud couldn't be saved to the plugins folder.",
  load_failed: "Revere Cloud was installed but couldn't be started. Restart Revere to try again.",
}

const showCloud = computed(() => props.authed && cloud.value && cloud.value.state !== 'installed')
const cloudTone = computed(() => ({ needs_update: 'warning', failed_check: 'error' })[cloud.value?.state] || 'neutral')
const cloudLabel = computed(() => ({
  not_installed: 'Not installed',
  installing: 'Installing',
  needs_update: 'Needs updating',
  failed_check: 'Failed check',
})[cloud.value?.state] || '')
const cloudStateText = computed(() => ({
  installing: 'Installing Revere Cloud...',
  needs_update: 'Revere Cloud needs updating for this version of Revere.',
  failed_check: "Revere Cloud failed its integrity check, so it wasn't started. Reinstall it.",
})[cloud.value?.state] || '')
const cloudErrorText = computed(() => {
  const kind = cloud.value?.error_kind
  if (!kind || cloud.value.state === 'installing') return ''
  return CLOUD_ERRORS[kind] || "Revere Cloud couldn't be installed."
})
const cloudActionLabel = computed(() => ({
  needs_update: 'Update Revere Cloud',
  failed_check: 'Reinstall Revere Cloud',
})[cloud.value?.state] || 'Install Revere Cloud')
// Builds that can't install it themselves, and releases with no plugin for this platform.
const offerDownload = computed(() => {
  const c = cloud.value
  if (!c) return false
  return (!c.can_install && c.state !== 'installing') || c.error_kind === 'not_available'
})

function onInstallClick() {
  if (cloud.value.terms_accepted) installCloud(false)
  else showingTerms.value = true
}

async function installCloud(acceptTerms) {
  cloudBusy.value = true
  cloudStartError.value = ''
  try {
    cloud.value = await startRevereCloudInstall(acceptTerms ? cloud.value.terms_version : null)
    showingTerms.value = false
  } catch (e) {
    cloudStartError.value = e.message
  }
  cloudBusy.value = false
  pollCloud()
}

// Every second while it installs; the plugin list picks it up when it's done.
let cloudPollId = null
async function pollCloud() {
  clearTimeout(cloudPollId)
  if (!props.authed) return
  const was = cloud.value?.state
  try {
    cloud.value = await getRevereCloudInstall()
  } catch {
    return   // an older revere without the route, or signed out: no card
  }
  if (cloud.value.state === 'installing') cloudPollId = setTimeout(pollCloud, 1000)
  else if (was === 'installing') refreshPlugins()   // just loaded: list it now
}

// "revere_cloud_system_plugin" -> "revere_cloud", for a plugin that doesn't
// name itself (as the desktop's plugin_short_name).
function shortName(name) {
  return name.replace(/_system_plugin$/, '')
}

// Only http(s) links are followed; anything else a plugin sends is inert.
function safeUrl(url) {
  return /^https?:\/\//i.test(url || '') ? url : undefined
}

async function refresh() {
  await refreshPlugins()
  if (cloud.value?.state !== 'installing') pollCloud()
}

async function refreshPlugins() {
  if (!props.authed) {
    plugins.value = []
    cloud.value = null
    return
  }
  try {
    plugins.value = await getSystemPlugins()
    error.value = ''
  } catch (e) {
    error.value = e.message
  } finally {
    loaded.value = true
  }
}

// A radio row picked: the plugin's action for it, then the plugin's lines again (the plugin moves its selected row
// itself, a moment after it is asked), and the rows drawn from them whatever the pick came to.
const actionBusy = ref(false)
const radioKey = ref(0)   // new key, new rows: the dots follow the plugin's value, not the last click
async function pick(p, line, option) {
  await doAction(p, (deps) => pickChoice(line, option, deps))
}

// A button on a line: the plugin's action, then its lines again.
async function runAction(p, action) {
  await doAction(p, (deps) => runAndSettle(action, deps))
}

async function doAction(p, go) {
  if (actionBusy.value) return
  actionBusy.value = true
  toggleError.value = null
  try {
    const r = await go({
      run: (action) => runSystemPluginAction(p.name, action),
      refresh: refreshPlugins,
      settle: () => { radioKey.value++ },
      wait: (ms) => new Promise((resolve) => setTimeout(resolve, ms)),
    })
    if (r.error) toggleError.value = { name: p.name, message: r.error.message }
  } finally {
    actionBusy.value = false
  }
}

async function toggle(p, enabled) {
  busy.value = p.name
  toggleError.value = null
  try {
    await setSystemPluginEnabled(p.name, enabled)
  } catch (e) {
    toggleError.value = { name: p.name, message: e.message }
  }
  busy.value = null
  await refresh()
}

// Which plugins' settings are open. One opened from elsewhere (openPluginSettings) opens here and is scrolled to.
const settingsOpen = ref(new Set())
function toggleSettings(name) {
  const next = new Set(settingsOpen.value)
  if (next.has(name)) next.delete(name)
  else next.add(name)
  settingsOpen.value = next
}
async function openFromTarget() {
  const t = settingsTarget.value
  if (!t || !plugins.value.some((p) => p.name === t.name && p.has_setup)) return
  settingsOpen.value = new Set([...settingsOpen.value, t.name])
  settingsTarget.value = null
  await nextTick()
  document.getElementById(`plugin-settings-${t.name}`)?.scrollIntoView({ behavior: 'smooth', block: 'start' })
}
watch([settingsTarget, plugins], openFromTarget)

let pollId = null
watch(() => props.authed, refresh)
onMounted(() => {
  refresh()
  // A plugin's status changes on its own (connecting, a pairing code): poll.
  pollId = setInterval(refresh, 5000)
})
onUnmounted(() => {
  clearInterval(pollId)
  clearTimeout(cloudPollId)
})
</script>

<style scoped>
.plugins h2 {
  font-size: 0.95rem;
  font-weight: 600;
  margin-bottom: 0.6rem;
  display: flex;
  align-items: center;
  gap: 0.5rem;
}
.count {
  font-size: 0.75rem;
  color: #888;
  background: #222;
  border-radius: 10px;
  padding: 0.05rem 0.5rem;
}
.empty, .muted { color: #888; font-size: 0.9rem; }
.error { color: #e05555; font-size: 0.85rem; }

.plugin {
  padding: 0.7rem 0.85rem;
  background: #1e1e1e;
  border: 1px solid #363636;
  border-radius: 6px;
  display: flex;
  flex-direction: column;
  gap: 0.6rem;
}
.plugin + .plugin { margin-top: 0.4rem; }
.head { display: flex; align-items: center; gap: 0.6rem; flex-wrap: wrap; }
.name { font-weight: 500; }
.version { color: #666; font-size: 0.75rem; }
.state { color: #aaa; font-size: 0.85rem; }

.dot { width: 8px; height: 8px; border-radius: 50%; flex: none; }
.dot.ok { background: #4caf72; }
.dot.warning { background: #e0a83a; }
.dot.error { background: #e05555; }
.dot.neutral { background: #777; }

.switch { margin-left: auto; display: flex; align-items: center; gap: 0.45rem; cursor: pointer; font-size: 0.85rem; color: #ccc; }
.switch input { position: absolute; opacity: 0; width: 0; height: 0; }
.track {
  width: 32px;
  height: 18px;
  border-radius: 9px;
  background: #3a3a3a;
  position: relative;
  transition: background 0.15s;
}
.knob {
  position: absolute;
  top: 2px;
  left: 2px;
  width: 14px;
  height: 14px;
  border-radius: 50%;
  background: #ddd;
  transition: transform 0.15s;
}
.switch input:checked + .track { background: #2d6cdf; }
.switch input:checked + .track .knob { transform: translateX(14px); }
.switch input:focus-visible + .track { outline: 2px solid #4a9eff; outline-offset: 2px; }
.switch input:disabled + .track { opacity: 0.5; }

.lines { display: flex; flex-direction: column; gap: 0.45rem; font-size: 0.85rem; color: #bbb; line-height: 1.45; }
button.ghost {
  background: none;
  border: 1px solid #333;
  color: #ccc;
  border-radius: 4px;
  cursor: pointer;
}
button.small { padding: 0.35rem 0.75rem; font-size: 0.8rem; }
button.primary {
  background: #2d6cdf;
  border: 1px solid #2d6cdf;
  color: #fff;
  border-radius: 4px;
  cursor: pointer;
}
button.primary:disabled { opacity: 0.5; cursor: default; }
.actions { display: flex; align-items: center; gap: 0.75rem; flex-wrap: wrap; }
.settings-toggle { margin-left: 0.25rem; }
button.ghost:focus-visible { outline: 2px solid #4a9eff; outline-offset: 2px; }
.actions a, .terms a { color: #4a9eff; }
.terms { display: flex; flex-direction: column; gap: 0.45rem; }
</style>
