// Whether Cancel still ends a running storage operation (the recorder's /storage_op_cancel decides by the same rule):
// any of them while Revere waits for the camera's recording to finish, since nothing is changed by then, and after that
// only a move, whose copy to another drive can stop part way.
export function canCancelStorage({ mode, startFresh, waiting }) {
  return !!waiting || (mode === 'move' && !startFresh)
}
