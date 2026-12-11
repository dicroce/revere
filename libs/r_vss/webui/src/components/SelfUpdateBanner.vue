<template>
  <!-- Exploratory: a new version of Revere is out (GET /self_update). A strip along the bottom, over any view; nothing
       unless revere runs with REVERE_SELF_UPDATE=1. -->
  <div v-if="banner" class="banner" :class="banner.tone" role="status">
    <span class="text">{{ banner.text }}</span>
    <a v-if="banner.notesUrl" :href="banner.notesUrl" target="_blank" rel="noopener noreferrer">What's new</a>
    <span v-if="actionError" class="error">{{ actionError }}</span>
    <span class="spacer"></span>
    <button
      v-for="a in banner.actions"
      :key="a.id"
      :class="a.id === 'install' || a.id === 'restart' ? 'primary' : 'ghost'"
      :disabled="busy"
      @click="act(a.id)"
    >{{ a.label }}</button>
  </div>
</template>

<script setup>
import { ref, computed, onMounted, onUnmounted } from 'vue'
import { getSelfUpdate, installSelfUpdate, skipSelfUpdate, restartSelfUpdate } from '../api.js'
import { selfUpdateBanner, selfUpdatePollMs } from '../utils/selfUpdate.js'

const update = ref(null)
const busy = ref(false)
const actionError = ref('')
const dismissed = ref('')

// "Not now" lasts the browser session, for that version.
const DISMISS_KEY = 'revere.selfUpdateDismissed'
try { dismissed.value = sessionStorage.getItem(DISMISS_KEY) || '' } catch { /* private mode */ }

const banner = computed(() => selfUpdateBanner(update.value, dismissed.value))

let pollId = null
async function poll() {
  clearTimeout(pollId)
  try {
    update.value = await getSelfUpdate()
  } catch {
    return   // an older revere without the route, or signed out
  }
  const ms = selfUpdatePollMs(update.value)
  if (ms) pollId = setTimeout(poll, ms)
}

async function act(id) {
  actionError.value = ''
  if (id === 'later') {
    dismissed.value = banner.value?.dismissKey || ''
    try { sessionStorage.setItem(DISMISS_KEY, dismissed.value) } catch { /* private mode */ }
    return
  }
  busy.value = true
  try {
    const v = update.value?.version || ''
    if (id === 'install') update.value = await installSelfUpdate(v)
    else if (id === 'skip') update.value = await skipSelfUpdate(v)
    else if (id === 'restart') await restartSelfUpdate()
  } catch (e) {
    actionError.value = e.message
  }
  busy.value = false
  poll()
}

onMounted(poll)
onUnmounted(() => clearTimeout(pollId))
</script>

<style scoped>
.banner {
  position: fixed;
  left: 1rem;
  right: 1rem;
  bottom: 1rem;
  z-index: 110;
  display: flex;
  align-items: center;
  flex-wrap: wrap;
  gap: 0.6rem;
  padding: 0.6rem 0.9rem;
  background: #1e1e1e;
  border: 1px solid #363636;
  border-radius: 8px;
  font-size: 0.85rem;
  color: #ccc;
}
.banner.danger { border-color: #7a3b3b; }
.banner a { color: #6ea0ff; }
.error { color: #e08585; }
.spacer { flex: 1; }
button { border-radius: 4px; cursor: pointer; padding: 0.35rem 0.9rem; font-size: 0.85rem; }
button.primary { background: #2d6cdf; border: none; color: #fff; }
button.primary:disabled { background: #333; color: #777; cursor: default; }
button.ghost { background: none; border: 1px solid #333; color: #ccc; }
</style>
