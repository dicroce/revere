#include "test_scope_end.h"
#include "scope_end.h"
#include <stdexcept>
#include <string>
#include <vector>

using namespace revere;
using namespace std;

REGISTER_TEST_FIXTURE(test_scope_end);

namespace
{

// A worker, as main() has them: it says when it is destroyed.
struct worker
{
    vector<string>& log;
    string name;
    worker(vector<string>& log, const string& name) : log(log), name(name) {}
    ~worker() { log.push_back(name + " gone"); }
};

}

void test_scope_end::test_runs_where_it_stands()
{
    vector<string> log;
    {
        bool stopped = false;
        // As main() declares them: the last steps first, so they run after every worker is gone, and a line on
        // either side of each worker.
        scope_end last(stopped, [&]() { log.push_back("last steps"); });
        worker agent(log, "agent");
        scope_end before_agent(stopped, [&]() { log.push_back("devices are gone"); });
        worker devices(log, "devices");
        scope_end before_devices(stopped, [&]() { log.push_back("keeper is gone"); });
        worker keeper(log, "keeper");
        scope_end before_keeper(stopped, [&]() { log.push_back("freeing keeper"); });

        RTF_ASSERT(log.empty());
        stopped = true;   // armed by the time the scope is left, not when declared
    }
    const vector<string> expected = {"freeing keeper", "keeper gone", "keeper is gone", "devices gone", "devices are gone", "agent gone", "last steps"};
    RTF_ASSERT(log == expected);
}

void test_scope_end::test_only_when_armed()
{
    // A way out that didn't stop cleanly (an early return) runs none of them.
    vector<string> log;
    {
        bool stopped = false;
        scope_end last(stopped, [&]() { log.push_back("last steps"); });
        worker keeper(log, "keeper");
    }
    const vector<string> expected = {"keeper gone"};
    RTF_ASSERT(log == expected);

    // No step at all is nothing to run.
    {
        bool stopped = true;
        scope_end none(stopped, nullptr);
    }
}

void test_scope_end::test_a_throwing_step_stays_in()
{
    vector<string> log;
    {
        bool stopped = true;
        scope_end last(stopped, [&]() { log.push_back("last steps"); });
        scope_end throws(stopped, [&]() { log.push_back("throws"); throw runtime_error("no"); });
    }
    // The step that threw did not stop the one after it.
    const vector<string> expected = {"throws", "last steps"};
    RTF_ASSERT(log == expected);
}
