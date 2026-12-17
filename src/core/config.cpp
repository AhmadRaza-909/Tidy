#include "core/config.h"

#include "core/defaults.h"
#include "core/path.h"
#include "core/paths.h"
#include "core/text.h"
#include "core/win.h"

#include <algorithm>

namespace tidy {
namespace {

using json::Value;

// ---------------------------------------------------------------------------
// Field readers: wrong type or range -> default + warning.
// ---------------------------------------------------------------------------

class Reader {
  public:
    Reader(const Value& object, std::wstring context, std::vector<std::wstring>& warnings)
        : object_(object), context_(std::move(context)), warnings_(warnings) {}

    void Bool(const wchar_t* key, bool& out) {
        const Value* v = Use(key);
        if (v == nullptr) {
            return;
        }
        if (v->IsBool()) {
            out = v->AsBool();
        } else {
            Warn(key, L"expected true or false");
        }
    }

    void Number(const wchar_t* key, std::int64_t min, std::int64_t max, std::int64_t& out) {
        const Value* v = Use(key);
        if (v == nullptr) {
            return;
        }
        if (v->IsNumber() && v->AsInt() >= min && v->AsInt() <= max) {
            out = v->AsInt();
        } else {
            std::wstring why = L"expected a whole number from ";
            AppendSigned(why, min);
            why += L" to ";
            AppendSigned(why, max);
            Warn(key, why);
        }
    }

    template <typename T>
    void Unsigned(const wchar_t* key, std::int64_t min, std::int64_t max, T& out) {
        std::int64_t value = static_cast<std::int64_t>(out);
        Number(key, min, max, value);
        out = static_cast<T>(value);
    }

    void String(const wchar_t* key, std::wstring& out) {
        const Value* v = Use(key);
        if (v == nullptr) {
            return;
        }
        if (v->IsString()) {
            out = v->AsString();
        } else {
            Warn(key, L"expected text");
        }
    }

    void Strings(const wchar_t* key, std::vector<std::wstring>& out) {
        const Value* v = Use(key);
        if (v == nullptr) {
            return;
        }
        if (!v->IsArray()) {
            Warn(key, L"expected a list of text values");
            return;
        }
        std::vector<std::wstring> values;
        for (const Value& item : v->Items()) {
            if (item.IsString()) {
                values.push_back(item.AsString());
            } else {
                Warn(key, L"a list entry is not text and was ignored");
            }
        }
        out = std::move(values);
    }

    template <typename E>
    void Enum(const wchar_t* key, std::initializer_list<std::pair<const wchar_t*, E>> names,
              E& out) {
        const Value* v = Use(key);
        if (v == nullptr) {
            return;
        }
        for (const auto& [name, value] : names) {
            if (v->IsString() && EqualsIgnoreCase(v->AsString(), name)) {
                out = value;
                return;
            }
        }
        std::wstring why = L"expected one of";
        for (const auto& entry : names) {
            why += L" \"";
            why += entry.first;
            why += L'"';
        }
        Warn(key, why);
    }

    const Value* Array(const wchar_t* key) {
        const Value* v = Use(key);
        if (v != nullptr && !v->IsArray()) {
            Warn(key, L"expected a list");
            return nullptr;
        }
        return v;
    }

    // Unknown keys of this object, preserved on save.
    Value Extra() const {
        Value extra = Value::MakeObject();
        for (std::size_t i = 0; i < object_.MemberCount(); ++i) {
            bool known = false;
            for (const std::wstring& k : used_) {
                if (k == object_.KeyAt(i)) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                extra.Set(object_.KeyAt(i), object_.ValueAt(i));
            }
        }
        return extra;
    }

    void MarkKnown(const wchar_t* key) { used_.emplace_back(key); }

  private:
    const Value* Use(const wchar_t* key) {
        used_.emplace_back(key);
        const Value* v = object_.Find(key);
        return v != nullptr && !v->IsNull() ? v : nullptr;
    }

    void Warn(const wchar_t* key, const std::wstring& why) {
        warnings_.push_back(context_ + key + L": " + why + L"; the default is used.");
    }

    static void AppendSigned(std::wstring& out, std::int64_t v) {
        if (v < 0) {
            out += L'-';
            AppendDecimal(out, static_cast<std::uint64_t>(-(v + 1)) + 1);
        } else {
            AppendDecimal(out, static_cast<std::uint64_t>(v));
        }
    }

