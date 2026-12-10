import { test } from 'node:test'
import assert from 'node:assert/strict'
import { STOP_NOTES, recordingDot, stoppedLine } from '../src/utils/cameraStop.js'

test('stopping says the recordings are kept, as the apps do', () => {
  assert.ok(STOP_NOTES.includes('Its video is kept as long as you chose to keep it.'))
})

test('a stopped camera reads as stopped, not as a failure', () => {
  assert.deepEqual(recordingDot({ stopped: true, receiving_video: false, stream_failed: true }), { cls: 'rec-stopped', title: 'Stopped.' })
  assert.deepEqual(recordingDot({ receiving_video: true }), { cls: 'rec-ok', title: 'Connected' })
  assert.deepEqual(recordingDot({ receiving_video: false, stream_failed: true }), { cls: 'rec-bad', title: 'Stream failed' })
  // An older Revere has no "stopped": its cameras read as before.
  assert.deepEqual(recordingDot({ receiving_video: false }), { cls: 'rec-bad', title: 'Not connected' })
})

test('a stopped camera says who stopped it and when', () => {
  const at = (ms) => `T${ms}`
  assert.equal(stoppedLine({ stopped: true, stopped_by: 'plugin', stopped_at_ms: 5 }, at), 'Stopped by a plugin (such as Revere Cloud) on T5.')
  assert.equal(stoppedLine({ stopped: true, stopped_by: 'person', stopped_at_ms: 5 }, at), 'Stopped by someone signed in on T5.')
  assert.equal(stoppedLine({ stopped: true, stopped_by: 'agent', stopped_at_ms: 0 }, at), "Stopped by this appliance's agent.")
  // Stopped in the recorder's own window.
  assert.equal(stoppedLine({ stopped: true, stopped_by: 'desktop', stopped_at_ms: 5 }, at), 'Stopped by someone at the recorder on T5.')
  assert.equal(stoppedLine({ stopped: true, stopped_by: 'other', stopped_at_ms: 7 }, at), 'Stopped on T7.')
  assert.equal(stoppedLine({ stopped: true }, at), 'Stopped.')
  assert.equal(stoppedLine({ stopped: false, stopped_by: 'plugin', stopped_at_ms: 5 }, at), '')
})
