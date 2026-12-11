// Which sign-in screen to show, from GET /auth_status
// ({ password_set, appliance, local }; older Revere sends only password_set).
//
//   'not_set_up' — an appliance with no local password yet: it's set up from
//                  the Revere app (scan the sticker), never here.
//   'create'     — first run on a normal install: create the local password.
//   'login'      — sign in. On an appliance the password is managed in the
//                  Revere app, so there is nothing to change here.
export const CLAIM_URL = 'https://app.revere.video/claim'

// What the first-run screen asks for besides the new password: the setup code
// a normal install writes for it (newer Revere sends setup_code: true), and, to a
// browser on the same machine, the file it is in. Older Revere asks for none.
export function setupCodeAsk(status) {
  const ask = status?.setup_code === true && status?.password_set === false && status?.appliance !== true
  const file = ask && typeof status?.setup_code_file === 'string' && status.setup_code_file ? status.setup_code_file : ''
  return { ask, file }
}

// Whether the first password has to be set on Revere's own computer: a normal install with none yet, seen from a
// browser on another computer (local: false). Revere refuses it from there, so the form isn't shown. An older Revere
// that doesn't say (no local) gets the form.
export function firstPasswordElsewhere(status) {
  return status?.password_set === false && status?.appliance !== true && status?.local === false
}

export function authMode(status) {
  const passwordSet = status?.password_set !== false
  const appliance = status?.appliance === true
  if (appliance && !passwordSet) return 'not_set_up'
  if (!passwordSet) return 'create'
  return 'login'
}
