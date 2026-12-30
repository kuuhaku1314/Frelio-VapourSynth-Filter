// License: https://github.com/CrendKing/avisynth_filter/blob/master/LICENSE.txt

#include "constants.h"
#include "filter.h"
#include "prop_settings.h"
#include "prop_status.h"


#pragma comment(lib, "delayimp")
#pragma comment(lib, "strmiids")
#pragma comment(lib, "winmm")

#ifdef AVSF_AVISYNTH
    #pragma comment(lib, "AviSynth")
#endif

namespace SynthFilter {

namespace {

REGFILTERPINS REG_PINS[] {
    {
        .strName = nullptr,                  // pin name (obsolete)
        .bRendered = FALSE,                  // is pin rendered?
        .bOutput = FALSE,                    // is this output pin?
        .bZero = FALSE,                      // Can the filter create zero instances?
        .bMany = FALSE,                      // Does the filter create multiple instances?
        .clsConnectsToFilter = &CLSID_NULL,  // filter CLSID the pin connects to (obsolete)
        .strConnectsToPin = nullptr,         // pin name the pin connects to (obsolete)
        .nMediaTypes = 0,                    // pin media type count (to be filled in RegisterFilter())
        .lpMediaType = nullptr,              // pin media types (to be filled in RegisterFilter())
    },

    {
        .strName = nullptr,
        .bRendered = FALSE,
        .bOutput = TRUE,
        .bZero = FALSE,
        .bMany = FALSE,
        .clsConnectsToFilter = &CLSID_NULL,
        .strConnectsToPin = nullptr,
        .nMediaTypes = 0,
        .lpMediaType = nullptr,
    },
};

constexpr AMOVIESETUP_FILTER REG_FILTER {
    .clsID = &__uuidof(CSynthFilter),                 // filter CLSID
    .strName = FILTER_NAME_FULL,                      // filter name
    .dwMerit = MERIT_DO_NOT_USE + 1,                  // filter merit
    .nPins = sizeof(REG_PINS) / sizeof(REG_PINS[0]),  // pin count
    .lpPin = REG_PINS,                                // pin information
};

template <typename T>
constexpr auto CALLBACK CreateInstance(LPUNKNOWN pUnk, HRESULT *phr) -> CUnknown * {
    try {
        T *newInstance = new T(pUnk, phr);

        if (newInstance == nullptr) {
            *phr = E_OUTOFMEMORY;
        }

        return newInstance;
    } catch (...) {
        *phr = E_FAIL;
        return nullptr;
    }
}

auto RegisterFilter() -> HRESULT {
    std::vector<REGPINTYPES> pinTypes;
    for (const Format::PixelFormat &pixelFormat : Format::PIXEL_FORMATS) {
        pinTypes.emplace_back(&MEDIATYPE_Video, &pixelFormat.mediaSubtype);
    }

    REG_PINS[0].lpMediaType = pinTypes.data();
    REG_PINS[0].nMediaTypes = static_cast<UINT>(pinTypes.size());
    REG_PINS[1].lpMediaType = REG_PINS[0].lpMediaType;
    REG_PINS[1].nMediaTypes = REG_PINS[0].nMediaTypes;

    return AMovieDllRegisterServer2(TRUE);
}

}

}

CFactoryTemplate g_Templates[] {
    {
        .m_Name = FILTER_NAME_FULL,
        .m_ClsID = &__uuidof(SynthFilter::CSynthFilter),
        .m_lpfnNew = SynthFilter::CreateInstance<SynthFilter::CSynthFilter>,
        .m_lpfnInit = nullptr,
        .m_pAMovieSetup_Filter = &SynthFilter::REG_FILTER,
    },

    {
        .m_Name = SETTINGS_NAME_FULL,
        .m_ClsID = &__uuidof(SynthFilter::CSynthFilterPropSettings),
        .m_lpfnNew = SynthFilter::CreateInstance<SynthFilter::CSynthFilterPropSettings>,
    },

    {
        .m_Name = STATUS_NAME_FULL,
        .m_ClsID = &__uuidof(SynthFilter::CSynthFilterPropStatus),
        .m_lpfnNew = SynthFilter::CreateInstance<SynthFilter::CSynthFilterPropStatus>,
    },
};
int g_cTemplates = sizeof(g_Templates) / sizeof(g_Templates[0]);