    const Value& object_;
    std::wstring context_;
    std::vector<std::wstring>& warnings_;
    std::vector<std::wstring> used_;
};

Value StringArray(const std::vector<std::wstring>& values) {
    Value array = Value::MakeArray();
    for (const std::wstring& v : values) {
        array.Push(Value(v));
    }
    return array;
}

// Puts known keys first (canonical order), then the preserved unknown keys.
Value WithExtra(Value known, const Value& extra) {
    for (std::size_t i = 0; i < extra.MemberCount(); ++i) {
        if (known.Find(extra.KeyAt(i)) == nullptr) {
            known.Set(extra.KeyAt(i), extra.ValueAt(i));
        }
    }
    return known;
}

const wchar_t* DuplicatesName(DuplicateHandling d) {
    switch (d) {
    case DuplicateHandling::Rename:
        return L"rename";
    case DuplicateHandling::Skip:
        return L"skip";
    case DuplicateHandling::Keep:
        break;
    }
    return L"keep";
}

const wchar_t* NotificationsName(Notifications n) {
    switch (n) {
    case Notifications::Summary:
        return L"summary";
    case Notifications::EachMove:
        return L"each";
    case Notifications::Off:
        break;
    }
    return L"off";
}

// Version 0 (pre-release drafts) used "watch": [paths] and "quietMs".
void MigrateV0(Value& root, std::vector<std::wstring>& warnings) {
    if (const Value* watch = root.Find(L"watch");
        watch != nullptr && watch->IsArray() && root.Find(L"folders") == nullptr) {
        Value folders = Value::MakeArray();
        for (const Value& path : watch->Items()) {
            if (path.IsString()) {
                Value folder = Value::MakeObject();
                folder.Set(L"path", path);
                folder.Set(L"enabled", true);
                folders.Push(std::move(folder));
            }
        }
        root.Set(L"folders", std::move(folders));
        root.Remove(L"watch");
    }
    if (const Value* quiet = root.Find(L"quietMs");
        quiet != nullptr && root.Find(L"quietPeriodMs") == nullptr) {
        root.Set(L"quietPeriodMs", *quiet);
        root.Remove(L"quietMs");
    }
    root.Set(L"version", Settings::kCurrentVersion);
    warnings.push_back(L"Settings from an older version of Tidy were updated.");
}

std::wstring Timestamp() {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::wstring s;
    AppendDecimal(s, t.wYear, 4);
    AppendDecimal(s, t.wMonth, 2);
    AppendDecimal(s, t.wDay, 2);
    s += L'-';
    AppendDecimal(s, t.wHour, 2);
    AppendDecimal(s, t.wMinute, 2);
    AppendDecimal(s, t.wSecond, 2);
    return s;
}

} // namespace

unsigned long ReadWholeFile(const std::wstring& path, std::string& out, std::size_t maxBytes) {
    const HANDLE file = CreateFileW(ToExtendedPath(path).c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || static_cast<std::uint64_t>(size.QuadPart) > maxBytes) {
        CloseHandle(file);
        return ERROR_FILE_TOO_LARGE;
    }
    out.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t done = 0;
    while (done < out.size()) {
        DWORD read = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 1u << 20));
        if (!ReadFile(file, out.data() + done, chunk, &read, nullptr) || read == 0) {
            break;
        }
        done += read;
    }
    out.resize(done);
    CloseHandle(file);
    return ERROR_SUCCESS;
}

unsigned long WriteFileAtomically(const std::wstring& path, const std::string& bytes) {
    const std::wstring target = ToExtendedPath(path);
    const std::wstring temp = target + L".tmp";
    const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    UseNormalIoPriority(file);
    DWORD written = 0;
    const BOOL ok =
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
        written == bytes.size() &&
        FlushFileBuffers(file); // the new content is on disk before it replaces the old
    const DWORD writeError = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temp.c_str());
        return writeError;
    }
    // Replacing Tidy's own file is the one place MOVEFILE_REPLACE_EXISTING is
    // used. WRITE_THROUGH: the rename itself is flushed before returning.
    if (!MoveFileExW(temp.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD error = GetLastError();
        DeleteFileW(temp.c_str());
        return error;
    }
    return ERROR_SUCCESS;
}

