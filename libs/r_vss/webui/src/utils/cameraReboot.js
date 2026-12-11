// A camera's auto-reboot, as the properties pane shows it, from the `reboot` object /cameras gives each camera
// (r_camera_reboots.h): { support, reason, auto: { setting, on, after_min, paused }, last, wait_s }.

export const AFTER_MIN = 10
export const AFTER_MIN_LOWEST = 5
export const AFTER_MIN_HIGHEST = 60

// A whole number of minutes the recorder takes.
export function afterMinOk(m) {
  return Number.isInteger(m) && m >= AFTER_MIN_LOWEST && m <= AFTER_MIN_HIGHEST
}

// What the pane starts from: { on, afterMin }. A camera without the object (an older revere) is off.
export function autoRebootChoice(reboot) {
  const a = reboot?.auto
  return {
    on: a?.on === true,
    afterMin: Number.isInteger(a?.after_min) ? a.after_min : AFTER_MIN,
  }
}

// Whether auto-reboot can be turned on: not for a camera known not to let Revere reboot it. One not checked yet can:
// the recorder checks again before each reboot.
export function autoRebootAllowed(reboot) {
  return !!reboot && reboot.support !== 'not_supported'
}

// The line under the switch: why it can't be on, or what's happened. `nowMs` for how long ago the last reboot was.
// { text, warn } or null.
export function autoRebootStatus(reboot, nowMs) {
  if (!reboot) return null
  if (reboot.support === 'not_supported') {
    if (reboot.reason === 'no_onvif') return { text: "Revere can't reboot this camera: it wasn't found by ONVIF discovery.", warn: false }
    if (reboot.reason === 'no_credentials') return { text: "Revere can't reboot this camera: it has no login for it.", warn: false }
    return { text: "This camera doesn't let Revere's login reboot it.", warn: false }
  }
  if (reboot.auto?.paused) {
    return {
      text: "Paused: the camera's last 3 reboots didn't bring its video back. Check the camera, then resume.",
      warn: true,
    }
  }
  const last = reboot.last
  if (last && Number.isFinite(last.at_ms)) {
    const how = last.trigger === 'auto' ? 'Revere rebooted it' : 'It was rebooted'
    const back = Number.isFinite(last.video_back_ms)
      ? `, and its video was back ${Math.max(1, Math.round(last.video_back_ms / 1000))} s later`
      : ''
    return { text: `${how} ${ago(nowMs - last.at_ms)}${back}.`, warn: false }
  }
  return null
}

function ago(ms) {
  const m = Math.max(0, Math.floor(ms / 60000))
  if (m < 1) return 'just now'
  if (m < 60) return m === 1 ? '1 minute ago' : `${m} minutes ago`
  const h = Math.floor(m / 60)
  if (h < 48) return h === 1 ? '1 hour ago' : `${h} hours ago`
  const d = Math.floor(h / 24)
  return `${d} days ago`
}

// POST /reboot's body for a change: only what changed, so an unchanged after_min stays the camera's default.
export function autoRebootBody(cameraId, before, now) {
  const body = { camera_id: cameraId, action: 'set_auto', auto: now.on }
  if (now.on && now.afterMin !== before.afterMin) body.after_min = now.afterMin
  return body
}