// Registering a newer copy may take over an older path. Never let an old
// uninstall request (including one paused for UAC) remove the replacement.
static auto UpdateRegistration(bool install) -> HRESULT {
    ATL::CHandle mutex(CreateMutexW(nullptr, FALSE, L"Global\\FrelioVapourSynthFilter.B5955464.Registration"));
    if (!mutex) return HRESULT_FROM_WIN32(GetLastError());
    const DWORD locked = WaitForSingleObject(mutex, 10000);
    if (locked == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
    if (locked != WAIT_OBJECT_0 && locked != WAIT_ABANDONED) return HRESULT_FROM_WIN32(ERROR_BUSY);
    struct Unlock {
        HANDLE mutex;
        ~Unlock() { ReleaseMutex(mutex); }
    } unlock{mutex};

    if (install) return SynthFilter::RegisterFilter();

    // Match the long-path support of Frelio's patched DirectShow BaseClasses.
    wchar_t path[32768]{};
    const DWORD length = GetModuleFileNameW(g_hInst, path, 32768);
    if (!length) return HRESULT_FROM_WIN32(GetLastError());
    if (length >= 32768) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);

    bool found = false;
    for (const auto &entry : g_Templates) {
        wchar_t guid[40]{}, key[80]{}, owner[32768]{};
        if (!StringFromGUID2(*entry.m_ClsID, guid, 40)) return E_FAIL;
        swprintf_s(key, L"CLSID\\%s\\InprocServer32", guid);
        DWORD size = sizeof(owner);
        const auto error = RegGetValueW(HKEY_CLASSES_ROOT, key, nullptr, RRF_RT_REG_SZ, nullptr, owner, &size);
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
        if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
        if (CompareStringOrdinal(path, -1, owner, -1, TRUE) != CSTR_EQUAL)
            return HRESULT_FROM_WIN32(ERROR_NOT_OWNER);
        found = true;
    }
    return found ? AMovieDllRegisterServer2(FALSE) : S_OK;
}

auto STDAPICALLTYPE DllRegisterServer() -> HRESULT {
    return UpdateRegistration(true);
}

auto STDAPICALLTYPE DllUnregisterServer() -> HRESULT {
    return UpdateRegistration(false);
}

namespace {

// DllInstall runs in regsvr32. The only supported second module is the
// adjacent, packaged Frelio renderer. Never load a path from the registry.
constexpr const wchar_t *rendererIDs[] = {
    L"{719B1B65-4E5C-4D9A-9436-36D172590B2B}",
    L"{701EF6A6-7ACE-4820-820C-7E553EBB1DFE}",
    L"{56837BB8-7DAA-4B24-BEE1-5487A7C744A3}"
};

struct RegistrationLock {
    ATL::CHandle mutex;
    bool acquired = false;
    HRESULT lock(LPCWSTR name) {
        mutex.Attach(CreateMutexW(nullptr, FALSE, name));
        if (!mutex) return HRESULT_FROM_WIN32(GetLastError());
        const DWORD rc = WaitForSingleObject(mutex, 10000);
        if (rc == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
        acquired = rc == WAIT_OBJECT_0 || rc == WAIT_ABANDONED;
        return acquired ? S_OK : HRESULT_FROM_WIN32(ERROR_BUSY);
    }
    ~RegistrationLock() { if (acquired) ReleaseMutex(mutex); }
};

// BaseClasses may write InprocServer32 before IFilterMapper2 fails.
// Snapshot only the fixed COM/FilterMapper values written by this pair.
struct RegistryValue {
    std::wstring key;
    LPCWSTR name;
    DWORD type = REG_NONE;
    bool keyExisted = false, present = false;
    std::vector<BYTE> data;

    HRESULT capture() {
        ATL::CRegKey h;
        LONG rc = h.Open(HKEY_CLASSES_ROOT, key.c_str(), KEY_QUERY_VALUE);
        if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return S_OK;
        if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);
        keyExisted = true;
        DWORD bytes = 0;
        rc = RegQueryValueExW(h, name, nullptr, &type, nullptr, &bytes);
        if (rc == ERROR_FILE_NOT_FOUND) return S_OK;
        if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);
        if (bytes > (1u << 20)) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        data.resize(bytes);
        rc = RegQueryValueExW(h, name, nullptr, &type, data.data(), &bytes);
        present = rc == ERROR_SUCCESS;
        return HRESULT_FROM_WIN32(rc);
    }
    void restore() const noexcept {
        ATL::CRegKey h;
        if (present) {
            if (h.Create(HKEY_CLASSES_ROOT, key.c_str(), nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE) == ERROR_SUCCESS)
                RegSetValueExW(h, name, 0, type, data.data(), static_cast<DWORD>(data.size()));
        } else if (h.Open(HKEY_CLASSES_ROOT, key.c_str(), KEY_SET_VALUE) == ERROR_SUCCESS) {
            RegDeleteValueW(h, name);
            h.Close();
            if (!keyExisted) RegDeleteKeyW(HKEY_CLASSES_ROOT, key.c_str());
        }
    }
};

struct PairRegistration {
    std::vector<RegistryValue> previous;
    bool rollback = false;
    ~PairRegistration() {
        if (rollback)
            for (auto it = previous.rbegin(); it != previous.rend(); ++it) it->restore();
    }

