// The Plugins page's words and actions for one entry, from GET /plugin_store: one place, tested, so the page
// says the same things as the desktop's (apps/revere plugin_store_ui.h).
//
// An entry (see api.js getPluginStore) has a state: 'not_installed' | 'installed' | 'needs_update' | 'failed_check'
// | 'removal_pending' | 'link'. What may be done is the server's (can_install, can_update, can_remove, can_undo);
// this only words it.

const str = (v) => (typeof v === 'string' ? v : '')

// The site's domain, for a link entry: what "Open site" is about to leave for.
export function domainOf(url) {
  try {
    return new URL(url).hostname
  } catch {
    return ''
  }
}

// Another entry that is installing, by name, or ''.
function installingElsewhere(entry, entries) {
  const other = entries.find((e) => e.installing && e.id !== entry.id)
  return other ? other.name : ''
}

// { text, tone: 'ok'|'warning'|'error'|'neutral' }: the line under the entry's name.
export function entryStatus(entry, entries = [], releaseVersion = '') {
  if (entry.installing) return { text: 'Installing…', tone: 'neutral' }
  if (entry.type === 'link') return { text: `Opens ${domainOf(entry.url) || 'a website'}`, tone: 'neutral' }
  switch (entry.state) {
    case 'installed':
      return { text: entry.installed_version ? `Installed ${entry.installed_version}` : 'Installed', tone: 'ok' }
    case 'needs_update': {
      const to = releaseVersion ? ` to ${releaseVersion}` : ''
      const why = entry.update_blocked === 'terms' ? ' (the terms changed)' : entry.update_blocked === 'more' ? ' (the new version asks for more)' : ''
      return { text: `Not running: needs an update${to}${why}`, tone: 'warning' }
    }
    case 'failed_check':
      return { text: "Not running: it didn't pass its check", tone: 'error' }
    case 'removal_pending':
      return { text: 'Removed when Revere restarts', tone: 'warning' }
    default:
      break
  }
  if (entry.error_kind) return { text: `${entry.error_text || "Couldn't be installed"}`, tone: 'error' }
  const other = installingElsewhere(entry, entries)
  if (other) return { text: `Waiting for ${other} to finish`, tone: 'neutral' }
  return { text: 'Not installed', tone: 'neutral' }
}

// The buttons, in order: [{ id: 'install'|'update'|'remove'|'undo'|'restart'|'open'|'settings', label, primary }].
// One step for terms: "Accept and install" is the install button itself; the terms are on the entry.
export function entryActions(entry, entries = [], { canOpenSettings = false, canRestart = true } = {}) {
  if (entry.installing) return []
  if (entry.type === 'link') return [{ id: 'open', label: 'Open site', primary: true }]
  const waiting = !!installingElsewhere(entry, entries)
  const out = []
  if (entry.can_install && !waiting) {
    const retry = !!entry.error_kind || entry.state === 'failed_check'
    const label = entry.needs_terms ? 'Accept and install' : retry ? (entry.state === 'failed_check' ? 'Reinstall' : 'Try again') : 'Install'
    out.push({ id: 'install', label, primary: true })
  }
  if (entry.can_update && !waiting) {
    out.push({ id: 'update', label: entry.needs_terms ? 'Accept and update' : entry.error_kind ? 'Try again' : 'Update', primary: true })
  }
  if (entry.can_undo) {
    out.push({ id: 'undo', label: 'Undo', primary: true })
    // Where this run can't restart itself, Restart now would strand the person: not offered.
    if (canRestart) out.push({ id: 'restart', label: 'Restart now', primary: false })
  }
  if (entry.state === 'installed' && canOpenSettings) out.push({ id: 'settings', label: 'Settings', primary: false })
  if (entry.can_remove) out.push({ id: 'remove', label: 'Remove', primary: false })
  return out
}

// The terms line under an entry that waits for them: what installing agrees to, or, for an update, that they changed.
export function termsNote(entry) {
  if (!entry.needs_terms) return ''
  if (entry.can_update) return `The terms changed (version ${entry.terms_version}).`
  if (entry.can_install) return `By installing it you agree to its terms (version ${entry.terms_version}).`
  return ''
}

// The notice for a removal that waits for a restart; says where to restart it when this run can't restart itself.
export function restartNote(canRestart) {
  return canRestart ? 'A removal is waiting for Revere to restart.' : 'A removal is waiting for Revere to restart. Restart Revere yourself to finish.'
}

// Said while Revere restarts, instead of the fetch errors the page would otherwise show.
export const RESTARTING_TEXT = 'Restarting… this page reconnects when Revere is back.'
// After about a minute with no answer: say so, rather than wait on for ever.
export const RESTART_STALLED_AFTER_MS = 60_000
export const RESTART_STALLED_TEXT = "Revere hasn't come back after a minute. Check that it is running, then reload this page."

// What the page says while a restart is under way, for the time since Restart now was pressed.
export function restartText(elapsedMs) {
  return elapsedMs >= RESTART_STALLED_AFTER_MS ? RESTART_STALLED_TEXT : RESTARTING_TEXT
}

// Whether the answer to a read means Revere is back after a restart: it answered after it had gone away, or it answers
// without the removal still waiting (a fast restart is over before the page ever saw it go away).
export function restartIsOver(wentAway, store) {
  return !!wentAway || !!(store && store.restart_needed === false)
}

// What Remove does to the plugin's settings, said before it is pressed.
export function removeNote(entry) {
  return entry.removes_settings
    ? "Removing it deletes its settings and saved passwords when Revere restarts. Undo keeps them."
    : 'Its settings are kept if you install it again.'
}

// What a screen reader is told when an entry changes (a live region): '' for no change worth saying.
export function announcement(before, after) {
  if (!before) return ''
  const was = new Map(before.map((e) => [e.id, e]))
  for (const e of after) {
    const b = was.get(e.id)
    if (!b) continue
    if (b.installing && !e.installing) {
      if (e.error_kind) return `${e.name}: ${e.error_text || "couldn't be installed"}`
      if (e.state === 'installed') return `Installed ${e.name}${e.installed_version ? ' ' + e.installed_version : ''}`
    }
    if (b.state !== 'removal_pending' && e.state === 'removal_pending') return `${e.name} will be removed when Revere restarts`
    if (b.state === 'removal_pending' && e.state !== 'removal_pending') return `Removal of ${e.name} undone`
  }
  return ''
}

// The line at the foot of the page: what the network is used for.
export const NETWORK_NOTE = 'Revere checks the plugin list only when this page is open, and when an installed plugin needs an update at start.'

export function unavailableText(store) {
  return str(store && store.unavailable_text) || "Plugins aren't available right now."
}

// How many plugins are not running because they need an update: the badge on the Plugins tab.
export function badgeCount(store) {
  return store && Array.isArray(store.not_running) ? store.not_running.length : 0
}
