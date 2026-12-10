#include "test_service_access.h"
#include "service_access.h"
#include <map>
#include <string>

using namespace revere;
using namespace std;

REGISTER_TEST_FIXTURE(test_service_access);

namespace
{

const uint32_t ROOT = 0, ALICE = 1000, REVERE = 999, ALICE_GROUP = 1000, REVERE_GROUP = 999, MEDIA = 1500;

path_entry dir(uint32_t mode, uint32_t uid, uint32_t gid, const string& owner)
{
    path_entry e; e.exists = true; e.is_dir = true; e.mode = mode; e.uid = uid; e.gid = gid; e.owner = owner; return e;
}
path_entry file(uint32_t mode, uint32_t uid, uint32_t gid, const string& owner)
{
    auto e = dir(mode, uid, gid, owner); e.is_dir = false; return e;
}

// An Ubuntu 24.04 machine: homes 0750, the service's own folders 0700.
map<string, path_entry> machine()
{
    return {
        {"/", dir(0755, ROOT, 0, "root")},
        {"/var", dir(0755, ROOT, 0, "root")},
        {"/var/lib", dir(0755, ROOT, 0, "root")},
        {"/var/lib/revere", dir(0700, REVERE, REVERE_GROUP, "revere")},
        {"/var/lib/revere/secret", dir(0755, REVERE, REVERE_GROUP, "revere")},
        {"/srv", dir(0755, ROOT, 0, "root")},
        {"/srv/video", dir(0700, REVERE, REVERE_GROUP, "revere")},
        {"/home", dir(0755, ROOT, 0, "root")},
        {"/home/alice", dir(0750, ALICE, ALICE_GROUP, "alice")},
        {"/home/alice/revere-data", dir(0700, REVERE, REVERE_GROUP, "revere")},
        {"/home/alice/revere", dir(0755, ALICE, ALICE_GROUP, "alice")},
        {"/home/alice/revere/revere", file(0755, ALICE, ALICE_GROUP, "alice")},
        {"/opt", dir(0755, ROOT, 0, "root")},
        {"/opt/revere", dir(0755, ROOT, 0, "root")},
        {"/opt/revere/revere", file(0755, ROOT, 0, "root")},
        {"/opt/revere/notes.txt", file(0644, ROOT, 0, "root")},
        {"/mnt", dir(0755, ROOT, 0, "root")},
        {"/mnt/disk", dir(0775, ROOT, MEDIA, "root")},
        {"/etc", dir(0755, ROOT, 0, "root")},
    };
}

function<path_entry(const string&)> stat_in(const map<string, path_entry>& m)
{
    return [m](const string& p) { auto it = m.find(p); return it == m.end() ? path_entry() : it->second; };
}

service_identity service_user()
{
    service_identity who; who.name = "revere"; who.uid = REVERE; who.gid = REVERE_GROUP; return who;
}

const unsigned RWX = want_read | want_write | want_search;

}

void test_service_access::test_the_mode_bits_that_apply()
{
    auto who = service_user();
    // The owner's bits, even when the group's or everyone's would say more.
    RTF_ASSERT(service_may(dir(0700, REVERE, 0, "revere"), who, RWX));
    RTF_ASSERT(!service_may(dir(0077, REVERE, REVERE_GROUP, "revere"), who, want_search));
    // The group's, for its own group or a supplementary one.
    RTF_ASSERT(service_may(dir(0750, ALICE, REVERE_GROUP, "alice"), who, want_read | want_search));
    RTF_ASSERT(!service_may(dir(0750, ALICE, REVERE_GROUP, "alice"), who, want_write));
    RTF_ASSERT(!service_may(dir(0750, ALICE, MEDIA, "alice"), who, want_search));
    who.groups = {MEDIA};
    RTF_ASSERT(service_may(dir(0750, ALICE, MEDIA, "alice"), who, want_search));
    // Everyone's, otherwise; and the group's don't count for someone not in it.
    RTF_ASSERT(service_may(dir(0751, ALICE, ALICE_GROUP, "alice"), who, want_search));
    RTF_ASSERT(!service_may(dir(0770, ALICE, ALICE_GROUP, "alice"), who, want_search));
    // Every bit asked for, not just one.
    RTF_ASSERT(!service_may(dir(0705, ALICE, ALICE_GROUP, "alice"), who, RWX));
    RTF_ASSERT(service_may(dir(0707, ALICE, ALICE_GROUP, "alice"), who, RWX));
}

void test_service_access::test_the_default_data_folder_is_reached()
{
    auto st = stat_in(machine());
    RTF_ASSERT_EQUAL(service_access_blocker("/var/lib/revere", RWX, service_user(), st), string());
    RTF_ASSERT_EQUAL(service_access_blocker("/var/lib/revere/secret", RWX, service_user(), st), string());
    RTF_ASSERT_EQUAL(service_access_blocker("/srv/video", RWX, service_user(), st), string());
}

void test_service_access::test_a_home_folder_closed_to_others_blocks_it()
{
    // Its own folder is the service's, but the home above it is 0750: the way through is shut.
    auto st = stat_in(machine());
    RTF_ASSERT_EQUAL(service_access_blocker("/home/alice/revere-data", RWX, service_user(), st),
                     string("it can't pass through /home/alice (owner alice, mode 0750)"));
    // A folder the service doesn't own, that it can reach: it can't write in it.
    RTF_ASSERT_EQUAL(service_access_blocker("/opt/revere", RWX, service_user(), st),
                     string("it can't write in /opt/revere (owner root, mode 0755)"));
}

