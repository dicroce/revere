// The body of a request that may delete recordings. The server asks for the web password again when it does (and
// refuses without it), so the password goes with the request only then: a request that deletes nothing never
// carries it.
export function eraseBody(fields, deletes, password) {
  return deletes && password ? { ...fields, password } : { ...fields }
}
