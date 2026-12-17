#include "check.h"

#include "core/event_queue.h"

#include <string>
#include <vector>

using tidy::EventKind;
using tidy::EventQueue;
using tidy::RawEvent;

namespace {

struct Seen {
    std::uint32_t folderId;
    EventKind kind;
    std::uint32_t detail;
    std::uint64_t qpc;
    std::wstring path;
};

std::vector<Seen> DrainAll(EventQueue& queue) {
    std::vector<Seen> seen;
    queue.Drain([&](const RawEvent& e) {
        seen.push_back(Seen{e.folderId, e.kind, e.detail, e.qpcTicks, std::wstring(e.path)});
    });
    return seen;
}

} // namespace

TIDY_TEST(EventQueue_DeliversRecordsInOrderWithFullPaths) {
    EventQueue queue;
    queue.Push(7, EventKind::Candidate, 0, 0x123456789ABCull, L"C:\\Down", L"a.pdf");
    queue.Push(7, EventKind::Candidate, 0, 2, L"C:\\Down", L"sub\\b.png");
    queue.Push(9, EventKind::FolderFailed, 5, 3, L"C:\\Gone", L"");
    const auto seen = DrainAll(queue);
    REQUIRE(seen.size() == 3);
    CHECK(seen[0].folderId == 7 && seen[0].path == L"C:\\Down\\a.pdf");
    CHECK(seen[0].qpc == 0x123456789ABCull);
    CHECK(seen[1].path == L"C:\\Down\\sub\\b.png");
    CHECK(seen[2].kind == EventKind::FolderFailed && seen[2].detail == 5);
    CHECK(seen[2].path == L"C:\\Gone");
    CHECK(DrainAll(queue).empty());
}

TIDY_TEST(EventQueue_CarriesFileInfo) {
    EventQueue queue;
    tidy::EventInfo info;
    info.valid = true;
    info.size = 0x1234567890ull;
    info.lastWrite = 0x01DB2C3D4E5F6071ull;
    info.attributes = FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY;
    queue.Push(2, EventKind::Candidate, 0, 5, L"C:\\Down", L"with-info.bin", info);
    queue.Push(2, EventKind::Candidate, 0, 6, L"C:\\Down", L"without-info.bin");
    std::vector<tidy::EventInfo> infos;
    queue.Drain([&](const RawEvent& e) { infos.push_back(e.info); });
    REQUIRE(infos.size() == 2);
    CHECK(infos[0].valid && infos[0].size == info.size && infos[0].lastWrite == info.lastWrite);
    CHECK(infos[0].attributes == info.attributes);
    CHECK(!infos[1].valid);
}

TIDY_TEST(EventQueue_SignalsOnlyOnEmptyToNonEmpty) {
    EventQueue queue;
    CHECK(WaitForSingleObject(queue.ReadyEvent(), 0) == WAIT_TIMEOUT);
    queue.Push(1, EventKind::Candidate, 0, 0, L"C:\\a", L"x");
    queue.Push(1, EventKind::Candidate, 0, 0, L"C:\\a", L"y");
    CHECK(WaitForSingleObject(queue.ReadyEvent(), 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(queue.ReadyEvent(), 0) == WAIT_TIMEOUT);
    CHECK(DrainAll(queue).size() == 2);
    queue.Push(1, EventKind::Candidate, 0, 0, L"C:\\a", L"z");
    CHECK(WaitForSingleObject(queue.ReadyEvent(), 0) == WAIT_OBJECT_0);
}

TIDY_TEST(EventQueue_FullQueueTurnsIntoOneOverflowPerFolder) {
    EventQueue queue(200); // tiny: a few records only
    for (int i = 0; i < 50; ++i) {
        queue.Push(3, EventKind::Candidate, 0, 0, L"C:\\Downloads", L"file-name.bin");
        queue.Push(4, EventKind::Candidate, 0, 0, L"C:\\Other", L"file-name.bin");
    }
    CHECK(queue.DroppedEvents() > 0);
    const auto seen = DrainAll(queue);
    int overflow3 = 0;
    int overflow4 = 0;
    int candidates = 0;
    for (const Seen& s : seen) {
        if (s.kind == EventKind::Overflow) {
            overflow3 += s.folderId == 3 ? 1 : 0;
            overflow4 += s.folderId == 4 ? 1 : 0;
        } else {
            ++candidates;
        }
    }
    CHECK(overflow3 == 1);
    CHECK(overflow4 == 1);
    CHECK(candidates > 0 && candidates < 100);
    // After a drain there is room again.
    queue.Push(3, EventKind::Candidate, 0, 0, L"C:\\Downloads", L"again");
    CHECK(DrainAll(queue).size() == 1);
}
