// What the Stop dialog and a stopped camera's row say (POST /stop_camera, /cameras "stopped").

// The sentences under "Stop recording <name>?", the same as the apps'. A stopped camera writes nothing, so its
// recordings stay; "keep only motion in older video" still clears old video without motion, as it did while recording.
export const STOP_NOTES = [
  'It stops recording until you start it again, even after Revere restarts.',
  'Its video is kept as long as you chose to keep it.',
]

// Who stopped it, in words (/cameras stopped_by): a stop from the Revere app arrives through the cloud plugin.
const STOPPED_BY = {
  person: 'someone signed in',
  agent: "this appliance's agent",
  plugin: 'a plugin (such as Revere Cloud)',
  desktop: 'someone at the recorder',
}

function defaultTime(ms) {
  return new Date(ms).toLocaleString([], { month: 'short', day: 'numeric', hour: 'numeric', minute: '2-digit' })
}

// "Stopped by <who> on <when>." for a stopped camera, "" otherwise; an older Revere's stop without them says less.
export function stoppedLine(camera, time = defaultTime) {
  if (!camera || !camera.stopped) return ''
  const who = STOPPED_BY[camera.stopped_by]
  const when = camera.stopped_at_ms > 0 ? time(camera.stopped_at_ms) : ''
  if (who && when) return `Stopped by ${who} on ${when}.`
  if (who) return `Stopped by ${who}.`
  if (when) return `Stopped on ${when}.`
  return 'Stopped.'
}

// The status dot's class and tooltip for an added camera.
export function recordingDot(camera) {
  if (camera.stopped) return { cls: 'rec-stopped', title: stoppedLine(camera) }
  if (camera.receiving_video) return { cls: 'rec-ok', title: 'Connected' }
  return { cls: 'rec-bad', title: camera.stream_failed ? 'Stream failed' : 'Not connected' }
}
