// License: https://github.com/CrendKing/avisynth_filter/blob/master/LICENSE.txt

#include "environment.h"

#include "constants.h"
#include "format.h"


namespace SynthFilter {

Environment::Environment()
    : _ini(true) {
    _wsetlocale(LC_ALL, L".UTF8");

    // DirectShow's g_hInst identifies this AX, including when it is loaded as an external filter.
    std::wstring modulePath(32768, L'\0');
    const DWORD length = g_hInst ? GetModuleFileNameW(g_hInst, modulePath.data(), static_cast<DWORD>(modulePath.size())) : 0;
    if (length == 0 || length >= modulePath.size()) {
        throw "Could not locate the Frelio filter";
    }
    modulePath.resize(length);
    _iniPath = std::filesystem::path(modulePath).parent_path() / L"frelio_vapoursynth_filter.ini";
    if (_ini.LoadFile(_iniPath.c_str()) != SI_OK) {
        throw "Could not read the Frelio filter configuration";
    }
    LoadSettingsFromIni();

    if (!_logPath.empty()) {
        _logFile = _wfsopen(_logPath.c_str(), L"w", _SH_DENYNO);
        if (_logFile != nullptr) {
            _logStartTime = std::chrono::steady_clock::now();

            Log(L"Filter version: %hs", FILTER_VERSION_LONG);
            Log(L"Configured script file: %ls", _scriptPath.filename().c_str());

            std::ranges::for_each(
                Format::PIXEL_FORMATS,
                [this](const WCHAR *name) {
                    Log(L"Configured input format %5ls: %d", name, _enabledInputFormats.contains(name));
                },
                &Format::PixelFormat::name);

            std::array<WCHAR, MAX_PATH> processPath {};
            const DWORD size = GetModuleFileNameW(nullptr, processPath.data(), static_cast<DWORD>(processPath.size()));
            if (size > 0 && size < processPath.size()) {
                Log(L"Loading process: %ls", std::filesystem::path(processPath.data()).filename().c_str());
            }
        }
    }

    Log(L"Active CPU feature: %ls", IsSupportAVX2() ? L"AVX2" : (IsSupportSSE4() ? L"SSE4" : L"Basic"));
}

Environment::~Environment() {
    if (_logFile != nullptr) {
        fclose(_logFile);
    }
}

auto Environment::SaveSettings() const -> void {
    static_cast<void>(_ini.SaveFile(_iniPath.c_str()));
}

auto Environment::SetScriptPath(const std::filesystem::path &scriptPath) -> void {
    _scriptPath = scriptPath;

    _ini.SetValue(L"", SETTING_NAME_SCRIPT_FILE, _scriptPath.c_str());
}

auto Environment::SetRemoteControlEnabled(bool enabled) -> void {
    _isRemoteControlEnabled = enabled;

    _ini.SetBoolValue(L"", SETTING_NAME_REMOTE_CONTROL, enabled);
}

auto Environment::IsInputFormatEnabled(std::wstring_view formatName) const -> bool {
    return _enabledInputFormats.contains(formatName);
}

auto Environment::SetInputFormatEnabled(std::wstring_view formatName, bool enabled) -> void {
    if (enabled) {
        _enabledInputFormats.emplace(formatName);
    } else {
        _enabledInputFormats.erase(formatName);
    }

    const std::wstring settingName = std::format(L"{}{}", SETTING_NAME_INPUT_FORMAT_PREFIX, formatName);
    _ini.SetBoolValue(L"", settingName.c_str(), enabled);
}

auto Environment::LoadSettingsFromIni() -> void {
    _scriptPath = _ini.GetValue(L"", SETTING_NAME_SCRIPT_FILE, L"");
    _vsScriptPath = _ini.GetValue(L"", L"VSScriptPath", L"");

    std::ranges::for_each(Format::PIXEL_FORMATS, [this](const Format::PixelFormat &format) {
        const std::wstring settingName = std::format(L"{}{}", SETTING_NAME_INPUT_FORMAT_PREFIX, format.name);
        if (_ini.GetBoolValue(L"", settingName.c_str(), true)) {
            _enabledInputFormats.emplace(format.name);
        }
    });

    _isRemoteControlEnabled = _ini.GetBoolValue(L"", SETTING_NAME_REMOTE_CONTROL, false);
    _logPath = _ini.GetValue(L"", SETTING_NAME_LOG_FILE, L"");

    _initialSrcBuffer = _ini.GetLongValue(L"", SETTING_NAME_INITIAL_SRC_BUFFER, INITIAL_SRC_BUFFER);
    _minExtraSrcBuffer = _ini.GetLongValue(L"", SETTING_NAME_MIN_EXTRA_SRC_BUFFER, MIN_EXTRA_SRC_BUFFER);
    _maxExtraSrcBuffer = _ini.GetLongValue(L"", SETTING_NAME_MAX_EXTRA_SRC_BUFFER, MAX_EXTRA_SRC_BUFFER);
    _extraSrcBufferDecStep = _ini.GetLongValue(L"", SETTING_NAME_EXTRA_SRC_BUFFER_DEC_STEP, EXTRA_SRC_BUFFER_DEC_STEP);
    _extraSrcBufferIncStep = _ini.GetLongValue(L"", SETTING_NAME_EXTRA_SRC_BUFFER_INC_STEP, EXTRA_SRC_BUFFER_INC_STEP);
    ValidateExtraSrcBufferValues();
}

auto Environment::ValidateExtraSrcBufferValues() -> void {
    _initialSrcBuffer = std::max(_initialSrcBuffer, 2);
    _minExtraSrcBuffer = std::max(_minExtraSrcBuffer, 0);
    _maxExtraSrcBuffer = std::max(_maxExtraSrcBuffer, _minExtraSrcBuffer);
    _extraSrcBufferDecStep = std::max(_extraSrcBufferDecStep, 0);
    _extraSrcBufferIncStep = std::max(_extraSrcBufferIncStep, 0);
}

}
