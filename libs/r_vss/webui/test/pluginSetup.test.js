// Run with: npm test (node's built-in test runner; no extra dependencies).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import {
  setupModel, currentValue, optionsFor, controlValue, valueProblem, setChange, actionChange, addChange, editChange,
  removeChange, groupItems, changedFields, refusalText, refusalHint, shownValue, dropSentDrafts, patternHint,
} from '../src/utils/pluginSetup.js'

const setup = {
  settings: [
    { id: 'broker', scope: 'plugin', type: 'text', format: 'url', name: 'Broker address', max: 30, remote: false },
    { id: 'password', scope: 'plugin', type: 'secret', name: 'Password', max: 8 },
    { id: 'quality', scope: 'plugin', type: 'number', name: 'Quality', min: 10, max: 90, step: 5 },
    { id: 'events', scope: 'plugin', type: 'choice', name: 'Events', multiple: true, max: 2,
      options: [{ value: 'all', name: 'Everything' }, { value: 'person', name: 'People' }, { value: 'car', name: 'Cars' }] },
    { id: 'mode', scope: 'camera', type: 'choice', name: 'Apple Home', options: 'state' },
    { id: 'hooks', scope: 'plugin', type: 'group', name: 'Webhooks', fields: [
      { id: 'url', type: 'text', name: 'Address' }, { id: 'events', type: 'choice', name: 'Events', multiple: true, options: 'state' },
      { id: 'secret', type: 'secret', name: 'Signing secret' }] },
    { id: 'future', scope: 'plugin', type: 'colour', name: 'Colour' },
  ],
  actions: [
    { id: 'test', scope: 'plugin', name: 'Send a test message' },
    { id: 'unpair', scope: 'camera', name: 'Remove from Apple Home', danger: true, confirm: 'Sure?' },
  ],
}
const state = {
  v: 1,
  values: { broker: 'mqtt://10.0.0.2', quality: 40, events: ['person'], hooks: [{ id: 'h1', label: 'Home', summary: '10.0.0.9' }, { label: 'no id' }] },
  options: { 'hooks.events': [{ value: 'ring', name: 'Rings' }] },
  cameras: { cam1: { values: { mode: 'live' }, options: { mode: [{ value: 'live', name: 'Live', cost: 'A little CPU', warn: true }, { value: 'off', name: 'Off' }, { name: 'no value' }] } } },
}
const doc = { name: 'p', setup_api: '1.0', understood: true, setup, state }
const byId = (list, id) => list.find((x) => x.id === id)

test('the model: plugin settings then actions, and each of revere\'s cameras with the camera ones', () => {
  const m = setupModel(doc, [{ id: 'cam1', name: 'Porch' }, { id: 'cam2' }])
  assert.equal(m.understood, true)
  assert.deepEqual(m.plugin.map((x) => x.id), ['broker', 'password', 'quality', 'events', 'hooks', 'future', 'test'])
  assert.deepEqual(m.cameras.map((c) => [c.id, c.name, c.items.map((x) => x.id)]), [['cam1', 'Porch', ['mode', 'unpair']], ['cam2', 'cam2', ['mode', 'unpair']]])
  // A type this page doesn't know is kept, marked, and never offered as a control.
  assert.equal(byId(m.plugin, 'future').known, false)
  assert.equal(byId(m.plugin, 'broker').known, true)
  assert.equal(byId(m.plugin, 'test').kind, 'action')
})

test('nothing is drawn for a declaration revere doesn\'t understand, or none', () => {
  for (const d of [{ ...doc, understood: false }, null, {}, { understood: true }]) {
    const m = setupModel(d, [{ id: 'cam1' }])
    assert.deepEqual(m, { understood: false, plugin: [], cameras: [] })
  }
  // No camera settings: no camera sections, whatever cameras revere has.
  assert.deepEqual(setupModel({ ...doc, setup: { settings: [setup.settings[0]] } }, [{ id: 'cam1' }]).cameras, [])
})

test('values and options come from the plugin\'s state, or its camera\'s', () => {
  const mode = byId(setup.settings, 'mode')
  assert.equal(currentValue(byId(setup.settings, 'broker'), state), 'mqtt://10.0.0.2')
  assert.equal(currentValue(mode, state, 'cam1'), 'live')
  assert.equal(currentValue(mode, state, 'cam2'), undefined)
  assert.equal(currentValue(mode, null, 'cam1'), undefined)
  // From the state, only options with a value and a name; the words kept, warn only when true.
  assert.deepEqual(optionsFor(mode, state, 'cam1'), [
    { value: 'live', name: 'Live', subtitle: '', cost: 'A little CPU', warn: true }, { value: 'off', name: 'Off', subtitle: '', cost: '', warn: false }])
  assert.deepEqual(optionsFor(mode, state, 'cam2'), [])
  // Declared ones, and a group's field's from "<group>.<field>".
  assert.deepEqual(optionsFor(byId(setup.settings, 'events'), state).map((o) => o.value), ['all', 'person', 'car'])
  assert.deepEqual(optionsFor(byId(setup.settings, 'hooks').fields[1], state, null, 'hooks').map((o) => o.value), ['ring'])
})

