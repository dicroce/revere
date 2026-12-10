#ifndef __r_vss_r_rtsp_address_h
#define __r_vss_r_rtsp_address_h

#include "r_utils/r_macro.h"
#include <string>

namespace r_vss
{

// The address of a camera someone adds by hand, as typed: checked before it is saved, since the recorder then
// connects to whatever it says.

// The address as it is saved: without the spaces and line ends a paste leaves around it, and with its scheme in lower
// case (RTSP://cam/a is saved as rtsp://cam/a), which is how the desktop's own dialog takes it and what a reader of a
// saved address can count on. The rest of the address is left as typed.
R_API std::string rtsp_address_as_saved(const std::string& typed);

// What is wrong with the address, in words for the person who typed it; empty when it can be saved. It has to be an
// rtsp:// or rtsps:// address (typed in any letter case) that names a camera, with no control character in it. The other
// schemes the RTSP source reads (rtsp-sdp://, rtsph:// and the rest) are refused: none is a camera's own address.
R_API std::string rtsp_address_problem(const std::string& address);

}

#endif
