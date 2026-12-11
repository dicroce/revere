<template>
  <section class="store" aria-labelledby="store-title">
    <h2 id="store-title">Plugins</h2>
    <p class="lead">Add-ons for this Revere. Each is installed from the signed list for this version of Revere.</p>

    <!-- Said to a screen reader as things change (the ring and the spinner are only seen). -->
    <div class="sr-only" role="status" aria-live="polite">{{ announced }}</div>

    <p v-if="actionError" class="error" role="alert">{{ actionError }}</p>

    <div v-if="store && store.auto_updated && store.auto_updated.length" class="note ok" role="status">
      Updated at start: {{ store.auto_updated.join('; ') }}
    </div>

    <div v-if="restarting" class="note warning" role="status">{{ restartText(restartElapsed) }}</div>
    <div v-else-if="store && store.restart_needed" class="note warning">{{ restartNote(store.can_restart) }}</div>

    <p v-if="store && store.feed_notice" class="note warning">{{ store.feed_notice }}</p>
    <p v-if="store && store.dev_warning" class="muted">{{ store.dev_warning }}</p>

    <!-- loading: a skeleton, not a blank page -->
    <div v-if="!store || store.load === 'not_opened' || store.load === 'loading'" class="list" aria-busy="true" aria-label="Loading plugins">
      <div v-for="n in 2" :key="n" class="entry skeleton"><span class="bar wide"></span><span class="bar"></span></div>
    </div>

    <div v-else-if="store.load === 'unavailable'" class="entry">
      <p class="error">{{ unavailableText(store) }}</p>
      <div class="actions"><button class="primary small" @click="open">Try again</button></div>
    </div>

    <ul v-else class="list">
      <li v-for="e in store.entries" :key="e.id" class="entry">
        <div class="head">
          <span class="dot" :class="status(e).tone" aria-hidden="true"></span>
          <h3 class="name">{{ e.name }}</h3>
          <span v-if="e.beta" class="tag">Beta</span>
          <span class="tag quiet">{{ e.source === 'closed' ? 'Not open source' : 'Open source' }}</span>
        </div>
        <p class="desc">{{ e.description }}</p>
        <p class="status" :class="status(e).tone">{{ status(e).text }}</p>

        <!-- terms, inline, with the button that accepts them -->
        <p v-if="termsNote(e)" class="terms">
          {{ termsNote(e) }}
          <a :href="safeUrl(e.terms_url)" target="_blank" rel="noopener noreferrer">View the terms</a>
        </p>
        <p v-if="e.can_remove" class="muted small">{{ removeNote(e) }}</p>
        <p v-if="e.error_detail && e.error_kind" class="muted small">{{ e.error_detail }}</p>

        <div class="actions" role="group" :aria-label="`${e.name} actions`">
          <button
            v-for="a in actions(e)" :key="a.id"
            :class="[a.primary ? 'primary' : 'ghost', 'small']"
            :disabled="busy === e.id"
            @click="act(e, a.id)"
          >{{ a.label }}<span v-if="a.id === 'open'" aria-hidden="true"> ↗</span></button>
        </div>
      </li>
    </ul>

    <p class="foot muted">{{ NETWORK_NOTE }}</p>
  </section>
</template>

<script setup>
import { ref, computed, onMounted, onUnmounted } from 'vue'
import { getPluginStore, openPluginStore, installPlugin, removePlugin, undoRemovePlugin, restartRevere } from '../api.js'
import { entryStatus, entryActions, removeNote, announcement, unavailableText, termsNote, restartNote, restartText, restartIsOver, NETWORK_NOTE } from '../utils/pluginStore.js'

const emit = defineEmits(['settings', 'badge'])
// Whether an installed plugin's settings can be opened from here (the plugin settings view, when it is there).
const props = defineProps({ canOpenSettings: { type: Boolean, default: false } })

const store = ref(null)
const busy = ref(null)
const actionError = ref('')
const announced = ref('')
const restarting = ref(false)
let pollId = null
// Revere stopped answering after Restart now: the next answer means it is back.
let wentAway = false
let restartedAt = 0
const restartElapsed = ref(0)