test('what a control holds, and what the page says before sending it', () => {
  const quality = byId(setup.settings, 'quality')
  assert.equal(controlValue(quality, ' 45 '), 45)
  assert.equal(controlValue(quality, ''), null)
  assert.equal(controlValue(quality, 'abc'), null)
  assert.equal(valueProblem(quality, null), 'Enter a number.')
  assert.equal(valueProblem(quality, 5), 'At least 10.')
  assert.equal(valueProblem(quality, 95), 'At most 90.')
  assert.equal(valueProblem(quality, 45), '')

  const broker = byId(setup.settings, 'broker')
  assert.equal(valueProblem(broker, 'x'.repeat(30)), '')
  assert.equal(valueProblem(broker, 'x'.repeat(31)), 'At most 30 characters.')
  // Characters, not bytes or UTF-16 units.
  assert.equal(valueProblem(broker, '🙂'.repeat(30)), '')
  assert.equal(valueProblem({ type: 'text' }, 'x'.repeat(257)), 'At most 256 characters.')

  const events = byId(setup.settings, 'events')
  const opts = optionsFor(events, state)
  assert.deepEqual(controlValue(events, ['all', 3, 'car']), ['all', 'car'])
  assert.equal(valueProblem(events, ['all', 'car'], opts), '')
  assert.equal(valueProblem(events, ['all', 'person', 'car'], opts), 'Pick at most 2.')
  assert.equal(valueProblem(events, ['boat'], opts), 'Pick one of the options.')
  const mode = byId(setup.settings, 'mode')
  assert.equal(valueProblem(mode, 'off', optionsFor(mode, state, 'cam1')), '')
  assert.equal(valueProblem(mode, 'record', optionsFor(mode, state, 'cam1')), 'Pick one of the options.')
  assert.equal(controlValue({ type: 'switch' }, true), true)
  assert.equal(controlValue({ type: 'switch' }, 'true'), false)
})

test('the changes, as revere takes them', () => {
  assert.deepEqual(setChange(byId(setup.settings, 'broker'), 'mqtt://h'), { set: 'broker', value: 'mqtt://h' })
  assert.deepEqual(setChange(byId(setup.settings, 'mode'), 'off', 'cam1'), { set: 'mode', camera: 'cam1', value: 'off' })
  assert.deepEqual(actionChange(byId(setup.actions, 'test')), { do: 'test' })
  assert.deepEqual(actionChange(byId(setup.actions, 'unpair'), 'cam1'), { do: 'unpair', camera: 'cam1' })
  assert.deepEqual(actionChange({ id: 'forget' }, null, 'x'), { do: 'forget', value: 'x' })
  const hooks = byId(setup.settings, 'hooks')
  assert.deepEqual(addChange(hooks, { url: 'https://a' }), { add: 'hooks', value: { url: 'https://a' } })
  assert.deepEqual(editChange(hooks, 'h1', { url: 'https://b' }), { edit: 'hooks', item: 'h1', value: { url: 'https://b' } })
  assert.deepEqual(removeChange(hooks, 'h1', 'cam1'), { remove: 'hooks', camera: 'cam1', item: 'h1' })
})

test('a group\'s items, and an edit sends only what changed (a secret left empty is left as it was)', () => {
  const hooks = byId(setup.settings, 'hooks')
  assert.deepEqual(groupItems(hooks, state), [{ id: 'h1', label: 'Home', summary: '10.0.0.9' }])
  assert.deepEqual(groupItems(hooks, {}), [])
  const before = { url: 'https://a', events: ['ring'], secret: '' }
  assert.deepEqual(changedFields(hooks, before, { url: 'https://a', events: ['ring'], secret: '' }), {})
  assert.deepEqual(changedFields(hooks, before, { url: 'https://b', events: ['ring'], secret: '' }), { url: 'https://b' })
  assert.deepEqual(changedFields(hooks, before, { url: 'https://a', events: [], secret: 'new' }), { events: [], secret: 'new' })
  assert.deepEqual(changedFields(hooks, before, { other: 1 }), {})
  // As the page opens an edit: from nothing, so a secret left empty must not count as a change.
  assert.deepEqual(changedFields(hooks, {}, { secret: '' }), {})
  assert.deepEqual(changedFields(hooks, {}, { url: 'https://c', secret: '' }), { url: 'https://c' })
})

test('a refusal says revere\'s reason, as a sentence, or what its status means', () => {
  assert.equal(refusalText(400, { error: 'broker address is changed on the recorder only' }), 'Broker address is changed on the recorder only.')
  assert.equal(refusalText(400, { error: 'Done.' }), 'Done.')
  assert.equal(refusalText(429, {}), 'Too many changes at once. Try again in a moment.')
  assert.equal(refusalText(409, null), 'Turn the plugin on first.')
  assert.equal(refusalText(404, { error: 7 }), 'This plugin has no settings here.')
  assert.equal(refusalText(500, {}), "That couldn't be changed.")
})

