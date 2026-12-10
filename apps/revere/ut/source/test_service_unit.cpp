#include "test_service_unit.h"
#include "service_unit.h"
#include <string>
#include <vector>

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
    RTF_ASSERT_EQUAL(absolute_service_path("recordings", "/home/someone"), string("/home/someone/recordings"));
    RTF_ASSERT_EQUAL(absolute_service_path("./recordings/", "/home/someone"), string("/home/someone/recordings"));
    RTF_ASSERT_EQUAL(absolute_service_path("../shared/revere", "/home/someone"), string("/home/shared/revere"));
    RTF_ASSERT_EQUAL(absolute_service_path("/mnt/storage/revere/", "/home/someone"), string("/mnt/storage/revere"));
    RTF_ASSERT_EQUAL(absolute_service_path("/mnt//storage/./revere", "/home/someone"), string("/mnt/storage/revere"));
    RTF_ASSERT_EQUAL(absolute_service_path("/", "/home/someone"), string("/"));
    RTF_ASSERT_EQUAL(absolute_service_path("my disk", "/mnt"), string("/mnt/my disk"));
    RTF_ASSERT(absolute_service_path("", "/home/someone").empty());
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
