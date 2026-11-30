<template>
  <!-- A plugin's settings from its setup declaration (utils/pluginSetup.js), changed here as on the recorder itself. -->
  <div class="settings" :id="`plugin-settings-${pluginName}`">
    <p v-if="loadError" class="error">{{ loadError }}</p>
    <p v-else-if="!doc" class="muted">Loading settings...</p>
    <p v-else-if="!model.understood" class="muted">This plugin's settings need a newer Revere. Its status still shows above.</p>
    <template v-else>
      <p v-if="!enabled" class="muted">Turn the plugin on to change its settings.</p>

      <div v-for="it in model.plugin" :key="it.id" class="item">
        <SetupItem :item="it" :camera="null" />
      </div>

      <div v-for="cam in model.cameras" :key="cam.id" class="camera">
        <h4>{{ cam.name }}</h4>
        <div v-for="it in cam.items" :key="it.id" class="item">
          <SetupItem :item="it" :camera="cam.id" />
        </div>
      </div>
    </template>
  </div>
</template>

<script setup>
import { ref, computed, watch, onMounted, onUnmounted, h, defineComponent } from 'vue'
import { getSystemPluginSetup, changeSystemPluginSetup, getCameras } from '../api.js'
import {
  setupModel, currentValue, optionsFor, controlValue, valueProblem, setChange, actionChange, addChange, editChange,
  removeChange, groupItems, changedFields, refusalText, refusalHint, shownValue, dropSentDrafts,
} from '../utils/pluginSetup.js'
import SetupControl from './SetupControl.vue'

const props = defineProps({
  pluginName: { type: String, required: true },
  enabled: { type: Boolean, default: true },
})

const doc = ref(null)
const cameras = ref([])
const loadError = ref('')
const model = computed(() => setupModel(doc.value, cameras.value))
const state = computed(() => doc.value?.state ?? null)

// What is being typed or picked, by "<camera>:<id>", and what each one last said.
const drafts = ref({})
const notes = ref({})
const problems = ref({})
const sending = ref('')

const keyOf = (id, camera) => `${camera || ''}:${id}`

async function load() {
  try {
    const [d, cams] = await Promise.all([getSystemPluginSetup(props.pluginName), getCameras().catch(() => [])])
    doc.value = d
    cameras.value = cams.map((c) => ({ id: c.id, name: c.friendly_name || c.camera_name || c.id }))
    loadError.value = d ? '' : 'This plugin has no settings here.'
  } catch (e) {
    loadError.value = e.message
  }
}

// After a change: the plugin takes it on the recorder's own thread a moment later, then says so in its state. Every
// setting sent since the last look drops its draft once the state is read again, so what shows is the plugin's. One
// typed into again in the meantime keeps what was typed.
let reloadId = null
let sent = {}
function reloadSoon(key, was) {
  sent[key] = was
  clearTimeout(reloadId)
  reloadId = setTimeout(async () => {
    await load()
    dropSentDrafts(drafts.value, sent)
    sent = {}
  }, 1200)
}

// keepDraft: false for a control that sends as it's picked (a switch, a single choice), so a refused pick goes back to
// what the plugin has; true for a typed value, which stays to be corrected.
// setting: the typed setting being saved, whose refusal by revere's check may say what it has to match.
async function send(key, change, { keepDraft = true, setting = null } = {}) {
  if (sending.value) return
  sending.value = key
  problems.value[key] = ''
  notes.value[key] = ''
  const was = JSON.stringify(drafts.value[key])
  try {
    await changeSystemPluginSetup(props.pluginName, change)
    notes.value[key] = 'Sent.'
    reloadSoon(key, was)
  } catch (e) {
    const hint = setting ? refusalHint(setting, e.status) : ''
    problems.value[key] = refusalText(e.status || 0, e.status && !e.said ? null : { error: e.message }) + (hint ? ` ${hint}` : '')
    if (!keepDraft) delete drafts.value[key]
  } finally {
    sending.value = ''
  }
}

