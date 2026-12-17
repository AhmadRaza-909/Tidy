#include "check.h"

#include "core/pending.h"

#include <vector>

using tidy::PendingFile;
using tidy::PendingSet;

TIDY_TEST(Pending_CoalescesEventsAndRestartsTheQuietPeriod) {
    PendingSet set;
    set.Touch(L"C:\\D\\a.pdf", 1, 1000, 1500, 11);
    set.Touch(L"C:\\D\\a.pdf", 1, 1400, 1500, 22);
    set.Touch(L"c:\\d\\A.PDF", 1, 1900, 1500, 33); // same file, other spelling
    CHECK(set.Size() == 1);
    CHECK(set.NextDueMs() == 3400);

    std::vector<PendingFile> due;
    set.TakeDue(3399, due);
    CHECK(due.empty());
    set.TakeDue(3400, due);
    REQUIRE(due.size() == 1);
    CHECK(due[0].events == 3);
    CHECK(due[0].firstEventQpc == 11);
    CHECK(due[0].lastEventQpc == 33);
    CHECK(set.Size() == 0);
    CHECK(set.NextDueMs() == PendingSet::kNever);
}

TIDY_TEST(Pending_TakeDueReturnsEarliestFirst) {
    PendingSet set;
    set.Touch(L"C:\\D\\late", 1, 300, 100, 0);
    set.Touch(L"C:\\D\\early", 1, 100, 100, 0);
    set.Touch(L"C:\\D\\middle", 1, 200, 100, 0);
    set.Touch(L"C:\\D\\future", 1, 900, 100, 0);
    std::vector<PendingFile> due;
    set.TakeDue(500, due);
    REQUIRE(due.size() == 3);
    CHECK(due[0].path == L"C:\\D\\early");
    CHECK(due[1].path == L"C:\\D\\middle");
    CHECK(due[2].path == L"C:\\D\\late");
    CHECK(set.Size() == 1);
}

TIDY_TEST(Pending_RescheduleKeepsNewerEvents) {
    PendingSet set;
    set.Touch(L"C:\\D\\a", 1, 0, 100, 0);
    std::vector<PendingFile> due;
    set.TakeDue(100, due);
    REQUIRE(due.size() == 1);
    PendingFile file = due[0];
    file.attempts = 2;
    set.Reschedule(std::move(file), 5000);
    CHECK(set.NextDueMs() == 5000);
    CHECK(set.Find(L"C:\\D\\a")->attempts == 2);

    // A new event resets the backoff and wins over a later Reschedule.
    set.Touch(L"C:\\D\\a", 1, 200, 100, 0);
    CHECK(set.Find(L"C:\\D\\a")->attempts == 0);
    CHECK(set.NextDueMs() == 300);
    PendingFile stale = due[0];
    set.Reschedule(std::move(stale), 9000);
    CHECK(set.NextDueMs() == 300);
}

TIDY_TEST(Pending_RemoveFolderDropsOnlyThatFolder) {
    PendingSet set;
    set.Touch(L"C:\\A\\1", 1, 0, 10, 0);
    set.Touch(L"C:\\B\\2", 2, 0, 10, 0);
    set.RemoveFolder(1);
    CHECK(set.Size() == 1);
    CHECK(set.Find(L"C:\\B\\2") != nullptr);
}
