#include "test_service_unit.h"
#include "service_unit.h"
#include <string>
#include <vector>
#include <filesystem>
#include <sstream>
#include <system_error>

using namespace revere;
using namespace std;

REGISTER_TEST_FIXTURE(test_service_unit);

void test_service_unit::test_a_plain_path_is_written_as_it_is()
{
    RTF_ASSERT_EQUAL(systemd_quote("/var/lib/revere"), string("/var/lib/revere"));
    RTF_ASSERT_EQUAL(systemd_quote("/opt/revere/revere"), string("/opt/revere/revere"));
    RTF_ASSERT_EQUAL(systemd_quote("/mnt/disk-2/revere_data.v1"), string("/mnt/disk-2/revere_data.v1"));
}

void test_service_unit::test_a_path_systemd_would_split_or_expand_is_quoted()
{
    RTF_ASSERT_EQUAL(systemd_quote("/mnt/my disk/revere"), string("\"/mnt/my disk/revere\""));
    // % is a specifier and $ a variable to systemd, even in quotes: doubled, each is itself.
    RTF_ASSERT_EQUAL(systemd_quote("/mnt/100%/revere"), string("\"/mnt/100%%/revere\""));
    RTF_ASSERT_EQUAL(systemd_quote("/mnt/$HOME"), string("\"/mnt/$$HOME\""));
    RTF_ASSERT_EQUAL(systemd_quote("/mnt/a\"b\\c"), string("\"/mnt/a\\\"b\\\\c\""));
    RTF_ASSERT_EQUAL(systemd_quote("/mnt/it's;x"), string("\"/mnt/it's;x\""));
    RTF_ASSERT_EQUAL(systemd_quote(""), string("\"\""));
}

// The service user's home doesn't exist or can't be written: a library that keeps a cache (dconf) keeps it
// in the data directory instead of failing to make one and saying so in the log.
void test_service_unit::test_caches_go_in_the_data_directory()
{
    auto has = [](const string& unit, const string& line) { return unit.find("\n" + line + "\n") != string::npos; };
    RTF_ASSERT(has(service_unit_text("/opt/revere/revere", "/var/lib/revere", "/var/lib/revere/secret", "revere"),
                   "Environment=XDG_CACHE_HOME=/var/lib/revere/.cache"));
    // Quoted as a whole where systemd would split it; a % doubled, a $ left alone (Environment= doesn't expand it).
    RTF_ASSERT(has(service_unit_text("/opt/revere/revere", "/mnt/my disk/revere", "/mnt/my disk/revere/secret", "revere"),
                   "Environment=\"XDG_CACHE_HOME=/mnt/my disk/revere/.cache\""));
    RTF_ASSERT(has(service_unit_text("/opt/revere/revere", "/mnt/100%/revere", "/mnt/100%/revere/secret", "revere"),
                   "Environment=\"XDG_CACHE_HOME=/mnt/100%%/revere/.cache\""));
    RTF_ASSERT(has(service_unit_text("/opt/revere/revere", "/mnt/$x/revere", "/mnt/$x/revere/secret", "revere"),
                   "Environment=\"XDG_CACHE_HOME=/mnt/$x/revere/.cache\""));
}

void test_service_unit::test_a_path_with_a_line_break_is_refused()
{
    RTF_ASSERT(systemd_quote("/mnt/a\nb").empty());
    RTF_ASSERT(systemd_quote("/mnt/a\tb").empty());
    RTF_ASSERT(systemd_quote(string("/mnt/a\x7f", 7)).empty());
    RTF_ASSERT(service_unit_text("/opt/revere/revere", "/mnt/a\nb", "/mnt/a\nb/secret", "revere").empty());
    RTF_ASSERT(service_unit_text("/opt/re\nvere", "/var/lib/revere", "/var/lib/revere/secret", "revere").empty());
}