// The inline question before something that can't be undone (an action's confirm, removing an item, clearing a
// secret): the question, the button that does it, and Cancel.
function confirmBox(ask, onCancel, busy) {
  return h('div', { class: 'confirm', role: 'alertdialog', 'aria-label': ask.label }, [
    h('p', ask.question),
    h('div', { class: 'actions' }, [
      h('button', { class: ask.danger ? 'danger small' : 'primary small', disabled: busy, onClick: () => { onCancel(); ask.go() } }, ask.label),
      h('button', { class: 'ghost small', onClick: onCancel }, 'Cancel'),
    ]),
  ])
}

// One setting or action, with its control, its words and its result.
const SetupItem = defineComponent({
  props: { item: Object, camera: String },
  setup(p) {
    const asking = ref(null)   // { question, label, danger, go }: the inline question showing, if any
    const actionValue = ref('')
    const groupForm = ref(null)   // { mode: 'add' | 'edit', item?, values, before }
    return () => {
      const it = p.item
      const key = keyOf(it.id, p.camera)
      const busy = !props.enabled || !!sending.value
      const options = it.type === 'choice' ? optionsFor(it, state.value, p.camera) : []
      const note = notes.value[key]
      const problem = problems.value[key]
      const footer = [
        problem ? h('p', { class: 'error' }, problem) : null,
        note && !problem ? h('p', { class: 'muted' }, note) : null,
      ]
      const head = (extra) => h('div', { class: 'item-head' }, [
        h('span', { class: 'item-name' }, it.name),
        it.remote === false ? h('span', { class: 'tag', title: 'Changed on this recorder only, never from the Revere app' }, 'This recorder only') : null,
        ...(extra || []),
      ])
      const help = it.help ? h('p', { class: 'help' }, it.help) : null
      const tag = it.remote === false ? h('span', { class: 'tag', title: 'Changed on this recorder only, never from the Revere app' }, 'This recorder only') : null
      const ask = (a) => { asking.value = a }
      const unask = () => { asking.value = null }

      if (it.kind === 'action') {
        // An action that takes a value: its name over the field, which the button beside it sends. One that takes none:
        // the button itself heads it. Either way its tag is in the head and its help under it.
        const value = it.value && typeof it.value === 'object' ? it.value : null
        const go = () => send(key, actionChange(it, p.camera, value ? controlValue(value, actionValue.value) : undefined))
        const press = () => (it.confirm ? ask({ question: it.confirm, label: it.name, danger: it.danger, go }) : go())
        const button = h('button', { class: (it.danger ? 'danger-ghost' : 'ghost') + ' small', disabled: busy, onClick: press }, it.name)
        return h('div', { class: 'action-item' }, [
          value ? head() : h('div', { class: 'item-head' }, [button, tag]),
          help,
          value ? h('div', { class: 'action' }, [
            h(SetupControl, { setting: { ...value, name: it.name }, modelValue: actionValue.value, disabled: busy, 'onUpdate:modelValue': (v) => (actionValue.value = v) }),
            button,
          ]) : null,
          asking.value ? confirmBox(asking.value, unask, busy) : null,
          ...footer,
        ])
      }

      if (!it.known) {
        return h('div', [head(), h('p', { class: 'muted' }, "This version of Revere can't change this setting.")])
      }

      if (it.type === 'group') {
        const items = groupItems(it, state.value, p.camera)
        const most = typeof it.max === 'number' ? it.max : 16
        const form = groupForm.value
        const openAdd = () => (groupForm.value = { mode: 'add', values: {}, before: {} })
        const openEdit = (i) => (groupForm.value = { mode: 'edit', item: i.id, values: {}, before: {} })
        const save = () => {
          const f = groupForm.value
          const change = f.mode === 'add'
            ? addChange(it, Object.fromEntries(Object.entries(f.values).filter(([, v]) => v !== '')), p.camera)
            : editChange(it, f.item, changedFields(it, f.before, f.values), p.camera)
          groupForm.value = null
          send(key, change)
        }
        return h('div', { class: 'group' }, [
          head([h('span', { class: 'muted' }, `${items.length} of ${most}`)]),
          help,
          items.length
            ? h('ul', { class: 'group-items' }, items.map((i) => h('li', { key: i.id }, [
                h('span', { class: 'item-label' }, i.label),
                i.summary ? h('span', { class: 'muted' }, i.summary) : null,
                h('button', { class: 'ghost small', disabled: busy, onClick: () => openEdit(i) }, 'Edit'),
                h('button', { class: 'danger-ghost small', disabled: busy, onClick: () => ask({
                  question: `Remove ${i.label} from ${it.name}?`, label: 'Remove', danger: true, go: () => send(key, removeChange(it, i.id, p.camera)) }) }, 'Remove'),
              ])))
            : h('p', { class: 'muted' }, 'None yet.'),
          form
            ? h('div', { class: 'group-form' }, [
                form.mode === 'edit' ? h('p', { class: 'muted' }, 'Fill in only what should change. Secrets left empty stay as they are.') : null,
                ...(it.fields || []).map((f) => h('div', { class: 'field-row', key: f.id }, [
                  f.type === 'switch' ? null : h('span', { class: 'field-name' }, f.name),
                  h(SetupControl, {
                    setting: f, modelValue: form.values[f.id], disabled: busy, radioName: `${key}:${f.id}`,
                    options: f.type === 'choice' ? optionsFor(f, state.value, p.camera, it.id) : [],
                    'onUpdate:modelValue': (v) => { form.values[f.id] = controlValue(f, v) },
                  }),
                ])),
                h('div', { class: 'actions' }, [
                  h('button', { class: 'primary small', disabled: busy, onClick: save }, form.mode === 'add' ? 'Add' : 'Save'),
                  h('button', { class: 'ghost small', onClick: () => (groupForm.value = null) }, 'Cancel'),
                ]),
              ])
            : (items.length < most ? h('button', { class: 'ghost small', disabled: busy, onClick: openAdd }, 'Add') : null),
          asking.value ? confirmBox(asking.value, unask, busy) : null,
          ...footer,
        ])
      }

      // A switch or a single choice is sent as it's picked; anything typed waits for Save.
      const now = currentValue(it, state.value, p.camera)
      const immediate = it.type === 'switch' || (it.type === 'choice' && !it.multiple)
      const shown = shownValue(it, now, drafts.value[key], key in drafts.value)
      const update = (raw) => {
        const v = controlValue(it, raw)
        if (immediate) {
          drafts.value[key] = v
          send(key, setChange(it, v, p.camera), { keepDraft: false })
        } else drafts.value[key] = it.type === 'number' ? raw : v
      }
      const value = controlValue(it, shown)
      // A secret is never shown, so anything typed in it is a change; an empty one is cleared with Clear, not Save.
      const changed = key in drafts.value && (it.type === 'secret' ? value !== '' : JSON.stringify(value) !== JSON.stringify(now))
      const local = changed ? valueProblem(it, value, options) : ''
      // Save once something has changed; a secret can also be cleared, as nothing says whether it's set.
      const saveRow = immediate || (!changed && it.type !== 'secret') ? null : h('div', { class: 'actions' }, [
        changed ? h('button', { class: 'primary small', disabled: busy || !!local, onClick: () => send(key, setChange(it, value, p.camera), { setting: it }) }, 'Save') : null,
        it.type === 'secret' ? h('button', { class: 'ghost small', disabled: busy, onClick: () => ask({
          question: `Clear the ${it.name.toLowerCase()} saved on this recorder?`, label: 'Clear', danger: true, go: () => send(key, setChange(it, null, p.camera)) }) }, 'Clear') : null,
        local ? h('span', { class: 'error' }, local) : null,
      ])
      return h('div', [
        it.type === 'switch' ? null : head(),
        help && it.type !== 'switch' ? help : null,
        h(SetupControl, { setting: it, modelValue: shown, options, disabled: busy, radioName: key, 'onUpdate:modelValue': update }),
        it.type === 'switch' ? tag : null,
        it.type === 'switch' ? help : null,
        saveRow,
        asking.value ? confirmBox(asking.value, unask, busy) : null,
        ...footer,
      ])
    }
  },
})

