#ifndef __revere_service_unit_h
#define __revere_service_unit_h

#include <string>
#include <vector>

// The text of the systemd unit `revere --install-service` writes, and what --uninstall-service reads back from it.
// Strings only, so the rules can be tested anywhere; main.cpp does the writing.
namespace revere
{

// One argument of an ExecStart= line, quoted so systemd hands the program exactly this string: a path with spaces,
// quotes, backslashes, % or $ in it included. Empty when it can't be: a line break or another control character.
std::string systemd_quote(const std::string& arg);

// The program on an ExecStart= line, quoted the same way except that $ stays single: systemd expands specifiers in the
// program's path but not variables, so $$ there would stay two characters.
std::string systemd_quote_program(const std::string& path);

// A path as an absolute one, against the directory it was given in: --data-dir ./recordings under sudo means the
// directory sudo was run from, and the unit runs elsewhere.
std::string absolute_service_path(const std::string& path, const std::string& working_dir);

// Where the unit's program and its directories are, for the two sandbox options that only fit some places.
struct service_places
{
    bool in_a_home {false};   // one is under /home, /root or /run/user, which ProtectHome= would hide from the service
    bool in_tmp {false};      // one is under /tmp or /var/tmp, which PrivateTmp= would hide from the service
};

// Whether a path is a directory or inside it, compared as written with . and .. worked out. Absolute paths.
bool service_path_under(const std::string& path, const std::string& dir);

// Each path, and after it the same path with its symbolic links followed when that is a different one: /srv/video
// may be a link into /home, and on some systems /home itself is a link.
std::vector<std::string> service_paths_with_links_followed(const std::vector<std::string>& paths);

// The places of these paths, as written and with links followed.
service_places service_places_of(const std::vector<std::string>& paths);

// The unit's text, or empty when one of the paths can't be put in it (a line break or another control character).
//
// The service decodes camera video and loads plugins, so the unit keeps it to what it needs: no privileges to gain,
// the operating system's own directories read-only, no kernel settings. Home directories and the shared /tmp are
// kept from it too, unless `places` says the program or one of its directories is there.
// ProtectSystem= is "full", not "strict", so recordings can still be moved to another disk. Left out on purpose:
// PrivateDevices= (hardware video decoding needs /dev/dri), ProtectClock= (it adds a device rule for the clock, which
// a systemd that treats it as an allow-list would turn into "no other device"; the empty capability set already stops
// clock changes), MemoryDenyWriteExecute= (GStreamer compiles code at run time) and IPAddressDeny= (cameras and the
// cloud). For the same reason nothing here sets DeviceAllow= or DevicePolicy=.
std::string service_unit_text(const std::string& exe_path,
                              const std::string& data_dir,
                              const std::string& secret_dir,
                              const std::string& user,
                              const service_places& places);

// What --install-service says about the sandbox options it left out, one line each, or empty when it left none out.
std::string service_sandbox_notes(const service_places& places);

// The same, with the places worked out from the three paths.
std::string service_unit_text(const std::string& exe_path,
                              const std::string& data_dir,
                              const std::string& secret_dir,
                              const std::string& user);

// The value given to an option (--data-dir, --secret-dir) on a unit's ExecStart= line: one this writes, or an older
// one with the paths unquoted. Empty when the line or the option isn't there.
std::string service_unit_option(const std::string& unit_text, const std::string& option);

// Why --install-service can't run from this copy of Revere, or empty when it can: the program is inside the AppImage's
// mount (APPDIR), which goes when it stops, or inside a Snap (SNAP), which can't write a system unit. The program's own
// path is what's checked, as both variables are inherited by whatever is started from an AppImage or a Snap.
std::string service_install_refusal(const std::string& exe_path, const std::string& appdir, const std::string& snap);

// A path as one word for a shell, for the commands the service prints.
std::string shell_quote(const std::string& s);

}

#endif
