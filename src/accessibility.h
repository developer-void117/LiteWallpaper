#pragma once
#include <windows.h>

#include <memory>
#include <string>
#include <vector>

// What a screen reader can see and use in the main window.
struct AccessibleItem {
    enum class Kind { Button, Toggle, Text };
    int id = 0;
    Kind kind = Kind::Text;
    std::wstring name;
    RECT screen{};
    bool enabled = true;
    bool focused = false;
    bool on = false;
    bool offscreen = false;
};

class AccessibleHost {
public:
    virtual HWND AccessibleWindow() const = 0;
    virtual std::vector<AccessibleItem> AccessibleItems() const = 0;
    virtual void AccessibleInvoke(int id) = 0;
    virtual void AccessibleFocus(int id) = 0;

protected:
    ~AccessibleHost() = default;
};

// Connects the window to UI Automation. Costs nothing until a screen reader asks.
class Accessibility {
public:
    explicit Accessibility(AccessibleHost& host);
    ~Accessibility();
    LRESULT OnGetObject(WPARAM wParam, LPARAM lParam);
    void FocusMoved(int id);
    void Announce(const std::wstring& text);

private:
    std::shared_ptr<AccessibleHost*> host_;  // Null once the window is gone; screen readers may still hold on.
    bool used_ = false;
};
