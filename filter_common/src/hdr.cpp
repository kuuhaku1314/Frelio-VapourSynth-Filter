// License: https://github.com/CrendKing/avisynth_filter/blob/master/LICENSE.txt

#include "hdr.h"


namespace SynthFilter {

auto STDMETHODCALLTYPE HDRSideData::StoreSideData(GUID guidType, const BYTE *pData, size_t size) -> HRESULT {
    std::vector<BYTE> *data = GetDataByGUID(guidType);
    if (data == nullptr) {
        return E_FAIL;
    }

    if (!pData || !size || size > data->max_size()) return E_INVALIDARG;
    if ((guidType == IID_MediaSideDataHDR && size < sizeof(MediaSideDataHDR)) ||
        (guidType == IID_MediaSideDataHDRContentLightLevel && size < sizeof(MediaSideDataHDRContentLightLevel)))
        return E_INVALIDARG;
    try {
        data->assign(pData, pData + size);
    } catch (const std::bad_alloc &) {
        return E_OUTOFMEMORY;
    }

    return S_OK;
}

auto STDMETHODCALLTYPE HDRSideData::RetrieveSideData(GUID guidType, const BYTE **pData, size_t *pSize) const -> HRESULT {
    if (pData == nullptr || pSize == nullptr) {
        return E_FAIL;
    }

    const std::vector<BYTE> *data = const_cast<HDRSideData *>(this)->GetDataByGUID(guidType);
    if (data == nullptr || data->empty()) {
        return E_FAIL;
    }

    *pData = data->data();
    *pSize = data->size();
    return S_OK;
}

void HDRSideData::Clear() {
    _hdrData.clear();
    _hdrContentLightLevelData.clear();
    _hdr10PlusData.clear();
    _hdr3DOffsetData.clear();
    _doviRpu.clear();
    _doviMetadata.clear();
    _doviMetadataV2.clear();
}

auto HDRSideData::ReadFrom(IMediaSideData *from) -> void {
    for (const auto &id : {IID_MediaSideDataHDR, IID_MediaSideDataHDRContentLightLevel,
                           IID_MediaSideDataHDR10Plus, IID_MediaSideData3DOffset,
                           IID_MediaSideDataDOVIRPU, IID_MediaSideDataDOVIMetadata, IID_MediaSideDataDOVIMetadataV2}) {
        const BYTE *data = nullptr;
        size_t size = 0;
        if (from->GetSideData(id, &data, &size) == S_OK)
            StoreSideData(id, data, size);
    }
}

auto HDRSideData::WriteTo(IMediaSideData *to) const -> void {
    const auto send = [to](const GUID &id, const std::vector<BYTE> &bytes) {
        if (!bytes.empty()) to->SetSideData(id, bytes.data(), bytes.size());
    };
    send(IID_MediaSideDataHDR, _hdrData);
    send(IID_MediaSideDataHDRContentLightLevel, _hdrContentLightLevelData);
    send(IID_MediaSideDataHDR10Plus, _hdr10PlusData);
    send(IID_MediaSideData3DOffset, _hdr3DOffsetData);
    send(IID_MediaSideDataDOVIRPU, _doviRpu);
    send(IID_MediaSideDataDOVIMetadata, _doviMetadata);
    send(IID_MediaSideDataDOVIMetadataV2, _doviMetadataV2);
}

auto HDRSideData::GetHDRData() const -> std::optional<const BYTE *> {
    if (_hdrData.empty()) {
        return std::nullopt;
    }

    return _hdrData.data();
}

auto HDRSideData::GetHDRContentLightLevelData() const -> std::optional<const BYTE *> {
    if (_hdrContentLightLevelData.empty()) {
        return std::nullopt;
    }

    return _hdrContentLightLevelData.data();
}

auto HDRSideData::GetHDR10PlusData() const -> std::optional<const BYTE *> {
    if (_hdr10PlusData.empty()) {
        return std::nullopt;
    }

    return _hdr10PlusData.data();
}

auto HDRSideData::GetHDR3DOffsetData() const -> std::optional<const BYTE *> {
    if (_hdr3DOffsetData.empty()) {
        return std::nullopt;
    }

    return _hdr3DOffsetData.data();
}

auto HDRSideData::GetDataByGUID(GUID guidType) -> std::vector<BYTE> * {
    if (guidType == IID_MediaSideDataHDR) {
        return &_hdrData;
    }

    if (guidType == IID_MediaSideDataHDRContentLightLevel) {
        return &_hdrContentLightLevelData;
    }

    if (guidType == IID_MediaSideDataHDR10Plus) {
        return &_hdr10PlusData;
    }

    if (guidType == IID_MediaSideData3DOffset) {
        return &_hdr3DOffsetData;
    }

    if (guidType == IID_MediaSideDataDOVIRPU) return &_doviRpu;
    if (guidType == IID_MediaSideDataDOVIMetadata) return &_doviMetadata;
    if (guidType == IID_MediaSideDataDOVIMetadataV2) return &_doviMetadataV2;

    return nullptr;
}

}
