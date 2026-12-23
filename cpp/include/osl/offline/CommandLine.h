// Command-line handling shared by the tools.
#pragma once
#include <cstdio>
#include <exception>
#include <string>

#include "../Config.h"

namespace osl {

// Walks the arguments: next() gives an option, value() / number() / integer() the value after it.
class Arguments {
public:
    Arguments(int argc, char** argv, int first) : argv_(argv), count_(argc), position_(first) {}

    bool done() const { return position_ >= count_; }
    std::string next() { return option_ = argv_[position_++]; }
    std::string value() {
        if (done())
            throw std::runtime_error("missing value for " + option_);
        return argv_[position_++];
    }
    double number() { return parseNumber(option_, value()); }
    int integer() {
        const double result = number();
        if (result != static_cast<int>(result))
            throw std::runtime_error(option_ + ": expected a whole number");
        return static_cast<int>(result);
    }
    [[noreturn]] void unknown() const { throw std::runtime_error("unknown argument " + option_); }

private:
    char** argv_;
    int count_, position_;
    std::string option_;
};

// Runs a tool's main function; an exception becomes a message and exit code 2.
template <class Run>
int runTool(Run run) {
    try {
        return run();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    }
}

}  // namespace osl
