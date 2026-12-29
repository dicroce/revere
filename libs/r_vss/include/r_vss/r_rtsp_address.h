#ifndef __r_vss_r_rtsp_address_h
#define __r_vss_r_rtsp_address_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <string>
#include <vector>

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

// What someone typed to add a camera by its address.
struct typed_camera
{
    std::string name;
    std::string ipv4;
    std::string address;
    std::string username;
    std::string password;
    std::string transport;   // "TCP" or "UDP"; empty when it wasn't asked
};

struct camera_to_add
{
    // Why it can't be added, in words for the person who typed it; empty when it can. already_recording is the case
    // where a camera records from this address, and `camera` is that one.
    std::string problem;
    bool already_recording {false};
    // The camera to set up, not saved yet: a new one, or the one that was already found at this address.
    r_disco::r_camera camera;
    // A saved camera that is to be removed, because the one it was corrected into was there already. Mostly empty.
    std::string replaced_id;
};

// The camera to set up for what was typed, given all cameras there are. One address makes one camera, however often it
// is added. `correcting` is the id of a camera saved with an address that turned out wrong: it gets the new address,
// so the wrong one isn't left behind. An id that isn't such a camera's (it records, or it was found over ONVIF) counts
// as none.
R_API camera_to_add camera_from_address(const std::vector<r_disco::r_camera>& cameras, const typed_camera& typed,
                                        const std::string& correcting = std::string());

}

#endif
