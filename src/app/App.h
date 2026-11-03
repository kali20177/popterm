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

    // initialCommand: "", "show" or "toggle" (first launch of --toggle/--show).
    int run(std::string_view initialCommand);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
