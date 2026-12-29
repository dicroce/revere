
#ifndef __revere_assignment_state_h
#define __revere_assignment_state_h

#include <string>
#include "r_utils/r_nullable.h"
#include "r_disco/r_camera.h"
#include "r_pipeline/r_stream_info.h"
#include "r_onvif/r_onvif_session.h"
#include "r_ui_utils/texture.h"
#include "streams_state.h"
#include <vector>
#include <memory>
#include <cstdint>
#include <map>
#include <atomic>
#include <chrono>

namespace revere
{

struct assignment_state
{
    int wizard_step {1};
    int wizard_total_steps {9};
    std::string step_title(const std::string& base) const
    {
        // The title bar says where in the wizard this is; the part after "##"
        // is the step's heading (drawn in the dialog), which also keeps each
        // step's popup id unique.
        return "Add camera \xC2\xB7 step " + std::to_string(wizard_step) + " of " + std::to_string(wizard_total_steps) + "##" + base;
    }
    std::string camera_id;
    std::string ipv4;
    std::vector<r_onvif::onvif_profile_info> available_profiles;
    std::string selected_profile_token;
    int selected_profile_idx {0};
    bool profiles_were_filtered {false};
    r_utils::r_nullable<std::string> rtsp_username;
    r_utils::r_nullable<std::string> rtsp_password;
    std::string rtsp_transport {"TCP"};  // "TCP" or "UDP", chosen with the stream
    std::string camera_friendly_name;
    int64_t byte_rate {64000};
    double continuous_retention_days {3.0};
    int motion_retention_days {10};
    int motion_percentage_estimate {5};
    std::string file_name;
    std::string storage_dir;  // Directory where recording files will be stored
    r_utils::r_nullable<int64_t> num_storage_file_blocks {0};
    r_utils::r_nullable<int64_t> storage_file_block_size {0};
    r_utils::r_nullable<r_disco::r_camera> camera;
    std::map<std::string, r_pipeline::r_sdp_media> sdp_medias;
    r_utils::r_nullable<std::shared_ptr<std::vector<uint8_t>>> maybe_key_frame;
    std::shared_ptr<r_ui_utils::texture> key_frame_texture;
    // The camera's smaller stream (its substream, for live view and analysis). It's looked for while the camera is
    // measured, and kept if the box on the name step stays ticked. sub_can_ask is false for a camera added by its
    // RTSP address, which can't be asked over ONVIF; then the box isn't shown.
    bool sub_can_ask {false};
    bool use_substream {false};
    r_disco::r_camera sub_found;   // only its sub_* fields mean anything
    std::string sub_line;          // what the name step says under the box

    // The Streams section of the camera properties dialog.
    streams_state streams;

    bool do_motion_detection {true};
    std::string motion_detection_file_path;
    r_utils::r_nullable<std::string> error_message;

    // Live status for the "Please wait while we communicate with your camera..."
    // modal. Written from the detached interrogation thread, read from the UI
    // thread; std::atomic for the phase keeps it lock-free. interrogation_start
    // is set right before the thread is launched and is only read from the UI
    // thread once the modal is active, so it doesn't need to be atomic.
    // Phases: 0 = starting, 1 = ONVIF interrogation, 2 = RTSP probe,
    //         3 = decoding key frame, 4 = looking for the smaller stream, 5 = done.
    std::atomic<int> interrogation_phase {0};
    // Counts the tries at a camera added by its address, and moves on when one is cancelled: a try that ends after
    // that saves nothing and shows nothing.
    std::atomic<uint64_t> address_attempt {0};
    // The camera is being added by its address, and isn't saved until it has answered.
    bool adding_by_address {false};
    std::chrono::steady_clock::time_point interrogation_start;
};

}

#endif
