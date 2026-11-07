// Application shell: owns the SDL objects, the terminal session and the event
// loop. All implementation details live in App.cpp.
#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace pt {

class App {
public:
    App();
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // Runs the event loop. Every resource acquired along the way is released
    // before this returns, including on error paths; the App destructor is
    // only a backstop for that teardown, so destroying the App afterwards
    // does not shut anything down a second time.
    // initialCommand: "", "show" or "toggle" (first launch of --toggle/--show).
    int run(std::string_view initialCommand);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
