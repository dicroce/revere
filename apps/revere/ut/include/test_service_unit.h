#include "framework.h"

class test_service_unit : public test_fixture
{
public:
    RTF_FIXTURE(test_service_unit);
      TEST(test_service_unit::test_a_plain_path_is_written_as_it_is);
      TEST(test_service_unit::test_a_path_systemd_would_split_or_expand_is_quoted);
      TEST(test_service_unit::test_a_path_with_a_line_break_is_refused);
      TEST(test_service_unit::test_caches_go_in_the_data_directory);
      TEST(test_service_unit::test_the_unit_gives_back_the_paths_it_was_written_with);
      TEST(test_service_unit::test_an_older_unit_with_bare_paths_is_read);
      TEST(test_service_unit::test_a_unit_without_the_option_gives_nothing);
      TEST(test_service_unit::test_a_relative_path_is_made_absolute);
      TEST(test_service_unit::test_the_program_keeps_its_dollar);
      TEST(test_service_unit::test_the_appimage_and_the_snap_are_refused);
      TEST(test_service_unit::test_a_program_started_from_an_appimage_or_snap_terminal_isnt_refused);
      TEST(test_service_unit::test_a_path_is_one_word_for_a_shell);
      TEST(test_service_unit::test_the_unit_keeps_the_service_to_what_it_needs);
      TEST(test_service_unit::test_the_data_directory_stays_writable);
      TEST(test_service_unit::test_a_path_under_a_directory);
      TEST(test_service_unit::test_a_tmp_install_is_not_hidden_from_itself);
      TEST(test_service_unit::test_a_link_into_tmp_counts);
      TEST(test_service_unit::test_a_unit_never_hides_home_directories);
    RTF_FIXTURE_END();

    virtual ~test_service_unit() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_plain_path_is_written_as_it_is();
    void test_a_path_systemd_would_split_or_expand_is_quoted();
    void test_a_path_with_a_line_break_is_refused();
    void test_caches_go_in_the_data_directory();
    void test_the_unit_gives_back_the_paths_it_was_written_with();
    void test_an_older_unit_with_bare_paths_is_read();
    void test_a_unit_without_the_option_gives_nothing();
    void test_a_relative_path_is_made_absolute();
    void test_the_program_keeps_its_dollar();
    void test_the_appimage_and_the_snap_are_refused();
    void test_a_program_started_from_an_appimage_or_snap_terminal_isnt_refused();
    void test_a_path_is_one_word_for_a_shell();
    void test_the_unit_keeps_the_service_to_what_it_needs();
    void test_the_data_directory_stays_writable();
    void test_a_path_under_a_directory();
    void test_a_tmp_install_is_not_hidden_from_itself();
    void test_a_link_into_tmp_counts();
    void test_a_unit_never_hides_home_directories();
};
