// A plugin's settings, as the web draws them from GET /system_plugin_setup (r_plugin_setup.h has the contract):
//   { name, setup_api, understood, setup: { settings, actions, status }, state }
// The declaration says what can be set and done; the plugin's state says what each setting is now, and a choice's
// options when they come from it. Every change goes to POST /system_plugin_setup, where revere checks it again: what
// this file refuses is only so the page can say so before asking.
//
// A declaration this revere doesn't understand (another setup_api major) is drawn as nothing: the plugin's own lines
// still show. A setting of a type this file doesn't know is shown by its name, and never changed.

const str = (v) => (typeof v === 'string' ? v : '')
const obj = (v) => (v && typeof v === 'object' && !Array.isArray(v) ? v : null)
const arr = (v) => (Array.isArray(v) ? v : [])

export const KNOWN_TYPES = ['switch', 'choice', 'text', 'secret', 'number', 'group']

// Where a setting's value and options are in the state: the plugin's, or the camera's.
function scopeOf(state, camera) {
  const s = obj(state) || {}
  if (!camera) return s
  return obj(obj(s.cameras)?.[camera]) || {}
}

export function currentValue(setting, state, camera) {
  const values = obj(scopeOf(state, camera).values) || {}
  return values[setting.id]
}

// A choice's options: the declared ones, or the state's (for a group's field, under "<group>.<field>").
export function optionsFor(setting, state, camera, group) {
  const declared = setting.options
  const list = declared === 'state'
    ? arr((obj(scopeOf(state, camera).options) || {})[group ? `${group}.${setting.id}` : setting.id])
    : arr(declared)
  return list
    .filter((o) => obj(o) && str(o.value) && str(o.name))
    .map((o) => ({ value: o.value, name: o.name, subtitle: str(o.subtitle), cost: str(o.cost), warn: o.warn === true }))
}

// The page's model: what to draw, in the declaration's order, split by scope. Cameras are revere's ([{ id, name }]).
export function setupModel(doc, cameras) {
  if (!obj(doc) || doc.understood !== true || !obj(doc.setup)) return { understood: false, plugin: [], cameras: [] }
  const setup = doc.setup
  const settings = arr(setup.settings).filter((s) => obj(s) && str(s.id))
  const actions = arr(setup.actions).filter((a) => obj(a) && str(a.id))
  const item = (kind) => (x) => ({ kind, ...x, known: kind === 'action' || KNOWN_TYPES.includes(x.type) })
  const of = (scope) => [
    ...settings.filter((s) => (s.scope || 'plugin') === scope).map(item('setting')),
    ...actions.filter((a) => (a.scope || 'plugin') === scope).map(item('action')),
  ]
  const camera = of('camera')
  return {
    understood: true,
    plugin: of('plugin'),
    cameras: camera.length ? arr(cameras).map((c) => ({ id: c.id, name: c.name || c.id, items: camera })) : [],
  }
}

// What a control shows: what's being typed when there is something, else the plugin's value. A secret never shows the
// plugin's value: a plugin isn't to keep one in its state, and one that does still has it hidden here.
export function shownValue(setting, current, draft, hasDraft) {
  if (hasDraft) return draft
  return setting.type === 'secret' ? '' : current
}

// The value a control holds, from what was typed or picked: a number from its text, a multiple choice's array. null
// when the text isn't one (an empty or unreadable number).
export function controlValue(setting, raw) {
  switch (setting.type) {
    case 'switch': return raw === true
    case 'number': {
      const t = String(raw ?? '').trim()
      if (t === '') return null
      const n = Number(t)
      return Number.isFinite(n) ? n : null
    }
    case 'choice': return setting.multiple ? arr(raw).filter((v) => typeof v === 'string') : str(raw)
    default: return str(raw)
  }
}

// Why a value can't be sent, in words the page shows; '' when it may be. revere checks again, and more (a URL's
// form, a pattern): this is only what the page can say before asking.
export function valueProblem(setting, value, options) {
  switch (setting.type) {
    case 'number': {
      if (value === null || !Number.isFinite(value)) return 'Enter a number.'
      if (typeof setting.min === 'number' && value < setting.min) return `At least ${setting.min}.`
      if (typeof setting.max === 'number' && value > setting.max) return `At most ${setting.max}.`
      return ''
    }
    case 'text':
    case 'secret': {
      const max = typeof setting.max === 'number' ? setting.max : 256
      if ([...value].length > max) return `At most ${max} characters.`
      return ''
    }
    case 'choice': {
      const allowed = new Set(options.map((o) => o.value))
      const picked = setting.multiple ? value : [value]
      if (picked.some((v) => !allowed.has(v))) return 'Pick one of the options.'
      if (setting.multiple) {
        const most = typeof setting.max === 'number' ? setting.max : options.length
        if (picked.length > most) return `Pick at most ${most}.`
      }
      return ''
    }
    default:
      return ''
  }
}

// The change for revere (POST /system_plugin_setup's "change").
export function setChange(setting, value, camera) {
  return { set: setting.id, ...(camera ? { camera } : {}), value }
}