void test_service_unit::test_the_unit_gives_back_the_paths_it_was_written_with()
{
    const vector<string> paths = {
        "/var/lib/revere", "/mnt/my disk/revere", "/mnt/100%/rev$ere", "/mnt/a\"b\\c d", "/mnt/it's here", "/mnt/%%$$"};
    for(const auto& p : paths)
    {
        auto unit = service_unit_text("/opt/my apps/revere", p, p + "/secret", "revere");
        RTF_ASSERT(!unit.empty());
        RTF_ASSERT_EQUAL(service_unit_option(unit, "--data-dir"), p);
        RTF_ASSERT_EQUAL(service_unit_option(unit, "--secret-dir"), p + "/secret");
    }

    auto unit = service_unit_text("/opt/my apps/revere", "/mnt/my disk", "/mnt/my disk/secret", "revere");
    RTF_ASSERT(unit.find("ExecStart=\"/opt/my apps/revere\" --headless --data-dir \"/mnt/my disk\" --secret-dir \"/mnt/my disk/secret\"\n") != string::npos);
    RTF_ASSERT(unit.find("User=revere\nGroup=revere\n") != string::npos);
    RTF_ASSERT(unit.find("Restart=always\n") != string::npos);
    RTF_ASSERT(unit.find("WantedBy=multi-user.target\n") != string::npos);
}

void test_service_unit::test_an_older_unit_with_bare_paths_is_read()
{
    const string older =
        "[Unit]\n"
        "Description=Revere Video Surveillance System\n"
        "\n"
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=/usr/local/revere/revere --headless --data-dir /mnt/storage/revere --secret-dir /mnt/storage/revere/secret\n"
        "User=revere\n";
    RTF_ASSERT_EQUAL(service_unit_option(older, "--data-dir"), string("/mnt/storage/revere"));
    RTF_ASSERT_EQUAL(service_unit_option(older, "--secret-dir"), string("/mnt/storage/revere/secret"));
}

void test_service_unit::test_a_unit_without_the_option_gives_nothing()
{
    RTF_ASSERT(service_unit_option("", "--data-dir").empty());
    RTF_ASSERT(service_unit_option("[Service]\nUser=revere\n", "--data-dir").empty());
    RTF_ASSERT(service_unit_option("[Service]\nExecStart=/usr/local/revere/revere --headless\n", "--data-dir").empty());
    // The option last on the line, with no value after it.
    RTF_ASSERT(service_unit_option("[Service]\nExecStart=/usr/local/revere/revere --data-dir\n", "--data-dir").empty());
    // Another key that ends in ExecStart=.
    RTF_ASSERT(service_unit_option("[Service]\nExecStartPre=/bin/true --data-dir /tmp\n", "--data-dir").empty());
}

void test_service_unit::test_a_relative_path_is_made_absolute()
{
#ifdef IS_WINDOWS
    // The service file is for systemd, so Linux only; these are Linux paths, which Windows reads another way
    // (no drive: not a full path; \ for /).
    RTF_SKIP("the service file is Linux only, and these are Linux paths");
#else
    RTF_ASSERT_EQUAL(absolute_service_path("recordings", "/home/someone"), string("/home/someone/recordings"));
    RTF_ASSERT_EQUAL(absolute_service_path("./recordings/", "/home/someone"), string("/home/someone/recordings"));
    RTF_ASSERT_EQUAL(absolute_service_path("../shared/revere", "/home/someone"), string("/home/shared/revere"));
    RTF_ASSERT_EQUAL(absolute_service_path("/mnt/storage/revere/", "/home/someone"), string("/mnt/storage/revere"));
    RTF_ASSERT_EQUAL(absolute_service_path("/mnt//storage/./revere", "/home/someone"), string("/mnt/storage/revere"));
    RTF_ASSERT_EQUAL(absolute_service_path("/", "/home/someone"), string("/"));
    RTF_ASSERT_EQUAL(absolute_service_path("my disk", "/mnt"), string("/mnt/my disk"));
    RTF_ASSERT(absolute_service_path("", "/home/someone").empty());
#endif
}

void test_service_unit::test_the_program_keeps_its_dollar()
{
    // No variables in the program's path, so a $ there stays single; a % is still a specifier and is doubled.
    RTF_ASSERT_EQUAL(systemd_quote_program("/usr/local/revere/revere"), string("/usr/local/revere/revere"));
    RTF_ASSERT_EQUAL(systemd_quote_program("/opt/a$b/revere"), string("\"/opt/a$b/revere\""));
    RTF_ASSERT_EQUAL(systemd_quote_program("/opt/my apps/100%/revere"), string("\"/opt/my apps/100%%/revere\""));
    RTF_ASSERT_EQUAL(systemd_quote_program("/opt/a\"b\\c/revere"), string("\"/opt/a\\\"b\\\\c/revere\""));
    RTF_ASSERT(systemd_quote_program("/opt/a\nb/revere").empty());

    auto unit = service_unit_text("/opt/a$b/revere", "/mnt/$x", "/mnt/$x/secret", "revere");
    RTF_ASSERT(unit.find("ExecStart=\"/opt/a$b/revere\" --headless --data-dir \"/mnt/$$x\" --secret-dir \"/mnt/$$x/secret\"\n") != string::npos);
}

