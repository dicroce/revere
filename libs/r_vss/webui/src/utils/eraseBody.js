// The body of a request that may delete recordings. The server asks for the web password again when it does (and
// refuses without it), so the password goes with the request only then: a request that deletes nothing never
// carries it.
export function eraseBody(fields, deletes, password) {
  return deletes && password ? { ...fields, password } : { ...fields }
}

// Whether the Remove Camera dialog's button may be pressed: never while a request is out, and with the password
// typed when the files are deleted too.
export function removeReady({ busy, deleteFiles, password }) {
  return !busy && (!deleteFiles || !!password)
}

// Whether the storage dialog's Start may be pressed: never while a request is out (a second Enter would send it
// twice, and count a wrong password twice). A move needs a folder, and to start fresh it needs the deletion
// confirmed and the password. A resize always deletes, so it always needs both, and a bitrate to size from.
export function storageReady({ mode, starting, newDir, startFresh, deleteConfirmed, password, byteRate, days }) {
  if (starting) return false
  if (mode === 'move')
    return (newDir || '').trim() !== '' && (!startFresh || (!!deleteConfirmed && !!password))
  return byteRate > 0 && days > 0 && !!deleteConfirmed && !!password
}
