#include "core/source_info.h"

#include "core/json.h"
#include "core/path.h"
#include "core/text.h"
#include "core/win.h"

#include <algorithm>

namespace tidy {
namespace {

std::wstring_view Trim(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r')) {
        s.remove_suffix(1);
    }
    return s;
}

} // namespace

ZoneInfo ParseZoneIdentifier(std::wstring_view text) {
    ZoneInfo info;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) {
            end = text.size();
        }
        const std::wstring_view line = Trim(text.substr(start, end - start));
        const std::size_t eq = line.find(L'=');
        if (eq != std::wstring_view::npos) {
            const std::wstring_view key = Trim(line.substr(0, eq));
            const std::wstring_view value = Trim(line.substr(eq + 1));
            if (EqualsIgnoreCase(key, L"ZoneId")) {
                info.zoneId = 0;
                for (const wchar_t c : value) {
                    if (c < L'0' || c > L'9') {
                        break;
                    }
                    info.zoneId = info.zoneId * 10 + (c - L'0');
                }
            } else if (EqualsIgnoreCase(key, L"HostUrl")) {
                info.hostUrl.assign(value);
            } else if (EqualsIgnoreCase(key, L"ReferrerUrl")) {
                info.referrerUrl.assign(value);
            }
        }
        start = end + 1;
    }
    return info;
}

bool ReadZoneIdentifier(const std::wstring& path, ZoneInfo& out) {
    // An alternate data stream is addressed as "file:stream".
    const std::wstring stream = ToExtendedPath(path) + L":Zone.Identifier";
    const HANDLE file = CreateFileW(stream.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    char buffer[8192];
    DWORD read = 0;
    const BOOL ok = ReadFile(file, buffer, static_cast<DWORD>(sizeof(buffer)), &read, nullptr);
    CloseHandle(file);
    if (!ok) {
        return false;
    }
    std::wstring text;
    if (read >= 2 && static_cast<unsigned char>(buffer[0]) == 0xFF &&
        static_cast<unsigned char>(buffer[1]) == 0xFE) {
        // UTF-16 LE with BOM (some tools write it that way).
        for (DWORD i = 2; i + 1 < read; i += 2) {
            text.push_back(static_cast<wchar_t>(static_cast<unsigned char>(buffer[i]) |
                                                (static_cast<unsigned char>(buffer[i + 1]) << 8)));
        }
    } else {
        text = json::Utf8ToWide(std::string_view(buffer, read));
    }
    out = ParseZoneIdentifier(text);
    return true;
}

std::wstring DomainFromUrl(std::wstring_view url) {
    url = Trim(url);
    std::size_t start = 0;
    if (url.size() > 7 && EqualsIgnoreCase(url.substr(0, 7), L"http://")) {
        start = 7;
    } else if (url.size() > 8 && EqualsIgnoreCase(url.substr(0, 8), L"https://")) {
        start = 8;
    } else {
        return {};
    }
    std::wstring_view host = url.substr(start);
    host = host.substr(0, std::min(host.find_first_of(L"/?#"), host.size()));
    if (const std::size_t at = host.rfind(L'@'); at != std::wstring_view::npos) {
        host.remove_prefix(at + 1);
    }
    if (!host.empty() && host.front() == L'[') {
        const std::size_t close = host.find(L']');
        host = host.substr(0, close == std::wstring_view::npos ? host.size() : close + 1);
    } else if (const std::size_t colon = host.find(L':'); colon != std::wstring_view::npos) {
        host = host.substr(0, colon);
    }
    while (!host.empty() && host.back() == L'.') {
        host.remove_suffix(1);
    }
    return ToLowerInvariant(host);
}

void ZoneLookup::Load() {
    if (loaded_) {
        return;
    }
    loaded_ = true;
    ZoneInfo info;
    if (!ReadZoneIdentifier(path_, info)) {
        return;
    }
    const std::wstring referrer = DomainFromUrl(info.referrerUrl);
    const std::wstring host = DomainFromUrl(info.hostUrl);
    if (!referrer.empty()) {
        domains_.push_back(referrer);
    }
    if (!host.empty() && host != referrer) {
        domains_.push_back(host);
    }
    primary_ = !referrer.empty() ? referrer : host;
}

const std::vector<std::wstring>& ZoneLookup::Domains() {
    Load();
    return domains_;
}

std::wstring ZoneLookup::PrimaryDomain() {
    Load();
    return primary_;
}

} // namespace tidy