void test_service_unit::test_the_appimage_and_the_snap_are_refused()
{
    RTF_ASSERT(service_install_refusal("/usr/local/revere/revere", "", "").empty());

    auto appimage = service_install_refusal("/tmp/.mount_ReverexY12ab/usr/bin/revere", "/tmp/.mount_ReverexY12ab", "");
    RTF_ASSERT(appimage.find("from the AppImage") != string::npos);
    RTF_ASSERT(appimage.find("sudo /usr/local/revere/revere --install-service") != string::npos);
    RTF_ASSERT(!service_install_refusal("/tmp/.mount_ReverexY12ab/usr/bin/revere", "/tmp/.mount_ReverexY12ab/", "").empty());

    auto snap = service_install_refusal("/snap/revere/42/bin/revere", "", "/snap/revere/42");
    RTF_ASSERT(snap.find("from the Snap") != string::npos);
    RTF_ASSERT(snap.find("sudo /usr/local/revere/revere --install-service") != string::npos);
}

void test_service_unit::test_a_program_started_from_an_appimage_or_snap_terminal_isnt_refused()
{
    // APPDIR and SNAP are inherited: a build of Revere started from a terminal the AppImage or the Snap opened has them.
    RTF_ASSERT(service_install_refusal("/usr/local/revere/revere", "/tmp/.mount_ReverexY12ab", "").empty());
    RTF_ASSERT(service_install_refusal("/usr/local/revere/revere", "", "/snap/revere/42").empty());
    // A sibling whose name starts the same is not inside.
    RTF_ASSERT(service_install_refusal("/tmp/.mount_ReverexY12abc/usr/bin/revere", "/tmp/.mount_ReverexY12ab", "").empty());
    RTF_ASSERT(service_install_refusal("/snap/revere/420/bin/revere", "", "/snap/revere/42").empty());
    // Nor is everything inside a variable that's only "/".
    RTF_ASSERT(service_install_refusal("/usr/local/revere/revere", "/", "/").empty());
}

void test_service_unit::test_a_path_is_one_word_for_a_shell()
{
    RTF_ASSERT_EQUAL(shell_quote("/var/lib/revere"), string("/var/lib/revere"));
    RTF_ASSERT_EQUAL(shell_quote("/mnt/my disk"), string("'/mnt/my disk'"));
    RTF_ASSERT_EQUAL(shell_quote("/mnt/it's"), string("'/mnt/it'\\''s'"));
    RTF_ASSERT_EQUAL(shell_quote("/mnt/$HOME;rm"), string("'/mnt/$HOME;rm'"));
}

// The unit's lines, whole.
static vector<string> unit_lines(const string& unit)
{
    vector<string> lines;
    istringstream in(unit);
    string line;
    while(getline(in, line))
        lines.push_back(line);
    return lines;
}

static bool has_line(const string& unit, const string& line)
{
    for(auto& l : unit_lines(unit))
        if(l == line)
            return true;
    return false;
}

// Whether the unit sets this option at all (a comment that names it doesn't count).
static bool sets(const string& unit, const string& option)
{
    for(auto& l : unit_lines(unit))
        if(l.compare(0, option.size() + 1, option + "=") == 0)
            return true;
    return false;
}