void test_service_access::test_a_home_folder_open_to_others_or_its_group_lets_it_through()
{
    auto m = machine();
    m["/home/alice"].mode = 0751;
    RTF_ASSERT_EQUAL(service_access_blocker("/home/alice/revere-data", RWX, service_user(), stat_in(m)), string());

    m = machine();
    auto who = service_user();
    who.groups = {ALICE_GROUP};
    RTF_ASSERT_EQUAL(service_access_blocker("/home/alice/revere-data", RWX, who, stat_in(m)), string());
}

void test_service_access::test_a_missing_folder_is_judged_by_the_one_above()
{
    auto st = stat_in(machine());
    // The secret folder isn't made yet: the service makes it in its data folder, which it owns.
    RTF_ASSERT_EQUAL(service_access_blocker("/srv/video/secret", RWX, service_user(), st), string());
    // Several levels missing: the deepest one there decides.
    RTF_ASSERT_EQUAL(service_access_blocker("/srv/video/a/b/c", RWX, service_user(), st), string());
    // One it can't make: /etc is root's.
    RTF_ASSERT_EQUAL(service_access_blocker("/etc/revere/secret", RWX, service_user(), st),
                     string("it can't make /etc/revere in /etc (owner root, mode 0755)"));
    // A group-writable disk the service is in, or not in.
    RTF_ASSERT_EQUAL(service_access_blocker("/mnt/disk/revere", RWX, service_user(), st),
                     string("it can't make /mnt/disk/revere in /mnt/disk (owner root, mode 0775)"));
    auto who = service_user();
    who.groups = {MEDIA};
    RTF_ASSERT_EQUAL(service_access_blocker("/mnt/disk/revere", RWX, who, st), string());
    // Missing under a home it can't pass: the home is the reason, not the missing folder.
    RTF_ASSERT_EQUAL(service_access_blocker("/home/alice/new/data", RWX, service_user(), st),
                     string("it can't pass through /home/alice (owner alice, mode 0750)"));
}

void test_service_access::test_the_program_must_be_runnable()
{
    auto st = stat_in(machine());
    RTF_ASSERT_EQUAL(service_access_blocker("/opt/revere/revere", want_search, service_user(), st), string());
    RTF_ASSERT_EQUAL(service_access_blocker("/opt/revere", want_read | want_search, service_user(), st), string());
    RTF_ASSERT_EQUAL(service_access_blocker("/home/alice/revere/revere", want_search, service_user(), st),
                     string("it can't pass through /home/alice (owner alice, mode 0750)"));
    RTF_ASSERT_EQUAL(service_access_blocker("/opt/revere/notes.txt", want_search, service_user(), st),
                     string("it can't run /opt/revere/notes.txt (owner root, mode 0644)"));
}

void test_service_access::test_a_file_on_the_way_is_no_folder()
{
    auto st = stat_in(machine());
    RTF_ASSERT_EQUAL(service_access_blocker("/opt/revere/revere/data", RWX, service_user(), st),
                     string("/opt/revere/revere isn't a folder"));
}

void test_service_access::test_the_path_is_read_as_written()
{
    auto st = stat_in(machine());
    // Doubled and trailing slashes, "." and "..": the same places.
    RTF_ASSERT_EQUAL(service_access_blocker("//srv///video/", RWX, service_user(), st), string());
    RTF_ASSERT_EQUAL(service_access_blocker("/srv/./video", RWX, service_user(), st), string());
    RTF_ASSERT_EQUAL(service_access_blocker("/opt/../home/alice/revere-data", RWX, service_user(), st),
                     string("it can't pass through /home/alice (owner alice, mode 0750)"));
    // An owner with no name is named by number.
    auto m = machine();
    m["/home/alice"].owner = "";
    RTF_ASSERT_EQUAL(service_access_blocker("/home/alice/revere-data", RWX, service_user(), stat_in(m)),
                     string("it can't pass through /home/alice (owner uid 1000, mode 0750)"));
}

void test_service_access::test_what_the_installer_says()
{
    auto s = service_access_refusal("data folder", "/home/alice/revere-data",
                                    "it can't pass through /home/alice (owner alice, mode 0750)", "revere");
    RTF_ASSERT_EQUAL(s, string(
        "The service runs as user 'revere', which can't use the data folder /home/alice/revere-data: "
        "it can't pass through /home/alice (owner alice, mode 0750).\n"
        "Choose another folder: the default (leave out --data-dir), or one under /srv or /mnt. "
        "A folder inside someone's home usually can't be reached by a service.\n"
        "The service was not installed.\n"));
    s = service_access_refusal("secret folder", "/home/alice/s", "x", "revere");
    RTF_ASSERT(s.find("leave out --secret-dir") != string::npos);
    s = service_access_refusal("program", "/home/alice/revere/revere", "x", "revere");
    RTF_ASSERT(s.find("under /opt") != string::npos);
    RTF_ASSERT(s.find("leave out") == string::npos);
    // Nothing in the mode bits explains it.
    s = service_access_refusal("data folder", "/srv/video", "", "revere");
    RTF_ASSERT(s.find("though its permissions would allow it") != string::npos);
}
