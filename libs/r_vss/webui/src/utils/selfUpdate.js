// Exploratory: what the banner says about a new version of Revere (GET /self_update, r_vss/r_self_updater.h), and
// which buttons it offers. Nothing at all unless revere runs with REVERE_SELF_UPDATE=1.

// u: GET /self_update. dismissed: the dismissKey "Not now" was chosen for in this browser session, if any.
// Returns null (no banner) or { tone, text, actions: [{ id, label }], notesUrl, dismissKey }.
export function selfUpdateBanner(u, dismissed = '') {
  if (!u || !u.enabled) return null
  const v = u.version || 'A new version'
  const name = u.version ? `Revere ${u.version}` : 'A new version of Revere'
  const notesUrl = safeUrl(u.notes_url)

  if (u.restart_needed) {
    return u.can_restart
      ? { tone: 'info', text: `${name} is installed. Restart Revere to start it.`, actions: [{ id: 'restart', label: 'Restart now' }], notesUrl }
      : { tone: 'info', text: `${name} is installed. Restart Revere from its service to start it.`, actions: [], notesUrl }
  }
  if (u.installing) return { tone: 'info', text: `Downloading ${name}…`, actions: [], notesUrl }
  // A version that was installed and didn't start: said once a session, before any newer offer.
  if (u.rolled_back && dismissed !== `rolled_back:${u.rolled_back}`) {
    return {
      tone: 'danger',
      text: u.rolled_back_detail || `Revere ${u.rolled_back} didn't start properly, so the previous version is back.`,
      actions: [{ id: 'later', label: 'OK' }],
      notesUrl: undefined,
      dismissKey: `rolled_back:${u.rolled_back}`,
    }
  }
  if (u.install_error) {
    return {
      tone: 'danger',
      text: `${name} couldn't be installed: ${u.install_error}`,
      actions: [{ id: 'install', label: 'Try again' }, { id: 'later', label: 'Not now' }],
      notesUrl,
      dismissKey: v,
    }
  }
  if (u.state !== 'available' || !u.version || dismissed === v) return null
  if (u.can_install) {
    return {
      tone: 'info',
      text: `${name} is out.`,
      actions: [{ id: 'install', label: 'Install' }, { id: 'skip', label: 'Skip this version' }, { id: 'later', label: 'Not now' }],
      notesUrl,
      dismissKey: v,
    }
  }
  return {
    tone: 'info',
    text: `${name} is out.${u.manual ? ' ' + u.manual : ''}`,
    actions: [{ id: 'skip', label: 'Skip this version' }, { id: 'later', label: 'Not now' }],
    notesUrl,
    dismissKey: v,
  }
}

// How soon to look again: quickly while something is happening, otherwise once a minute.
export function selfUpdatePollMs(u) {
  if (!u || !u.enabled) return 0
  return u.installing || u.checking ? 2000 : 60000
}

// Only http(s) links are followed.
export function safeUrl(url) {
  return /^https?:\/\//i.test(url || '') ? url : undefined
}