void test_service_unit::test_the_unit_keeps_the_service_to_what_it_needs()
{
    auto unit = service_unit_text("/opt/revere/revere", "/var/lib/revere", "/var/lib/revere/secret", "revere", service_places());
    for(auto line : {"NoNewPrivileges=yes", "CapabilityBoundingSet=", "AmbientCapabilities=", "ProtectSystem=full",
                     "PrivateTmp=yes", "ProtectKernelTunables=yes", "ProtectKernelModules=yes",
                     "ProtectKernelLogs=yes", "ProtectControlGroups=yes", "ProtectHostname=yes", "RestrictSUIDSGID=yes",
                     "RestrictNamespaces=yes", "LockPersonality=yes", "SystemCallArchitectures=native",
                     "RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6 AF_NETLINK"})
        RTF_ASSERT(has_line(unit, line));

    // What would stop hardware video decoding, GStreamer's compiled code, or the cameras and the cloud.
    for(auto option : {"PrivateDevices", "ProtectClock", "DeviceAllow", "DevicePolicy", "MemoryDenyWriteExecute",
                       "IPAddressDeny", "PrivateNetwork", "SystemCallFilter"})
        RTF_ASSERT(!sets(unit, option));

    // Each option is in [Service], and the rest of the unit is as it was.
    auto lines = unit_lines(unit);
    size_t service = 0, install = 0, sandbox = 0;
    for(size_t i = 0; i < lines.size(); ++i)
    {
        if(lines[i] == "[Service]") service = i;
        if(lines[i] == "[Install]") install = i;
        if(lines[i] == "NoNewPrivileges=yes") sandbox = i;
    }
    RTF_ASSERT(service > 0 && service < sandbox && sandbox < install);
    RTF_ASSERT(has_line(unit, "ExecStart=/opt/revere/revere --headless --data-dir /var/lib/revere --secret-dir /var/lib/revere/secret"));
    RTF_ASSERT(has_line(unit, "User=revere") && has_line(unit, "Group=revere") && has_line(unit, "WantedBy=multi-user.target"));
    RTF_ASSERT(service_unit_option(unit, "--data-dir") == "/var/lib/revere");
}

void test_service_unit::test_the_data_directory_stays_writable()
{
    // Under ProtectSystem=full a data directory in /usr or /etc would be read-only without this. The - is "if it
    // exists": the secret directory is made on the first run.
    RTF_ASSERT(has_line(service_unit_text("/usr/local/revere/revere", "/usr/local/revere/data", "/etc/revere/secret", "revere", service_places()),
                        "ReadWritePaths=-/usr/local/revere/data -/etc/revere/secret"));

    // A path systemd would split or expand is one quoted word; a $ is itself in a path list, a % is doubled.
    RTF_ASSERT(has_line(service_unit_text("/opt/revere/revere", "/mnt/my disk", "/mnt/my disk/secret", "revere", service_places()),
                        "ReadWritePaths=\"-/mnt/my disk\" \"-/mnt/my disk/secret\""));
    RTF_ASSERT(has_line(service_unit_text("/opt/revere/revere", "/mnt/50%/$x", "/mnt/s", "revere", service_places()),
                        "ReadWritePaths=\"-/mnt/50%%/$x\" -/mnt/s"));
    RTF_ASSERT(has_line(service_unit_text("/opt/revere/revere", "/mnt/a\"b\\c", "/mnt/s", "revere", service_places()),
                        "ReadWritePaths=\"-/mnt/a\\\"b\\\\c\" -/mnt/s"));

    // Still one line each, whatever the paths.
    auto unit = service_unit_text("/opt/my apps/revere", "/mnt/my disk", "/mnt/my disk/secret", "revere", service_places());
    size_t exec = 0, rw = 0;
    for(auto& l : unit_lines(unit))
    {
        exec += l.compare(0, 10, "ExecStart=") == 0;
        rw += l.compare(0, 15, "ReadWritePaths=") == 0;
    }
    RTF_ASSERT(exec == 1 && rw == 1);
}

void test_service_unit::test_a_path_under_a_directory()
{
#ifdef IS_WINDOWS
    // The service file is for systemd, so Linux only; these are Linux paths, which Windows reads another way
    // (no drive: not a full path; \ for /).
    RTF_SKIP("the service file is Linux only, and these are Linux paths");
#else
    RTF_ASSERT(service_path_under("/home", "/home"));
    RTF_ASSERT(service_path_under("/home/", "/home"));
    RTF_ASSERT(service_path_under("/home/me/revere", "/home"));
    RTF_ASSERT(service_path_under("/home/me/../you/data", "/home"));
    RTF_ASSERT(service_path_under("/srv/../home/me", "/home"));
    RTF_ASSERT(service_path_under("/run/user/1000/x", "/run/user"));

    // A name that only starts the same, a parent, and a path that leaves again.
    RTF_ASSERT(!service_path_under("/homestead/data", "/home"));
    RTF_ASSERT(!service_path_under("/", "/home"));
    RTF_ASSERT(!service_path_under("/run", "/run/user"));
    RTF_ASSERT(!service_path_under("/home/../srv/video", "/home"));
    RTF_ASSERT(!service_path_under("/var/lib/revere", "/tmp"));
    RTF_ASSERT(!service_path_under("", "/home") && !service_path_under("/home/me", ""));
#endif
}