json::Value SettingsToJson(const Settings& s) {
    Value root = Value::MakeObject();
    root.Set(L"version", Settings::kCurrentVersion);
    root.Set(L"setupComplete", s.setupComplete);

    Value folders = Value::MakeArray();
    for (const WatchedFolder& f : s.folders) {
        Value item = Value::MakeObject();
        item.Set(L"path", Value(f.path));
        item.Set(L"enabled", f.enabled);
        item.Set(L"includeSubfolders", f.recursive);
        folders.Push(WithExtra(std::move(item), f.extra));
    }
    root.Set(L"folders", std::move(folders));

    Value rules = Value::MakeArray();
    for (const Rule& r : s.rules) {
        Value item = Value::MakeObject();
        item.Set(L"name", Value(r.name));
        item.Set(L"enabled", r.enabled);
        item.Set(L"extensions", StringArray(r.extensions));
        item.Set(L"namePatterns", StringArray(r.namePatterns));
        item.Set(L"regex", Value(r.regex));
        item.Set(L"minSizeBytes", r.minSizeBytes);
        item.Set(L"maxSizeBytes", r.maxSizeBytes);
        item.Set(L"olderThanDays", r.olderThanDays);
        item.Set(L"sourceDomains", StringArray(r.sourceDomains));
        item.Set(L"destination", Value(r.destination));
        rules.Push(WithExtra(std::move(item), r.extra));
    }
    root.Set(L"rules", std::move(rules));

    root.Set(L"exclusions", StringArray(s.exclusions));
    root.Set(L"quietPeriodMs", s.quietPeriodMs);
    root.Set(L"skipShortcuts", s.skipShortcuts);
    root.Set(L"duplicates", Value(DuplicatesName(s.duplicates)));
    root.Set(L"askBeforeMoving", s.askBeforeMoving);
    root.Set(L"notifications", Value(NotificationsName(s.notifications)));
    root.Set(L"showTrayIcon", s.showTrayIcon);
    root.Set(L"trayHideExplained", s.trayHideExplained);
    root.Set(L"startWithWindows", s.startWithWindows);
    root.Set(L"hotkey", Value(s.hotkey));
    root.Set(L"historyLimit", s.historyLimit);
    root.Set(L"suggestionThreshold", s.suggestionThreshold);
    root.Set(L"dismissedSuggestions", StringArray(s.dismissedSuggestions));

    Value cleanup = Value::MakeArray();
    for (const CleanupTask& t : s.cleanup) {
        Value item = Value::MakeObject();
        item.Set(L"name", Value(t.name));
        item.Set(L"enabled", t.enabled);
        item.Set(L"folder", Value(t.folder));
        item.Set(L"pattern", Value(t.pattern));
        item.Set(L"minAgeDays", t.minAgeDays);
        item.Set(L"includeSubfolders", t.recursive);
        item.Set(L"deletePermanently", t.permanent);
        item.Set(L"previewConfirmed", t.previewConfirmed);
        cleanup.Push(WithExtra(std::move(item), t.extra));
    }
    root.Set(L"cleanup", std::move(cleanup));
    return WithExtra(std::move(root), s.extra);
}