export function actionChange(action, camera, value) {
  return { do: action.id, ...(camera ? { camera } : {}), ...(value !== undefined ? { value } : {}) }
}

// A group's item: added with every field but its secrets left empty, edited with only the fields that changed.
export function addChange(group, fields, camera) {
  return { add: group.id, ...(camera ? { camera } : {}), value: fields }
}

export function editChange(group, item, changed, camera) {
  return { edit: group.id, ...(camera ? { camera } : {}), item, value: changed }
}

export function removeChange(group, item, camera) {
  return { remove: group.id, ...(camera ? { camera } : {}), item }
}

// A group's items, as the state lists them: [{ id, label, summary }].
export function groupItems(group, state, camera) {
  return arr(currentValue(group, state, camera))
    .filter((i) => obj(i) && str(i.id))
    .map((i) => ({ id: i.id, label: str(i.label) || i.id, summary: str(i.summary) }))
}

// The fields of an edit that differ from what the form started with. A secret left empty isn't changed.
export function changedFields(group, before, after) {
  const out = {}
  for (const f of arr(group.fields)) {
    if (!obj(f) || !str(f.id) || !(f.id in after)) continue
    if (f.type === 'secret' && after[f.id] === '') continue
    if (JSON.stringify(after[f.id]) !== JSON.stringify(before[f.id])) out[f.id] = after[f.id]
  }
  return out
}

// A pattern that is one set of characters, repeated ("[a-z0-9/]{1,32}"), as what to type: "Use only lower-case
// letters, digits and /. It has to be 1 to 32 characters long." '' for any other pattern, which isn't shown: a regex
// is nothing to show someone filling in a setting.
// The desktop words it the same way (setup_pattern_hint in plugin_setup_pane.h).
export function patternHint(pattern) {
  const m = /^\^?\[([^\]\[\\^]+)\](?:[*+]|\{(\d+)(?:(,)(\d*))?\})?\$?$/.exec(str(pattern))
  if (!m || /[^\x20-\x7e]/.test(m[1])) return ''
  let set = m[1]
  const take = (range) => {
    if (!set.includes(range)) return false
    set = set.replace(range, '')
    return true
  }
  const names = []
  const lower = take('a-z')
  const upper = take('A-Z')
  if (lower && upper) names.push('letters')
  else if (lower) names.push('lower-case letters')
  else if (upper) names.push('upper-case letters')
  if (take('0-9')) names.push('digits')
  // What's left is single characters. A '-' between two of them would be another range: not worded here.
  if (/.-./.test(set)) return ''
  // The ones that would read as the sentence's own punctuation are named.
  const named = { ' ': 'spaces', '.': 'dots', ',': 'commas' }
  for (const c of set) names.push(named[c] || c)
  const words = names.length > 1 ? `${names.slice(0, -1).join(', ')} and ${names[names.length - 1]}` : names[0]
  // How many, when the pattern counts them: without it "Use only digits." wouldn't help someone who typed three of four.
  let length = ''
  if (m[2] !== undefined) {
    const least = Number(m[2])
    const most = m[3] ? (m[4] === '' ? Infinity : Number(m[4])) : least
    if (most < least || most === 0) return ''
    const count = (n) => `${n} ${n === 1 ? 'character' : 'characters'}`
    if (most === least) length = ` It has to be ${count(least)} long.`
    else if (most === Infinity) length = least > 0 ? ` It has to be at least ${count(least)} long.` : ''
    else if (least === 0) length = ` It has to be at most ${count(most)} long.`
    else length = ` It has to be ${least} to ${count(most)} long.`
  }
  return `Use only ${words}.${length}`
}

// What to add to a refusal of a typed value so the person can fix it: the setting's help says what it wants, so
// nothing when there is help; otherwise, for one with a pattern, what it may hold, in words when the pattern is simple
// enough to say, else only that the value isn't in the plugin's format, never the pattern itself. Only when revere's
// check refused the value (a 400): a plugin that's off or too many changes at once has nothing to do with what was
// typed.
export function refusalHint(setting, status) {
  if (status !== 400 || str(setting.help) || !str(setting.pattern)) return ''
  return patternHint(setting.pattern) || "This value isn't in the format the plugin expects."
}

// After the plugin's state is read again, a sent setting shows the plugin's value: its draft goes. One typed into again
// since it was sent is kept, as that's a new change. sent: { "<key>": the draft as it was sent, as JSON text }.
export function dropSentDrafts(drafts, sent) {
  for (const [key, was] of Object.entries(sent)) {
    if (key in drafts && JSON.stringify(drafts[key]) === was) delete drafts[key]
  }
}

// What the page says of a refusal: revere's words ({ error }), or the HTTP status's when there are none.
export function refusalText(status, body) {
  const e = str(obj(body)?.error)
  if (e) return e.charAt(0).toUpperCase() + e.slice(1) + (/[.!?]$/.test(e) ? '' : '.')
  if (status === 429) return 'Too many changes at once. Try again in a moment.'
  if (status === 409) return 'Turn the plugin on first.'
  if (status === 404) return 'This plugin has no settings here.'
  return "That couldn't be changed."
}
