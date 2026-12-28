#include "accessibility.h"

#include <ole2.h>
#include <uiautomation.h>
#include <wrl/implements.h>

#include <algorithm>
#include <optional>

#include "util.h"

namespace {

using namespace Microsoft::WRL;
constexpr int kRoot = -1;

// The window itself (kRoot) or one item in it. Items are looked up on every call,
// because the window rebuilds its list whenever something changes.
class Provider
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IRawElementProviderSimple, IRawElementProviderFragment,
                          IRawElementProviderFragmentRoot, IInvokeProvider, IToggleProvider> {
public:
    Provider(std::shared_ptr<AccessibleHost*> host, int id) : host_(std::move(host)), id_(id) {}

    STDMETHODIMP get_ProviderOptions(ProviderOptions* out) override {
        // COM threading: calls arrive on the window's own thread.
        *out = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }

    STDMETHODIMP GetPatternProvider(PATTERNID pattern, IUnknown** out) override {
        *out = nullptr;
        const auto item = Item();
        if (!item) return S_OK;
        if (pattern == UIA_InvokePatternId && item->kind == AccessibleItem::Kind::Button) {
            *out = static_cast<IInvokeProvider*>(this);
        } else if (pattern == UIA_TogglePatternId && item->kind == AccessibleItem::Kind::Toggle) {
            *out = static_cast<IToggleProvider*>(this);
        }
        if (*out) (*out)->AddRef();
        return S_OK;
    }

    STDMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* out) override {
        VariantInit(out);
        if (!*host_) return UIA_E_ELEMENTNOTAVAILABLE;
        if (id_ == kRoot) return S_OK;  // The window's own details come from its host provider.
        const auto item = Item();
        if (!item) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto flag = [&](bool set) {
            out->vt = VT_BOOL;
            out->boolVal = set ? VARIANT_TRUE : VARIANT_FALSE;
        };
        const bool control = item->kind != AccessibleItem::Kind::Text;
        switch (property) {
            case UIA_NamePropertyId:
                out->vt = VT_BSTR;
                out->bstrVal = SysAllocString(item->name.c_str());
                break;
            case UIA_ControlTypePropertyId:
                out->vt = VT_I4;
                out->lVal = item->kind == AccessibleItem::Kind::Text     ? UIA_TextControlTypeId
                            : item->kind == AccessibleItem::Kind::Toggle ? UIA_CheckBoxControlTypeId
                                                                         : UIA_ButtonControlTypeId;
                break;
            case UIA_IsEnabledPropertyId: flag(item->enabled); break;
            case UIA_IsKeyboardFocusablePropertyId: flag(control && item->enabled); break;
            case UIA_HasKeyboardFocusPropertyId: flag(item->focused); break;
            case UIA_IsOffscreenPropertyId: flag(item->offscreen); break;
            case UIA_IsControlElementPropertyId:
            case UIA_IsContentElementPropertyId: flag(true); break;
        }
        return S_OK;
    }

    STDMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        *out = nullptr;
        if (id_ != kRoot) return S_OK;
        return *host_ ? UiaHostProviderFromHwnd((*host_)->AccessibleWindow(), out) : UIA_E_ELEMENTNOTAVAILABLE;
    }

    STDMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (!*host_) return UIA_E_ELEMENTNOTAVAILABLE;
        const auto items = (*host_)->AccessibleItems();
        if (id_ == kRoot) {
            if (items.empty()) return S_OK;
            if (direction == NavigateDirection_FirstChild) return Give(items.front().id, out);
            if (direction == NavigateDirection_LastChild) return Give(items.back().id, out);
            return S_OK;
        }
        if (direction == NavigateDirection_Parent) return Give(kRoot, out);
        const auto it = std::find_if(items.begin(), items.end(), [&](const auto& i) { return i.id == id_; });
        if (it == items.end()) return UIA_E_ELEMENTNOTAVAILABLE;
        if (direction == NavigateDirection_NextSibling && it + 1 != items.end()) return Give((it + 1)->id, out);
        if (direction == NavigateDirection_PreviousSibling && it != items.begin()) return Give((it - 1)->id, out);
        return S_OK;
    }

    STDMETHODIMP GetRuntimeId(SAFEARRAY** out) override {
        *out = nullptr;
        if (id_ == kRoot) return S_OK;
        *out = SafeArrayCreateVector(VT_I4, 0, 2);
        if (!*out) return E_OUTOFMEMORY;
        const int parts[] = {UiaAppendRuntimeId, id_};
        for (LONG i = 0; i < 2; ++i) SafeArrayPutElement(*out, &i, const_cast<int*>(&parts[i]));
        return S_OK;
    }

    STDMETHODIMP get_BoundingRectangle(UiaRect* out) override {
        *out = {};
        const auto item = Item();
        if (id_ == kRoot) return S_OK;
        if (!item) return UIA_E_ELEMENTNOTAVAILABLE;
        const RECT& r = item->screen;
        *out = {static_cast<double>(r.left), static_cast<double>(r.top), static_cast<double>(r.right - r.left),
                static_cast<double>(r.bottom - r.top)};
        return S_OK;
    }

    STDMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        *out = nullptr;
        return S_OK;
    }

    STDMETHODIMP SetFocus() override {
        if (!*host_) return UIA_E_ELEMENTNOTAVAILABLE;
        if (id_ != kRoot) (*host_)->AccessibleFocus(id_);
        return S_OK;
    }

    STDMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override {
        *out = Make<Provider>(host_, kRoot).Detach();
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (!*host_) return UIA_E_ELEMENTNOTAVAILABLE;
        const POINT at{static_cast<LONG>(x), static_cast<LONG>(y)};
        for (const auto& item : (*host_)->AccessibleItems()) {
            if (!item.offscreen && PtInRect(&item.screen, at)) return Give(item.id, out);
        }
        return S_OK;
    }

    STDMETHODIMP GetFocus(IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (!*host_) return UIA_E_ELEMENTNOTAVAILABLE;
        for (const auto& item : (*host_)->AccessibleItems()) {
            if (item.focused) return Give(item.id, out);
        }
        return S_OK;
    }

    STDMETHODIMP Invoke() override {
        const auto item = Item();
        if (!item) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!item->enabled) return UIA_E_ELEMENTNOTENABLED;
        (*host_)->AccessibleInvoke(id_);
        return S_OK;
    }

    STDMETHODIMP Toggle() override { return Invoke(); }

    STDMETHODIMP get_ToggleState(ToggleState* out) override {
        const auto item = Item();
        if (!item) return UIA_E_ELEMENTNOTAVAILABLE;
        *out = item->on ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }

private:
    std::optional<AccessibleItem> Item() const {
        if (*host_ && id_ != kRoot) {
            for (auto& item : (*host_)->AccessibleItems()) {
                if (item.id == id_) return item;
            }
        }
        return std::nullopt;
    }

    HRESULT Give(int id, IRawElementProviderFragment** out) const {
        *out = Make<Provider>(host_, id).Detach();
        return *out ? S_OK : E_OUTOFMEMORY;
    }

    std::shared_ptr<AccessibleHost*> host_;
    int id_;
};

}  // namespace

Accessibility::Accessibility(AccessibleHost& host) : host_(std::make_shared<AccessibleHost*>(&host)) {}

Accessibility::~Accessibility() {
    if (used_) UiaReturnRawElementProvider((*host_)->AccessibleWindow(), 0, 0, nullptr);  // Tells UIA we are gone.
    *host_ = nullptr;
}

LRESULT Accessibility::OnGetObject(WPARAM wParam, LPARAM lParam) {
    used_ = true;
    const auto root = Make<Provider>(host_, kRoot);
    return root ? UiaReturnRawElementProvider((*host_)->AccessibleWindow(), wParam, lParam, root.Get()) : 0;
}

void Accessibility::FocusMoved(int id) {
    if (!used_ || !UiaClientsAreListening()) return;
    if (const auto item = Make<Provider>(host_, id)) {
        UiaRaiseAutomationEvent(item.Get(), UIA_AutomationFocusChangedEventId);
    }
}

void Accessibility::Announce(const std::wstring& text) {
    if (!used_ || !UiaClientsAreListening()) return;
    const auto root = Make<Provider>(host_, kRoot);
    BSTR message = SysAllocString(text.c_str()), activity = SysAllocString(L"LiteWallpaper.Message");
    if (root && message && activity) {
        UiaRaiseNotificationEvent(root.Get(), NotificationKind_Other, NotificationProcessing_ImportantMostRecent,
                                  message, activity);
    }
    SysFreeString(message);
    SysFreeString(activity);
}