void test_service_unit::test_a_tmp_install_is_not_hidden_from_itself()
{
#ifdef IS_WINDOWS
    // The service file is for systemd, so Linux only; these are Linux paths, which Windows reads another way
    // (no drive: not a full path; \ for /).
    RTF_SKIP("the service file is Linux only, and these are Linux paths");
#else
    const string exe = "/opt/revere/revere", data = "/var/lib/revere", secret = "/var/lib/revere/secret";

    // Outside /tmp: PrivateTmp=.
    auto plain = service_unit_text(exe, data, secret, "revere");
    RTF_ASSERT(has_line(plain, "PrivateTmp=yes"));

    // The program, the data or the secret directory in /tmp or /var/tmp: PrivateTmp= would hide it, so it is not set.
    for(auto unit : {service_unit_text("/tmp/revere/revere", data, secret, "revere"),
                     service_unit_text(exe, "/var/tmp/revere", "/var/tmp/revere/secret", "revere"),
                     service_unit_text(exe, data, "/tmp/revere-secret", "revere")})
    {
        RTF_ASSERT(!sets(unit, "PrivateTmp"));
        RTF_ASSERT(has_line(unit, "NoNewPrivileges=yes") && has_line(unit, "ProtectSystem=full"));
    }

    // Names that only look alike are outside.
    auto alike = service_unit_text(exe, "/tmpfiles/video", "/var/tmpx/secret", "revere");
    RTF_ASSERT(has_line(alike, "PrivateTmp=yes"));

    // Given the places, the text follows them and not the paths.
    service_places in_tmp;
    in_tmp.in_tmp = true;
    RTF_ASSERT(!sets(service_unit_text(exe, data, secret, "revere", in_tmp), "PrivateTmp"));
    RTF_ASSERT(service_places_of({exe, data, secret}).in_tmp == false);

    // And the installer says it left it out.
    RTF_ASSERT(service_sandbox_notes(service_places()).empty());
    RTF_ASSERT(service_sandbox_notes(in_tmp).find("/tmp") != string::npos);
    RTF_ASSERT(service_sandbox_notes(in_tmp).back() == '\n');
#endif
}

void test_service_unit::test_a_unit_never_hides_home_directories()
{
    // Recordings are often kept on a disk mounted in a home directory, or in a folder there: whatever the places,
    // the unit never sets ProtectHome=.
    const string exe = "/opt/revere/revere", data = "/var/lib/revere", secret = "/var/lib/revere/secret";
    service_places in_tmp;
    in_tmp.in_tmp = true;
    for(auto unit : {service_unit_text(exe, data, secret, "revere"),
                     service_unit_text("/home/me/revere/revere", "/home/me/recordings", "/home/me/recordings/secret", "revere"),
                     service_unit_text(exe, data, "/root/revere-secret", "revere"),
                     service_unit_text(exe, "/run/user/1000/revere", secret, "revere"),
                     service_unit_text(exe, "/tmp/revere", secret, "revere"),
                     service_unit_text(exe, data, secret, "revere", service_places()),
                     service_unit_text(exe, data, secret, "revere", in_tmp)})
    {
        RTF_ASSERT(!sets(unit, "ProtectHome"));
        RTF_ASSERT(unit.find("ProtectHome=yes") == string::npos && unit.find("ProtectHome=read-only") == string::npos &&
                   unit.find("ProtectHome=tmpfs") == string::npos);
    }
}

void test_service_unit::test_a_link_into_tmp_counts()
{
#ifndef _WIN32
    // A data directory reached through a link that leads into /var/tmp.
    namespace fs = std::filesystem;
    std::error_code ec;
    auto dir = fs::current_path() / "revere_ut_service_link";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    fs::create_directory_symlink("/var/tmp", dir / "video", ec);
    if(ec)
    {
        fs::remove_all(dir, ec);
        return;   // no links here
    }
    auto followed = service_paths_with_links_followed({(dir / "video" / "recordings").string()});
    auto places = service_places_of({(dir / "video" / "recordings").string()});
    // On a Mac /var is a link itself, to /private/var.
    const auto expected = (fs::canonical("/var/tmp") / "recordings").string();
    fs::remove_all(dir, ec);

    RTF_ASSERT(followed.size() == 2 && followed[1] == expected);
    RTF_ASSERT(places.in_tmp);

    // One that exists nowhere is kept as written.
    auto none = service_paths_with_links_followed({"/no-such-dir-for-revere-ut/x"});
    RTF_ASSERT(none.size() == 1 && none[0] == "/no-such-dir-for-revere-ut/x");
#endif
}
