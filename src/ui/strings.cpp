#include "strings.h"

// Provided by the MSVC linker: the DOS header at the start of this image,
// whose address is the module's HINSTANCE.
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace tidy::ui {

HINSTANCE ModuleInstance() {
    return reinterpret_cast<HINSTANCE>(&__ImageBase);
}

std::wstring_view LoadStr(UINT id) {
    // With cchBufferMax == 0, LoadStringW returns a read-only pointer to the
    // resource itself instead of copying it: no buffer, no allocation.
    const wchar_t* text = nullptr;
    const int length = LoadStringW(ModuleInstance(), id, reinterpret_cast<LPWSTR>(&text), 0);
    if (length <= 0 || text == nullptr) {
        return {};
    }
    return std::wstring_view(text, static_cast<std::size_t>(length));
}

} // namespace tidy::ui
