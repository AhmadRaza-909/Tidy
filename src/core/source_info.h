// Download source from the Zone.Identifier alternate data stream (FR-Z1).
//
// When a browser saves a download, Windows' Attachment Manager writes a
// second, hidden stream named "Zone.Identifier" into the same NTFS file:
//   [ZoneTransfer]
//   ZoneId=3
//   ReferrerUrl=https://github.com/owner/project/releases
//   HostUrl=https://objects.githubusercontent.com/...
// It is opened like a file, as "<path>:Zone.Identifier".
#pragma once

#include "core/rules.h"

#include <string>
#include <string_view>
#include <vector>

namespace tidy {

struct ZoneInfo {
    int zoneId = -1; // 3 = Internet
    std::wstring hostUrl;
    std::wstring referrerUrl;
};

// False if the stream does not exist (not every file has one) or is unreadable.
bool ReadZoneIdentifier(const std::wstring& path, ZoneInfo& out);

// Parses the stream's text (exposed for tests).
ZoneInfo ParseZoneIdentifier(std::wstring_view text);

// "https://User@Gist.GitHub.com:443/x?y" -> "gist.github.com". Empty for
// anything that is not http(s) (about:internet, file:, blob:...).
std::wstring DomainFromUrl(std::wstring_view url);

// Lazy SourceLookup for one file: reads the stream on first use only.
class ZoneLookup final : public SourceLookup {
  public:
    explicit ZoneLookup(std::wstring path) : path_(std::move(path)) {}
    const std::vector<std::wstring>& Domains() override;
    // For the {domain} token: the page the user was on (referrer) if known,
    // otherwise the server the file came from.
    std::wstring PrimaryDomain();

  private:
    void Load();
    std::wstring path_;
    bool loaded_ = false;
    std::vector<std::wstring> domains_;
    std::wstring primary_;
};

} // namespace tidy
