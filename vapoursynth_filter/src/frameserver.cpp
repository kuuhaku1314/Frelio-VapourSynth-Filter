// License: https://github.com/CrendKing/avisynth_filter/blob/master/LICENSE.txt

#include "frameserver.h"

#include "api.h"
#include "constants.h"
#include "filter.h"
#include "Terminal.h"


namespace SynthFilter {

namespace {

constexpr const char *VPS_VAR_NAME_SOURCE_NODE = "VpsFilterSource";
constexpr const char *VPS_VAR_NAME_DISCONNECT  = "VpsFilterDisconnect";
constexpr const char *VPS_VAR_NAME_SOURCE_PATH = "VpsFilterSourcePath";

// A diagnostic snapshot of this video path only. Do not take graph-wide
// locks, ask the Filter Graph Manager, or follow the first pin of a tee.
struct VideoRoute {
    FILTER_INFO adjacent{};
    FILTER_INFO renderer{};
    wchar_t clsid[40]{};
};

void ReadVideoRoute(IPin *output, VideoRoute &route) {
    if (!output) return;
    ATL::CComPtr<IPin> input;
    if (output->ConnectedTo(&input) != S_OK || !input) return;
    CMediaType first;
    if (output->ConnectionMediaType(&first) != S_OK || *first.Type() != MEDIATYPE_Video) return;

    std::array<ATL::CComPtr<IUnknown>, 12> seen;
    for (size_t depth = 0; depth < seen.size(); ++depth) {
        PIN_INFO pin{};
        if (input->QueryPinInfo(&pin) != S_OK || !pin.pFilter) return;
        ATL::CComPtr<IBaseFilter> current;
        current.Attach(pin.pFilter);
        if (pin.dir != PINDIR_INPUT || FAILED(current->QueryInterface(IID_PPV_ARGS(&seen[depth])))) return;
        for (size_t i = 0; i < depth; ++i)
            if (seen[i].p == seen[depth].p) return;

        auto name = [&](FILTER_INFO &info) {
            if (current->QueryFilterInfo(&info) == S_OK) {
                QueryFilterInfoReleaseGraph(info);
                info.pGraph = nullptr;
                info.achName[std::size(info.achName) - 1] = L'\0';
            } else {
                info.achName[0] = L'\0';
            }
        };
        if (!depth) name(route.adjacent);

        ATL::CComPtr<IEnumPins> pins;
        if (current->EnumPins(&pins) != S_OK || !pins) return;
        ATL::CComPtr<IPin> next;
        for (unsigned count = 0; ; ++count) {
            ATL::CComPtr<IPin> candidate;
            const HRESULT hr = pins->Next(1, &candidate, nullptr);
            if (hr == S_FALSE) break;
            if (hr != S_OK || !candidate || count >= 64) return;
            PIN_DIRECTION direction{};
            if (candidate->QueryDirection(&direction) != S_OK) return;
            if (direction != PINDIR_OUTPUT) continue;
            ATL::CComPtr<IPin> connected;
            const HRESULT link = candidate->ConnectedTo(&connected);
            if (link == VFW_E_NOT_CONNECTED) continue;
            if (link != S_OK || !connected) return;
            CMediaType type;
            if (candidate->ConnectionMediaType(&type) != S_OK) return;
            if (*type.Type() != MEDIATYPE_Video) continue;
            if (next) return; // More than one connected video output.
            next = connected;
        }
        if (next) {
            input = next;
            continue;
        }

        // Never label a disconnected transform or an unidentifiable sink as a renderer.
        ATL::CComQIPtr<IAMFilterMiscFlags> flags(current);
        if (!(flags && (flags->GetMiscFlags() & AM_FILTER_MISC_FLAGS_IS_RENDERER))
                && !ATL::CComQIPtr<IQualProp, &IID_IQualProp>(current)) return;
        CLSID id{};
        if (current->GetClassID(&id) == S_OK && id != CLSID_NULL)
            StringFromGUID2(id, route.clsid, static_cast<int>(std::size(route.clsid)));
        if (!depth) route.renderer = route.adjacent;
        else name(route.renderer);
        return;
    }
}

auto VS_CC SourceGetFrame(int n, int activationReason, void *instanceData, void **frameData, VSFrameContext *frameCtx, VSCore *core, const VSAPI *vsapi) -> const VSFrame * {
    const CSynthFilter *filter = reinterpret_cast<const CSynthFilter *>(instanceData);

    if (filter == nullptr) {
        Environment::GetInstance().Log(L"Source frame %6d is requested without the frame handler being linked", n);
        return FrameServerCommon::GetInstance().CreateSourceDummyFrame(core);
    } else {
        return filter->frameHandler->GetSourceFrame(n);
    }
}

}

AutoReleaseVSFrame::AutoReleaseVSFrame(VSFrame *newFrame)
    : frame(newFrame) {}

AutoReleaseVSFrame::~AutoReleaseVSFrame() {
    Destroy();
}

auto AutoReleaseVSFrame::operator=(VSFrame *other) -> const AutoReleaseVSFrame & {
    Destroy();
    frame = other;
    return *this;
}

auto AutoReleaseVSFrame::Destroy() -> void {
    AVSF_VPS_API->freeFrame(frame);
    frame = nullptr;
}

FrameServerCommon::FrameServerCommon() {
    Environment::GetInstance().Log(L"FrameServerCommon()");

    const auto &configuredPath = Environment::GetInstance().GetVSScriptPath();
    const HMODULE vsscript_lib = configuredPath.is_absolute()
        ? LoadLibraryExW(configuredPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)
        : nullptr;

    typedef VS_CC const VSSCRIPTAPI *(*getVSScriptAPI_fn)(int);
    typedef VS_CC const char *(*getVSScriptAPILastError_fn)(void);

    getVSScriptAPI_fn getVSScriptAPI_func = nullptr;
    getVSScriptAPILastError_fn getVSScriptAPILastError_func = nullptr;

    if (vsscript_lib != nullptr) {
        getVSScriptAPI_func = reinterpret_cast<getVSScriptAPI_fn>(GetProcAddress(vsscript_lib, "getVSScriptAPI"));
        getVSScriptAPILastError_func = reinterpret_cast<getVSScriptAPILastError_fn>(GetProcAddress(vsscript_lib, "getVSScriptAPILastError"));
    }

    const char *unknownErrorMessage = "last error unknown";
    std::string errorMessage;

    if (getVSScriptAPI_func != nullptr) {
        _vsScriptApi = getVSScriptAPI_func(VSSCRIPT_API_VERSION);
        if (_vsScriptApi == nullptr) {
            const char *vsErrorMessage = getVSScriptAPILastError_func != nullptr ? getVSScriptAPILastError_func() : nullptr;
            const char *lastErrorMessage = vsErrorMessage != nullptr ? vsErrorMessage : unknownErrorMessage;
            errorMessage = std::format("Failed to initialize VapourSynth VSScript library: {}", lastErrorMessage);
        }
    } else {
        errorMessage = "Failed to load VapourSynth VSScript library";
    }

    if (!errorMessage.empty()) {
        const std::wstring errorMessageWide = ConvertUtf8ToWide(errorMessage);

        Environment::GetInstance().Log(errorMessageWide);
        MessageBoxW(nullptr, errorMessageWide.c_str(), FILTER_NAME_FULL, MB_ICONERROR);

        throw "VapourSynth error";
    }

    _vsApi = _vsScriptApi->getVSAPI(VAPOURSYNTH_API_VERSION);
    VSCore *vsCore = _vsApi->createCore(0);
    VSCoreInfo coreInfo;
    _vsApi->getCoreInfo(vsCore, &coreInfo);
    _vsApi->freeCore(vsCore);

    _versionString = std::format("VapourSynth R{} API R{}.{}", coreInfo.core, coreInfo.api >> 16, coreInfo.api & 0xffff);
    Environment::GetInstance().Log(L"VapourSynth version: %hs", GetVersionString().data());
}

auto FrameServerCommon::CreateSourceDummyFrame(VSCore *core) const -> const VSFrame * {
    return _vsApi->newVideoFrame(&_sourceVideoInfo.format, _sourceVideoInfo.width, _sourceVideoInfo.height, nullptr, core);
}

auto FrameServerBase::StopScript() -> void {
    if (_scriptClip != nullptr) {
        Environment::GetInstance().Log(L"Release script clip: %p", _scriptClip);
        AVSF_VPS_API->freeNode(_scriptClip);
        _scriptClip = nullptr;
    }
}

FrameServerBase::FrameServerBase() {
    _vsScript = AVSF_VPS_SCRIPT_API->createScript(nullptr);
    _vsCore = AVSF_VPS_SCRIPT_API->getCore(_vsScript);
}

FrameServerBase::~FrameServerBase() {
    StopScript();
    AVSF_VPS_API->freeNode(_sourceClip);
    AVSF_VPS_SCRIPT_API->freeScript(_vsScript);
}

/**
 * Create new script clip with specified media type.
 */
auto FrameServerBase::ReloadScript(const AM_MEDIA_TYPE &mediaType, bool ignoreDisconnect, const CSynthFilter *filter) -> bool {
    StopScript();
    AVSF_VPS_API->freeNode(_sourceClip);

    const VSVideoInfo &sourceVideoInfo = Format::GetVideoFormat(mediaType, this).videoInfo;
    FrameServerCommon::GetInstance()._sourceVideoInfo = sourceVideoInfo;
    _sourceClip = AVSF_VPS_API->createVideoFilter2("VpsFilter_Source", &sourceVideoInfo, SourceGetFrame, nullptr, fmParallel, nullptr, 0, const_cast<CSynthFilter *>(filter), GetVsCore());
    AVSF_VPS_API->setCacheMode(_sourceClip, cmForceDisable);

    VSMap *sourceInputs = AVSF_VPS_API->createMap();
    AVSF_VPS_API->mapSetNode(sourceInputs, VPS_VAR_NAME_SOURCE_NODE, _sourceClip, 0);
    AVSF_VPS_API->mapSetInt(sourceInputs, "VpsFilterIsProbe", filter == nullptr, maReplace);
    _packedDepth = 0;
    int offered = 0;
    if (filter && Terminal::connects(filter->TerminalPin())) {
        const auto fmt = filter->GetOutputFormat();
        if (fmt.pixelFormat && fmt.pixelFormat->mediaSubtype == MEDIASUBTYPE_NV12) offered = 8;
        if (fmt.pixelFormat && fmt.pixelFormat->mediaSubtype == MEDIASUBTYPE_P010) offered = 10;
    }
    AVSF_VPS_API->mapSetInt(sourceInputs, "VpsFilterSurfaceAbi", frelio::SurfaceAbiVersion, maReplace);
    AVSF_VPS_API->mapSetInt(sourceInputs, "VpsFilterPackedDepth", offered, maReplace);
    AVSF_VPS_API->mapSetInt(sourceInputs, "VpsFilterPackedOutput", 0, maReplace);


    if (filter == nullptr) {
        AVSF_VPS_API->mapSetData(sourceInputs, VPS_VAR_NAME_SOURCE_PATH, nullptr, 0, dtUtf8, 0);
    } else {
        // Query once per playback script load, including ordinary CPU delivery.
        auto publish = [&](const char *key, const WCHAR *value) {
            const auto text = ConvertWideToUtf8(value && *value ? value : L"unknown");
            AVSF_VPS_API->mapSetData(sourceInputs, key, text.data(), static_cast<int>(text.size()), dtUtf8, maReplace);
        };
        const auto fmt = filter->GetOutputFormat();
        publish("VpsFilterOutputSubtype", fmt.pixelFormat ? fmt.pixelFormat->name : nullptr);
        VideoRoute route;
        ReadVideoRoute(filter->TerminalPin(), route);
        publish("VpsFilterDownstream", route.adjacent.achName);
        publish("VpsFilterRenderer", route.renderer.achName);
        publish("VpsFilterRendererClsid", route.clsid);

        const std::string sourcePathStr = ConvertWideToUtf8(filter->GetVideoSourcePath().native());
        AVSF_VPS_API->mapSetData(sourceInputs, VPS_VAR_NAME_SOURCE_PATH, sourcePathStr.data(), static_cast<int>(sourcePathStr.size()), dtUtf8, 0);
    }

    AVSF_VPS_SCRIPT_API->setVariables(_vsScript, sourceInputs);
    AVSF_VPS_API->freeMap(sourceInputs);

    _errorString.clear();

    bool toDisconnect = false;
    _sourceRadius = 0;

    if (!FrameServerCommon::GetInstance()._scriptPath.empty()) {
        const std::string utf8Filename = ConvertWideToUtf8(FrameServerCommon::GetInstance()._scriptPath.native());

        if (AVSF_VPS_SCRIPT_API->evaluateFile(_vsScript, utf8Filename.c_str()) == 0) {
            _scriptClip = AVSF_VPS_SCRIPT_API->getOutputNode(_vsScript, 0);

            VSMap *scriptOutputs = AVSF_VPS_API->createMap();
            AVSF_VPS_SCRIPT_API->getVariable(_vsScript, VPS_VAR_NAME_DISCONNECT, scriptOutputs);
            if (AVSF_VPS_API->mapNumElements(scriptOutputs, VPS_VAR_NAME_DISCONNECT) == 1) {
                toDisconnect = AVSF_VPS_API->mapGetInt(scriptOutputs, VPS_VAR_NAME_DISCONNECT, 0, nullptr) != 0;
            }
            if (AVSF_VPS_SCRIPT_API->getVariable(_vsScript, "VpsFilterSourceRadius", scriptOutputs) == 0) {
                _sourceRadius = std::max(0, AVSF_VPS_API->mapGetIntSaturated(scriptOutputs, "VpsFilterSourceRadius", 0, nullptr));
            }
            if (offered && _scriptClip && AVSF_VPS_SCRIPT_API->getVariable(_vsScript, "VpsFilterPackedOutput", scriptOutputs) == 0
                && AVSF_VPS_API->mapGetIntSaturated(scriptOutputs, "VpsFilterPackedOutput", 0, nullptr) == offered) {
                _packedDepth = offered;
                Environment::GetInstance().Log(L"Frelio terminal output: %d-bit", offered);
            }
            AVSF_VPS_API->freeMap(scriptOutputs);
        } else {
            _errorString = AVSF_VPS_SCRIPT_API->getError(_vsScript);
        }
    }

    if (_errorString.empty()) {
        if (_scriptClip == nullptr) {
            _scriptClip = _sourceClip;
            AVSF_VPS_API->addNodeRef(_sourceClip);
        }
    } else {
        const std::string errorScript = std::format("from vapoursynth import core\n\
core.text.Text({}, r'''{}''').set_output()",
                                                    VPS_VAR_NAME_SOURCE_NODE,
                                                    _errorString);
        if (AVSF_VPS_SCRIPT_API->evaluateBuffer(_vsScript, errorScript.c_str(), "VpsFilter_Error") == 0) {
            _scriptClip = AVSF_VPS_SCRIPT_API->getOutputNode(_vsScript, 0);
        } else {
            _scriptClip = _sourceClip;
            AVSF_VPS_API->addNodeRef(_sourceClip);
        }
    }

    if (toDisconnect && !ignoreDisconnect) {
        return false;
    }

    Environment::GetInstance().Log(L"New script clip: %p", _scriptClip);
    const VSVideoInfo *scriptVideoInfo = AVSF_VPS_API->getVideoInfo(_scriptClip);
    _scriptAvgFrameDuration = llMulDiv(scriptVideoInfo->fpsDen, UNITS, scriptVideoInfo->fpsNum, 0);

    return true;
}

auto MainFrameServer::ReloadScript(const AM_MEDIA_TYPE &mediaType, bool ignoreDisconnect) -> bool {
    Environment::GetInstance().Log(L"ReloadScript from main frameserver");

    if (__super::ReloadScript(mediaType, ignoreDisconnect, _filter)) {
        const VSVideoInfo &sourceVideoInfo = FrameServerCommon::GetInstance()._sourceVideoInfo;
        _sourceAvgFrameRate = static_cast<int>(llMulDiv(sourceVideoInfo.fpsNum, FRAME_RATE_SCALE_FACTOR, sourceVideoInfo.fpsDen, 0));
        _sourceAvgFrameDuration = llMulDiv(sourceVideoInfo.fpsDen, UNITS, sourceVideoInfo.fpsNum, 0);
        return true;
    }

    return false;
}

auto AuxFrameServer::ReloadScript(const AM_MEDIA_TYPE &mediaType, bool ignoreDisconnect) -> bool {
    Environment::GetInstance().Log(L"ReloadScript from auxiliary frameserver");

    if (__super::ReloadScript(mediaType, ignoreDisconnect, nullptr)) {
        _scriptVideoInfo = *AVSF_VPS_API->getVideoInfo(_scriptClip);
        StopScript();
        return true;
    }

    return false;
}

auto AuxFrameServer::GetScriptPixelType() const -> uint32_t {
    return AVSF_VPS_API->queryVideoFormatID(_scriptVideoInfo.format.colorFamily,
                                            _scriptVideoInfo.format.sampleType,
                                            _scriptVideoInfo.format.bitsPerSample,
                                            _scriptVideoInfo.format.subSamplingW,
                                            _scriptVideoInfo.format.subSamplingH,
                                            GetVsCore());
}

}