void SettingsFromJson(const json::Value& input, const KnownFolders& folders, Settings& out,
                      std::vector<std::wstring>& warnings) {
    Value root = input;
    const Settings defaults = DefaultSettings(folders);
    out = defaults;

    std::int64_t version = 0;
    if (const Value* v = root.Find(L"version"); v != nullptr && v->IsNumber()) {
        version = v->AsInt();
    }
    if (version < 1) {
        MigrateV0(root, warnings);
    } else if (version > Settings::kCurrentVersion) {
        warnings.push_back(
            L"These settings were written by a newer version of Tidy. Settings this version does "
            L"not know are kept but not used.");
    }

    Reader r(root, L"", warnings);
    r.MarkKnown(L"version");
    r.Bool(L"setupComplete", out.setupComplete);

    if (const Value* list = r.Array(L"folders")) {
        out.folders.clear();
        for (const Value& item : list->Items()) {
            if (!item.IsObject()) {
                warnings.push_back(L"folders: an entry is not an object and was ignored.");
                continue;
            }
            WatchedFolder f;
            Reader fr(item, L"folders[]: ", warnings);
            fr.String(L"path", f.path);
            fr.Bool(L"enabled", f.enabled);
            fr.Bool(L"includeSubfolders", f.recursive);
            f.extra = fr.Extra();
            if (NormalizeFolderPath(f.path).empty()) {
                warnings.push_back(L"folders[]: \"" + f.path +
                                   L"\" is not a full folder path and was ignored.");
                continue;
            }
            out.folders.push_back(std::move(f));
        }
    }

    if (const Value* list = r.Array(L"rules")) {
        out.rules.clear();
        for (const Value& item : list->Items()) {
            if (!item.IsObject()) {
                warnings.push_back(L"rules: an entry is not an object and was ignored.");
                continue;
            }
            Rule rule;
            Reader rr(item, L"rules[]: ", warnings);
            rr.String(L"name", rule.name);
            rr.Bool(L"enabled", rule.enabled);
            rr.Strings(L"extensions", rule.extensions);
            rr.Strings(L"namePatterns", rule.namePatterns);
            rr.String(L"regex", rule.regex);
            rr.Number(L"minSizeBytes", -1, INT64_MAX, rule.minSizeBytes);
            rr.Number(L"maxSizeBytes", -1, INT64_MAX, rule.maxSizeBytes);
            rr.Unsigned(L"olderThanDays", 0, 36500, rule.olderThanDays);
            rr.Strings(L"sourceDomains", rule.sourceDomains);
            rr.String(L"destination", rule.destination);
            rule.extra = rr.Extra();
            if (rule.name.empty()) {
                rule.name = L"Unnamed rule";
            }
            out.rules.push_back(std::move(rule));
        }
    }

    r.Strings(L"exclusions", out.exclusions);
    r.Unsigned(L"quietPeriodMs", 200, 60000, out.quietPeriodMs);
    r.Bool(L"skipShortcuts", out.skipShortcuts);
    r.Enum<DuplicateHandling>(L"duplicates",
                              {{L"keep", DuplicateHandling::Keep},
                               {L"rename", DuplicateHandling::Rename},
                               {L"skip", DuplicateHandling::Skip}},
                              out.duplicates);
    r.Bool(L"askBeforeMoving", out.askBeforeMoving);
    r.Enum<Notifications>(L"notifications",
                          {{L"off", Notifications::Off},
                           {L"summary", Notifications::Summary},
                           {L"each", Notifications::EachMove}},
                          out.notifications);
    r.Bool(L"showTrayIcon", out.showTrayIcon);
    r.Bool(L"trayHideExplained", out.trayHideExplained);
    r.Bool(L"startWithWindows", out.startWithWindows);
    r.String(L"hotkey", out.hotkey);
    r.Unsigned(L"historyLimit", 50, 100000, out.historyLimit);
    r.Unsigned(L"suggestionThreshold", 2, 1000, out.suggestionThreshold);
    r.Strings(L"dismissedSuggestions", out.dismissedSuggestions);

    if (const Value* list = r.Array(L"cleanup")) {
        out.cleanup.clear();
        for (const Value& item : list->Items()) {
            if (!item.IsObject()) {
                warnings.push_back(L"cleanup: an entry is not an object and was ignored.");
                continue;
            }
            CleanupTask t;
            Reader cr(item, L"cleanup[]: ", warnings);
            cr.String(L"name", t.name);
            cr.Bool(L"enabled", t.enabled);
            cr.String(L"folder", t.folder);
            cr.String(L"pattern", t.pattern);
            cr.Unsigned(L"minAgeDays", 1, 36500, t.minAgeDays);
            cr.Bool(L"includeSubfolders", t.recursive);
            cr.Bool(L"deletePermanently", t.permanent);
            cr.Bool(L"previewConfirmed", t.previewConfirmed);
            t.extra = cr.Extra();
            out.cleanup.push_back(std::move(t));
        }
    }
    out.extra = r.Extra();
    out.version = Settings::kCurrentVersion;
}

ConfigLoad LoadConfig(const std::wstring& path, const KnownFolders& folders) {
    ConfigLoad result;
    std::string bytes;
    const unsigned long error = ReadWholeFile(path, bytes);
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        result.settings = DefaultSettings(folders);
        return result;
    }
    result.existed = true;
    json::Value root;
    json::ParseError parseError;
    const bool parsed = error == ERROR_SUCCESS && json::Parse(bytes, root, &parseError);
    if (!parsed || !root.IsObject()) {
        // Never lose the user's file: set it aside under a new name.
        std::wstring aside = path + L".corrupt-" + Timestamp();
        for (int n = 2; n < 100 && GetFileAttributesW(ToExtendedPath(aside).c_str()) !=
                                       INVALID_FILE_ATTRIBUTES;
             ++n) {
            aside = path + L".corrupt-" + Timestamp() + L"-";
            AppendDecimal(aside, static_cast<std::uint64_t>(n));
        }
        if (error == ERROR_SUCCESS &&
            MoveFileExW(ToExtendedPath(path).c_str(), ToExtendedPath(aside).c_str(), 0)) {
            result.setAsidePath = aside;
        }
        result.recovered = true;
        result.settings = DefaultSettings(folders);
        std::wstring message = L"The settings file could not be read";
        if (!parsed && error == ERROR_SUCCESS) {
            message += L" (" + parseError.message + L" at byte ";
            AppendDecimal(message, parseError.offset);
            message += L")";
        }
        message += result.setAsidePath.empty() ? L". Default settings are used."
                                               : L". It was kept as \"" + result.setAsidePath +
                                                     L"\" and default settings are used.";
        result.warnings.push_back(message);
        return result;
    }
    SettingsFromJson(root, folders, result.settings, result.warnings);
    return result;
}

unsigned long SaveConfig(const std::wstring& path, const Settings& settings) {
    std::string text;
    json::Serialize(SettingsToJson(settings), text, true);
    return WriteFileAtomically(path, text);
}

} // namespace tidy
