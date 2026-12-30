// License: https://github.com/CrendKing/avisynth_filter/blob/master/LICENSE.txt

#pragma once

#include "filter.h"


namespace SynthFilter {

class
#ifdef AVSF_AVISYNTH
    __declspec(uuid("e58206ef-c9f2-4f8c-bf0b-975c28552700"))
#else
    __declspec(uuid("9ed248af-662e-4ed2-a478-12444d239098"))
#endif
        CSynthFilterPropStatus : public CBasePropertyPage {

public:
    CSynthFilterPropStatus(LPUNKNOWN pUnk, HRESULT *phr);

    DISABLE_COPYING(CSynthFilterPropStatus)

private:
    auto OnConnect(IUnknown *pUnk) -> HRESULT override;
    auto OnDisconnect() -> HRESULT override;
    auto OnActivate() -> HRESULT override;
    auto OnApplyChanges() -> HRESULT override;
    auto OnReceiveMessage(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) -> INT_PTR override;

    CSynthFilter *_filter = nullptr;
    bool _isSourcePathSet = false;
};

}
