#ifndef __r_vss_r_export_name_h
#define __r_vss_r_export_name_h

#include "r_utils/r_macro.h"
#include <string>

namespace r_vss
{

// Whether an export's file name, as a client sent it, can be used: a bare file name that stays in the exports folder
// and can be quoted in the download's Content-Disposition header. Non-empty, at most 255 bytes, not "." or "..", and
// no path separator, colon (a drive or a Windows stream), double quote, or control character.
R_API bool is_safe_export_filename(const std::string& name);

}

#endif