    HRESULT prepare(LPCWSTR guid, bool primary, LPCWSTR owner) {
        const auto key = std::wstring(L"CLSID\\") + guid;
        const auto server = key + L"\\InprocServer32";
        if (owner) {
            wchar_t path[32768]{};
            DWORD bytes = sizeof(path);
            const auto rc = RegGetValueW(HKEY_CLASSES_ROOT, server.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, path, &bytes);
            if (rc == ERROR_SUCCESS) {
                if (CompareStringOrdinal(path, -1, owner, -1, TRUE) != CSTR_EQUAL)
                    return HRESULT_FROM_WIN32(ERROR_NOT_OWNER);
            } else if (rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND) return HRESULT_FROM_WIN32(rc);
        }
        previous.push_back({key, nullptr});
        previous.push_back({server, nullptr});
        previous.push_back({server, L"ThreadingModel"});
        if (primary) {
            const auto instance = std::wstring(L"CLSID\\{083863F1-70DE-11D0-BD40-00A0C911CE86}\\Instance\\") + guid;
            for (const auto *name : {L"CLSID", L"FriendlyName", L"FilterData"})
                previous.push_back({instance, name});
        }
        return S_OK;
    }
};

HRESULT RegisterPair(bool install) {
    wchar_t self[32768]{};
    const auto length = GetModuleFileNameW(g_hInst, self, 32768);
    if (!length) return HRESULT_FROM_WIN32(GetLastError());
    if (length >= 32768) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    const auto base = std::filesystem::path(self).parent_path();
    if (_wcsicmp(base.filename().c_str(), L"external-filter")) return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    const auto rendererPath = base.parent_path() / L"renderer" / L"FrelioVideoRenderer64.ax";
    if (rendererPath.native().size() >= MAX_PATH) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);

    // Acquire both per-component locks in a fixed order. The two independent
    // exports re-enter their own lock on this same thread.
    RegistrationLock ax, vr;
    HRESULT hr = ax.lock(L"Global\\FrelioVapourSynthFilter.B5955464.Registration");
    if (FAILED(hr)) return hr;
    hr = vr.lock(L"Global\\FrelioVideoRenderer.719B1B65.Registration");
    if (FAILED(hr)) return hr;
    struct Module {
        HMODULE handle;
        ~Module() { if (handle) FreeLibrary(handle); }
    } renderer{LoadLibraryExW(rendererPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (!renderer.handle) return HRESULT_FROM_WIN32(GetLastError());
    using Factory = HRESULT (STDAPICALLTYPE *)(REFCLSID, REFIID, LPVOID *);
    using Register = HRESULT (STDAPICALLTYPE *)();
    const auto get = reinterpret_cast<Factory>(GetProcAddress(renderer.handle, "DllGetClassObject"));
    const auto update = reinterpret_cast<Register>(GetProcAddress(renderer.handle,
                                               install ? "DllRegisterServer" : "DllUnregisterServer"));
    if (!get || !update) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    PairRegistration pair;
    for (const auto *id : rendererIDs) {
        CLSID clsid{};
        if (FAILED(CLSIDFromString(id, &clsid))) return E_UNEXPECTED;
        ATL::CComPtr<IClassFactory> factory;
        if (get(clsid, IID_PPV_ARGS(&factory)) != S_OK || !factory) return CLASS_E_CLASSNOTAVAILABLE;
        hr = pair.prepare(id, id == rendererIDs[0], install ? nullptr : rendererPath.c_str());
        if (FAILED(hr)) return hr;
    }
    for (const auto &entry : g_Templates) {
        wchar_t id[40]{};
        if (!StringFromGUID2(*entry.m_ClsID, id, 40)) return E_FAIL;
        hr = pair.prepare(id, entry.m_pAMovieSetup_Filter != nullptr, install ? nullptr : self);
        if (FAILED(hr)) return hr;
    }
    for (auto &value : pair.previous) {
        hr = value.capture();
        if (FAILED(hr)) return hr;
    }
    pair.rollback = true;
    hr = update();
    if (SUCCEEDED(hr)) hr = UpdateRegistration(install);
    pair.rollback = FAILED(hr);
    return hr;
}

}

STDAPI DllInstall(BOOL install, LPCWSTR command) {
    if (!command || wcscmp(command, L"FrelioPair")) return E_INVALIDARG;
    try {
        return RegisterPair(install != FALSE);
    } catch (...) {
        return E_FAIL;
    }
}

extern "C" DECLSPEC_NOINLINE auto WINAPI DllEntryPoint(HINSTANCE hInstance, ULONG ulReason, __inout_opt LPVOID pv) -> BOOL;

auto APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) -> BOOL {
    return DllEntryPoint(hModule, ul_reason_for_call, lpReserved);
}
