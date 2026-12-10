#ifndef __revere_service_unit_h
#define __revere_service_unit_h

#include <string>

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

// The unit's text, or empty when one of the paths can't be put on its ExecStart= line.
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