watch(() => props.pluginName, load)
let pollId = null
onMounted(() => {
  load()
  // What the plugin says changes on its own (a camera's options, a group's items): look again now and then.
  pollId = setInterval(load, 10000)
})
onUnmounted(() => {
  clearInterval(pollId)
  clearTimeout(reloadId)
})
</script>

<style scoped>
.settings { display: flex; flex-direction: column; gap: 0.75rem; font-size: 0.85rem; color: #bbb; border-top: 1px solid #2c2c2c; padding-top: 0.7rem; }
.camera { display: flex; flex-direction: column; gap: 0.6rem; padding-left: 0.6rem; border-left: 2px solid #2c2c2c; }
.camera h4 { font-size: 0.85rem; font-weight: 600; color: #ddd; }
.item { display: flex; flex-direction: column; gap: 0.35rem; }
:deep(.item-head) { display: flex; align-items: center; gap: 0.5rem; flex-wrap: wrap; }
:deep(.item-name) { color: #ddd; font-weight: 500; }
:deep(.help) { color: #888; font-size: 0.8rem; }
:deep(.tag) { font-size: 0.7rem; color: #aaa; border: 1px solid #3a3a3a; border-radius: 3px; padding: 0 0.35rem; }
:deep(.muted) { color: #888; font-size: 0.8rem; }
:deep(.error) { color: #e05555; font-size: 0.8rem; }
:deep(.actions) { display: flex; align-items: center; gap: 0.6rem; flex-wrap: wrap; margin-top: 0.3rem; }
:deep(.action) { display: flex; align-items: center; gap: 0.6rem; flex-wrap: wrap; }
:deep(.action .field) { max-width: 18rem; }
:deep(.action-item) { display: flex; flex-direction: column; gap: 0.35rem; }
:deep(.confirm) { display: flex; flex-direction: column; gap: 0.35rem; padding: 0.5rem 0.6rem; border: 1px solid #4a3a2a; border-radius: 4px; background: #241d16; }
:deep(.group-items) { list-style: none; display: flex; flex-direction: column; gap: 0.3rem; padding: 0; margin: 0; }
:deep(.group-items li) { display: flex; align-items: center; gap: 0.6rem; flex-wrap: wrap; }
:deep(.item-label) { color: #ddd; }
:deep(.group-form) { display: flex; flex-direction: column; gap: 0.5rem; padding: 0.55rem 0.65rem; border: 1px solid #333; border-radius: 4px; }
:deep(.field-row) { display: flex; flex-direction: column; gap: 0.25rem; }
:deep(.field-name) { color: #ccc; }
:deep(button.small) { padding: 0.35rem 0.75rem; font-size: 0.8rem; border-radius: 4px; cursor: pointer; }
:deep(button.ghost) { background: none; border: 1px solid #333; color: #ccc; }
:deep(button.primary) { background: #2d6cdf; border: 1px solid #2d6cdf; color: #fff; }
:deep(button.danger) { background: #b83c3c; border: 1px solid #b83c3c; color: #fff; }
:deep(button.danger-ghost) { background: none; border: 1px solid #5a2a2a; color: #e07070; }
:deep(button:disabled) { opacity: 0.5; cursor: default; }
:deep(button:focus-visible) { outline: 2px solid #4a9eff; outline-offset: 2px; }
</style>