const entries = computed(() => (store.value ? store.value.entries : []))
const status = (e) => entryStatus(e, entries.value, store.value ? store.value.release_version : '')
const actions = (e) => entryActions(e, entries.value, { canOpenSettings: props.canOpenSettings, canRestart: !!(store.value && store.value.can_restart) })
// Only http(s) links are followed.
const safeUrl = (u) => (/^https:\/\//.test(u || '') ? u : '#')

function take(next) {
  const said = announcement(store.value ? store.value.entries : null, next.entries || [])
  if (said) announced.value = said
  store.value = next
  emit('badge', (next.not_running || []).length)
}

async function refresh() {
  try {
    const next = await getPluginStore()
    // Back after a restart: the page reloads to meet the new Revere.
    if (restarting.value && restartIsOver(wentAway, next)) {
      window.location.reload()
      return
    }
    take(next)
  } catch (e) {
    // While Revere restarts it doesn't answer: that is expected, not an error to show.
    if (restarting.value) wentAway = true
    else actionError.value = e.message
  }
}

// The page was opened: the only thing that asks for the plugin list.
async function open() {
  actionError.value = ''
  try {
    take(await openPluginStore())
  } catch (e) {
    actionError.value = e.message
  }
}

async function act(e, id) {
  actionError.value = ''
  if (id === 'open') {
    window.open(safeUrl(e.url), '_blank', 'noopener,noreferrer')
    return
  }
  if (id === 'restart') {
    await restart()
    return
  }
  if (id === 'settings') {
    emit('settings', e.plugin_name)
    return
  }
  busy.value = e.id
  try {
    let next
    if (id === 'install' || id === 'update') next = await installPlugin(e.id, e.needs_terms ? e.terms_version : 0)
    else if (id === 'remove') next = await removePlugin(e.id)
    else if (id === 'undo') next = await undoRemovePlugin(e.id)
    if (next) take(next)
  } catch (err) {
    actionError.value = err.message
  }
  busy.value = null
}

async function restart() {
  actionError.value = ''
  try {
    await restartRevere()
    restarting.value = true
    wentAway = false
    restartedAt = Date.now()
    restartElapsed.value = 0
    announced.value = 'Restarting Revere'
  } catch (err) {
    actionError.value = err.message
  }
}

onMounted(() => {
  open()
  // An install runs in the background, and the loading list fills in: poll, reading only (no new fetch).
  pollId = setInterval(() => {
    if (restarting.value) restartElapsed.value = Date.now() - restartedAt
    refresh()
  }, 1500)
})
onUnmounted(() => clearInterval(pollId))
</script>

<style scoped>
.store h2 { font-size: 1.05rem; font-weight: 600; margin-bottom: 0.3rem; }
.lead { color: #999; font-size: 0.88rem; margin-bottom: 0.9rem; }
.list { list-style: none; padding: 0; display: flex; flex-direction: column; gap: 0.5rem; }
.entry {
  padding: 0.8rem 0.9rem;
  background: #1e1e1e;
  border: 1px solid #363636;
  border-radius: 6px;
  display: flex;
  flex-direction: column;
  gap: 0.4rem;
}
.head { display: flex; align-items: center; gap: 0.55rem; flex-wrap: wrap; }
.name { font-size: 0.95rem; font-weight: 600; margin: 0; }
.tag { font-size: 0.7rem; color: #e0a83a; border: 1px solid #5a4a26; border-radius: 10px; padding: 0.02rem 0.5rem; }
.tag.quiet { color: #888; border-color: #333; }
.desc { color: #bbb; font-size: 0.87rem; line-height: 1.45; margin: 0; }
.status { font-size: 0.85rem; color: #aaa; margin: 0; }
.status.ok { color: #4caf72; }
.status.warning { color: #e0a83a; }
.status.error { color: #e05555; }
.terms { font-size: 0.85rem; color: #bbb; margin: 0; }
.terms a { color: #4a9eff; }
.muted { color: #888; }
.small { font-size: 0.8rem; }
.error { color: #e05555; font-size: 0.88rem; }
.note { padding: 0.55rem 0.8rem; border-radius: 6px; font-size: 0.87rem; display: flex; gap: 0.8rem; align-items: center; flex-wrap: wrap; margin-bottom: 0.6rem; }
.note.ok { background: #1c2a21; border: 1px solid #2c5a3d; color: #8fd4a8; }
.note.warning { background: #2a2418; border: 1px solid #5a4a26; color: #e0c27a; }
.dot { width: 8px; height: 8px; border-radius: 50%; flex: none; background: #777; }
.dot.ok { background: #4caf72; }
.dot.warning { background: #e0a83a; }
.dot.error { background: #e05555; }
.actions { display: flex; align-items: center; gap: 0.6rem; flex-wrap: wrap; margin-top: 0.2rem; }
button.small { padding: 0.35rem 0.8rem; font-size: 0.8rem; border-radius: 4px; cursor: pointer; }
button.primary { background: #2d6cdf; border: 1px solid #2d6cdf; color: #fff; }
button.ghost { background: none; border: 1px solid #444; color: #ccc; }
button:disabled { opacity: 0.5; cursor: default; }
button:focus-visible, a:focus-visible { outline: 2px solid #4a9eff; outline-offset: 2px; }
.foot { margin-top: 1rem; font-size: 0.8rem; }
.skeleton { gap: 0.5rem; }
.bar { height: 0.8rem; width: 40%; border-radius: 4px; background: #2c2c2c; animation: pulse 1.4s ease-in-out infinite; display: block; }
.bar.wide { width: 65%; }
@keyframes pulse { 50% { opacity: 0.45; } }
@media (prefers-reduced-motion: reduce) { .bar { animation: none; } }
.sr-only { position: absolute; width: 1px; height: 1px; overflow: hidden; clip: rect(0 0 0 0); white-space: nowrap; }
</style>
