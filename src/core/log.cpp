#include "core/log.h"

#include "core/paths.h"
#include "core/text.h"

namespace tidy {
namespace {

std::string_view LevelName(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO ";
    case LogLevel::Warn:
        return "WARN ";
    case LogLevel::Error:
        return "ERROR";
    }
    return "?    ";
}

SYSTEMTIME LocalNow() {
    FILETIME utc{};
    GetSystemTimePreciseAsFileTime(&utc);
    SYSTEMTIME utcParts{};
    SYSTEMTIME local{};
    if (!FileTimeToSystemTime(&utc, &utcParts) ||
        !SystemTimeToTzSpecificLocalTime(nullptr, &utcParts, &local)) {
        return utcParts;
    }
    return local;
}

// "2026-12-16 20:15:03.123 INFO  [tag] message\r\n"
void AppendLine(std::string& out, const SYSTEMTIME& t, LogLevel level, std::wstring_view tag,
                std::wstring_view message) {
    AppendDecimal(out, t.wYear, 4);
    out.push_back('-');
    AppendDecimal(out, t.wMonth, 2);
    out.push_back('-');
    AppendDecimal(out, t.wDay, 2);
    out.push_back(' ');
    AppendDecimal(out, t.wHour, 2);
    out.push_back(':');
    AppendDecimal(out, t.wMinute, 2);
    out.push_back(':');
    AppendDecimal(out, t.wSecond, 2);
    out.push_back('.');
    AppendDecimal(out, t.wMilliseconds, 3);
    out.push_back(' ');
    out.append(LevelName(level));
    out.push_back(' ');
    if (!tag.empty()) {
        out.push_back('[');
        AppendUtf8(out, tag);
        out.append("] ");
    }
    const std::size_t messageStart = out.size();
    AppendUtf8(out, message);
    // One entry per line, always. CR and LF bytes never occur inside a UTF-8
    // multi-byte sequence, so replacing them byte-wise is safe.
    for (std::size_t i = messageStart; i < out.size(); ++i) {
        if (out[i] == '\r' || out[i] == '\n') {
            out[i] = ' ';
        }
    }
    out.append("\r\n");
}

} // namespace

Logger::Logger() {
    pending_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); // auto-reset, initially clear
}

Logger::~Logger() {
    Close();
    if (pending_ != nullptr) {
        CloseHandle(pending_);
    }
}

unsigned long Logger::Open(std::wstring_view path, std::uint64_t maxBytes) {
    AcquireSRWLockExclusive(&ioLock_);
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    path_.assign(path);
    rotatedPath_ = path_ + L".1";
    maxBytes_ = maxBytes != 0 ? maxBytes : kDefaultMaxBytes;
    const unsigned long error = OpenFileLocked();
    ReleaseSRWLockExclusive(&ioLock_);
    return error;
}

void Logger::Close() {
    Flush();
    AcquireSRWLockExclusive(&ioLock_);
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    path_.clear();
    ReleaseSRWLockExclusive(&ioLock_);
}

void Logger::Write(LogLevel level, std::wstring_view tag, std::wstring_view message) {
    if (!Enabled(level)) {
        return;
    }
    const SYSTEMTIME now = LocalNow();

    AcquireSRWLockExclusive(&queueLock_);
    if (queue_.size() >= kMaxQueuedBytes) {
        ++droppedPending_;
        ++droppedTotal_;
        ReleaseSRWLockExclusive(&queueLock_);
        return;
    }
    const bool wasEmpty = queue_.empty();
    AppendLine(queue_, now, level, tag, message);
    ReleaseSRWLockExclusive(&queueLock_);

    // Signal only on the empty -> non-empty transition. Flush() empties the
    // queue under the same lock, so a line can never be queued without a
    // matching wake-up.
    if (wasEmpty) {
        SetEvent(pending_);
    }
}

void Logger::Flush() {
    AcquireSRWLockExclusive(&ioLock_);
    if (path_.empty()) {
        // Not opened yet (or already closed): keep lines queued.
        ReleaseSRWLockExclusive(&ioLock_);
        return;
    }

    AcquireSRWLockExclusive(&queueLock_);
    writing_.swap(queue_);
    const std::uint64_t dropped = droppedPending_;
    droppedPending_ = 0;
    ReleaseSRWLockExclusive(&queueLock_);

    if (dropped != 0) {
        std::wstring note = L"log queue was full; ";
        AppendDecimal(note, dropped);
        note += L" line(s) dropped";
        AppendLine(writing_, LocalNow(), LogLevel::Warn, L"log", note);
    }
    if (!writing_.empty()) {
        if (file_ == INVALID_HANDLE_VALUE) {
            OpenFileLocked(); // retry, e.g. after a failed rotation
        }
        if (file_ != INVALID_HANDLE_VALUE && size_ > 0 && size_ + writing_.size() > maxBytes_) {
            RotateLocked();
        }
        WriteLocked(writing_);
        writing_.clear(); // keeps the capacity for the next flush
    }
    ReleaseSRWLockExclusive(&ioLock_);
}

std::uint64_t Logger::DroppedLines() const {
    AcquireSRWLockShared(&queueLock_);
    const std::uint64_t total = droppedTotal_;
    ReleaseSRWLockShared(&queueLock_);
    return total;
}

unsigned long Logger::OpenFileLocked() {
    // FILE_APPEND_DATA without FILE_WRITE_DATA: every write lands at the
    // current end of file. Readers may open the log while Tidy runs
    // (FILE_SHARE_READ), and it may be deleted or renamed (FILE_SHARE_DELETE).
    file_ = CreateFileW(path_.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
        size_ = 0;
        return GetLastError();
    }
    UseNormalIoPriority(file_);
    LARGE_INTEGER size{};
    size_ = GetFileSizeEx(file_, &size) ? static_cast<std::uint64_t>(size.QuadPart) : 0;
    return ERROR_SUCCESS;
}

void Logger::RotateLocked() {
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
    // Replacing <path>.1 is intended: it is Tidy's own previous log, never a
    // user file. If the rename fails (for example, another program holds the
    // file without FILE_SHARE_DELETE), Tidy keeps appending to the current
    // file and tries again on the next flush.
    MoveFileExW(path_.c_str(), rotatedPath_.c_str(), MOVEFILE_REPLACE_EXISTING);
    OpenFileLocked();
}

void Logger::WriteLocked(const std::string& bytes) {
    if (file_ == INVALID_HANDLE_VALUE) {
        return; // nowhere to write; the lines are discarded
    }
    constexpr DWORD kMaxChunk = 0x40000000; // WriteFile takes a DWORD length
    const char* data = bytes.data();
    std::size_t remaining = bytes.size();
    while (remaining > 0) {
        const DWORD chunk = remaining > kMaxChunk ? kMaxChunk : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!WriteFile(file_, data, chunk, &written, nullptr) || written == 0) {
            return; // disk full or similar: drop the rest rather than retry forever
        }
        data += written;
        remaining -= written;
        size_ += written;
    }
}

Logger& AppLog() {
    static Logger instance;
    return instance;
}

} // namespace tidy
