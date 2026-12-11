import { test } from 'node:test'
import assert from 'node:assert/strict'
import { afterMinOk, autoRebootChoice, autoRebootAllowed, autoRebootStatus, autoRebootBody } from '../src/utils/cameraReboot.js'

const reboot = (over = {}) => ({
  support: 'supported',
  reason: 'admin',
  auto: { setting: null, on: false, after_min: 10, paused: false },
  last: null,
  wait_s: 0,
  ...over,
})

test('after_min is a whole number of minutes from 5 to 60', () => {
  for (const m of [5, 10, 60]) assert.equal(afterMinOk(m), true)
  for (const m of [4, 61, 7.5, '10', NaN, null, undefined]) assert.equal(afterMinOk(m), false)
})

test('the choice starts as the recorder has it; an older revere without the object is off at 10 minutes', () => {
  assert.deepEqual(autoRebootChoice(reboot()), { on: false, afterMin: 10 })
  assert.deepEqual(autoRebootChoice(reboot({ auto: { setting: true, on: true, after_min: 15, paused: false } })), { on: true, afterMin: 15 })
  assert.deepEqual(autoRebootChoice(undefined), { on: false, afterMin: 10 })
})

test('it can be turned on unless the camera is known not to let Revere reboot it', () => {
  assert.equal(autoRebootAllowed(reboot()), true)
  assert.equal(autoRebootAllowed(reboot({ support: 'unknown', reason: 'not_checked' })), true)
  assert.equal(autoRebootAllowed(reboot({ support: 'not_supported', reason: 'refused' })), false)
  assert.equal(autoRebootAllowed(undefined), false)
})

test("the line under it: why it can't be on, a pause first, then the last reboot", () => {
  const now = 1_000_000_000
  assert.match(autoRebootStatus(reboot({ support: 'not_supported', reason: 'no_onvif' }), now).text, /ONVIF discovery/)
  assert.match(autoRebootStatus(reboot({ support: 'not_supported', reason: 'no_credentials' }), now).text, /no login/)
  assert.match(autoRebootStatus(reboot({ support: 'not_supported', reason: 'refused' }), now).text, /doesn't let/)
  const paused = autoRebootStatus(reboot({
    auto: { setting: true, on: true, after_min: 10, paused: true },
    last: { at_ms: now - 3600_000, trigger: 'auto', result: 'rebooted', video_back_ms: null },
  }), now)
  assert.equal(paused.warn, true)
  assert.match(paused.text, /^Paused/)
  assert.equal(autoRebootStatus(reboot({ last: { at_ms: now - 5 * 60_000, trigger: 'auto', result: 'rebooted', video_back_ms: 42_000 } }), now).text,
    'Revere rebooted it 5 minutes ago, and its video was back 42 s later.')
  assert.equal(autoRebootStatus(reboot({ last: { at_ms: now - 3 * 3600_000, trigger: 'manual', result: 'no_answer', video_back_ms: null } }), now).text,
    'It was rebooted 3 hours ago.')
  assert.equal(autoRebootStatus(reboot(), now), null)
  assert.equal(autoRebootStatus(undefined, now), null)
})

test('the body sends after_min only when it changed, and never while turning it off', () => {
  const before = { on: false, afterMin: 10 }
  assert.deepEqual(autoRebootBody('cam', before, { on: true, afterMin: 10 }), { camera_id: 'cam', action: 'set_auto', auto: true })
  assert.deepEqual(autoRebootBody('cam', before, { on: true, afterMin: 20 }), { camera_id: 'cam', action: 'set_auto', auto: true, after_min: 20 })
  assert.deepEqual(autoRebootBody('cam', { on: true, afterMin: 20 }, { on: false, afterMin: 30 }), { camera_id: 'cam', action: 'set_auto', auto: false })
})