test('a refused typed value says what it has to match, when its help doesn\'t already', () => {
  assert.equal(refusalHint({ type: 'text', pattern: '[a-z/]*' }, 400), 'Use only lower-case letters and /.')
  // A pattern that can't be put in words is never shown: a regex is nothing to show someone filling in a setting.
  for (const pattern of ['[a-z]+/[a-z]+', '[a-z\u00e9]*', '(a|b)*', '\\d{4}']) {
    const hint = refusalHint({ type: 'text', pattern }, 400)
    assert.equal(hint, "Check the plugin's instructions for what it accepts.")
    assert.ok(!hint.includes(pattern))
  }
  assert.equal(refusalHint({ type: 'text', pattern: '[a-z/]*', help: 'Lower-case letters and /' }, 400), '')
  assert.equal(refusalHint({ type: 'text' }, 400), '')
  assert.equal(refusalHint({ type: 'number', min: 1 }, 400), '')
})

test('a pattern that is one set of characters is put in words', () => {
  assert.equal(patternHint('[a-z/]*'), 'Use only lower-case letters and /.')
  assert.equal(patternHint('[A-Z0-9 ]+'), 'Use only upper-case letters, digits and spaces.')
  // Characters that would read as the sentence's own punctuation are named.
  assert.equal(patternHint('[a-z.,]*'), 'Use only lower-case letters, dots and commas.')
  // A counted pattern says how many too: "Use only digits." alone wouldn't help someone who typed three of four.
  assert.equal(patternHint('[0-9]{4}'), 'Use only digits. It has to be 4 characters long.')
  assert.equal(patternHint('^[A-Za-z0-9_-]{1,32}$'), 'Use only letters, digits, _ and -. It has to be 1 to 32 characters long.')
  assert.equal(patternHint('[a-z]{2,}'), 'Use only lower-case letters. It has to be at least 2 characters long.')
  assert.equal(patternHint('[a-z]{0,8}'), 'Use only lower-case letters. It has to be at most 8 characters long.')
  assert.equal(patternHint('[a-z]{1}'), 'Use only lower-case letters. It has to be 1 character long.')
  assert.equal(patternHint('[a-z]{0,}'), 'Use only lower-case letters.')
  // Any other pattern isn't worded: another range, a negated set, more than the one set, an escape, no set at all, a
  // count that makes no sense, a character outside plain ASCII.
  for (const p of ['[a-f0-9]+', '[^a-z]*', '[a-z]+@[a-z]+', '[a-z\\d]*', '[a-z]{,3}', '[a-z]{3,1}', '[a-z]{0}', '[a-z\u00e9]*', '[]', '(a|b)*', '', undefined]) {
    assert.equal(patternHint(p), '', String(p))
  }
})

test('the pattern is added only when revere\'s check refused the value', () => {
  const prefix = { type: 'text', pattern: '[a-z/]*' }
  // The plugin is off, too many changes at once, a request that never got an answer: none is about what was typed.
  assert.equal(refusalHint(prefix, 409), '')
  assert.equal(refusalHint(prefix, 429), '')
  assert.equal(refusalHint(prefix, 500), '')
  assert.equal(refusalHint(prefix, undefined), '')
})

test('a sent setting drops its draft, unless it was typed into again', () => {
  const sentAs = (v) => JSON.stringify(v)
  const drafts = { ':prefix': 'revere/ab', ':port': '1884', ':enabled': true, 'cam1:mode': 'off' }
  // prefix was typed into again after it was sent; port and enabled are as sent; mode wasn't sent at all.
  dropSentDrafts(drafts, { ':prefix': sentAs('revere/a'), ':port': sentAs('1884'), ':enabled': sentAs(true) })
  assert.deepEqual(drafts, { ':prefix': 'revere/ab', 'cam1:mode': 'off' })
  // One sent with nothing typed (a group's change, a secret's Clear) has no draft to drop.
  dropSentDrafts(drafts, { ':hooks': sentAs(undefined) })
  assert.deepEqual(drafts, { ':prefix': 'revere/ab', 'cam1:mode': 'off' })
})

test('a secret never shows the plugin\'s value, even when its state holds one', () => {
  const password = byId(setup.settings, 'password')
  const leaky = { ...state, values: { ...state.values, password: 'hunter2-from-state' } }
  const now = currentValue(password, leaky)
  assert.equal(now, 'hunter2-from-state')
  assert.equal(shownValue(password, now, undefined, false), '')
  // What's typed shows; other settings show the plugin's value.
  assert.equal(shownValue(password, now, 'n', true), 'n')
  const broker = byId(setup.settings, 'broker')
  assert.equal(shownValue(broker, currentValue(broker, leaky), undefined, false), 'mqtt://10.0.0.2')
})
