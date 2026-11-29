#include "BoundedBuffer.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <system_error>
#include <thread>
#include <utility>

struct SearchOptions {
    std::size_t bufferCapacity;
    std::optional<off_t> minimumFileSize;
    std::optional<uid_t> ownerId;
    std::optional<gid_t> groupId;
    std::string searchText;
};

struct LineRecord {
    std::string filename;
    std::size_t lineNumber = 0;
    std::string text;
};

// Workers share only the error flag and serialized diagnostic output here.
class ErrorReporter {
public:
    void report(const std::string& message) {
        errorOccurred.store(true);
        std::lock_guard<std::mutex> lock(diagnosticMutex);
        std::cerr << "pipegrep: " << message << '\n';
    }

    bool hasErrors() const {
        return errorOccurred.load();
    }

private:
    std::atomic<bool> errorOccurred{false};
    std::mutex diagnosticMutex;
};

std::uintmax_t parseNonnegativeInteger(std::string_view text,
                                      std::uintmax_t maximum,
                                      const std::string& argumentName) {
    // from_chars does not accept '+', so handle an optional leading plus here.
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }

    std::uintmax_t value = 0;
    if (text.empty()) {
        throw std::invalid_argument(argumentName + " must be a nonnegative integer");
    }

    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        value > maximum) {
        throw std::invalid_argument(argumentName + " is invalid or out of range");
    }
    return value;
}

template <typename Number>
std::optional<Number> parseFilter(const char* text, const std::string& argumentName) {
    if (std::string_view(text) == "-1") {
        return std::nullopt;
    }

    const auto maximum = static_cast<std::uintmax_t>(std::numeric_limits<Number>::max());
    return static_cast<Number>(parseNonnegativeInteger(text, maximum, argumentName));
}

SearchOptions parseArguments(int argumentCount, char* arguments[]) {
    if (argumentCount != 6) {
        throw std::invalid_argument("expected exactly five arguments");
    }

    SearchOptions options;
    options.bufferCapacity = static_cast<std::size_t>(parseNonnegativeInteger(
        arguments[1], std::numeric_limits<std::size_t>::max(), "buffsize"));
    if (options.bufferCapacity == 0) {
        throw std::invalid_argument("buffsize must be at least 1");
    }

    options.minimumFileSize = parseFilter<off_t>(arguments[2], "filesize");
    options.ownerId = parseFilter<uid_t>(arguments[3], "uid");
    options.groupId = parseFilter<gid_t>(arguments[4], "gid");
    options.searchText = arguments[5];
    if (options.searchText.empty()) {
        throw std::invalid_argument("the search string must not be empty");
    }
    return options;
}

std::string describeSystemError(int errorNumber) {
    return std::error_code(errorNumber, std::generic_category()).message();
}

struct DirectoryCloser {
    void operator()(DIR* directory) const {
        closedir(directory);
    }
};

// Stage 1: enumerate only the current directory, including hidden entries.
void acquireFilenames(BoundedBuffer<std::string>& candidatePaths) {
    std::unique_ptr<DIR, DirectoryCloser> directory(opendir("."));
    if (!directory) {
        const int errorNumber = errno;
        throw std::runtime_error("cannot open current directory: " +
                                 describeSystemError(errorNumber));
    }

    while (true) {
        errno = 0;
        const dirent* entry = readdir(directory.get());
        if (entry == nullptr) {
            const int errorNumber = errno;
            if (errorNumber != 0) {
                throw std::runtime_error("cannot read current directory: " +
                                         describeSystemError(errorNumber));
            }
            break;
        }

        const std::string filename(entry->d_name);
        if (filename == "." || filename == "..") {
            continue;
        }
        if (!candidatePaths.push("./" + filename)) {
            return;
        }
    }
    candidatePaths.close();
}

// Stage 2: lstat identifies symlinks without following their targets.
void filterFiles(BoundedBuffer<std::string>& candidatePaths,
                 BoundedBuffer<std::string>& eligiblePaths,
                 const SearchOptions& options, ErrorReporter& errors) {
    std::string filename;
    while (candidatePaths.pop(filename)) {
        struct stat metadata {};
        if (lstat(filename.c_str(), &metadata) != 0) {
            const int errorNumber = errno;
            errors.report("cannot inspect " + filename + ": " +
                          describeSystemError(errorNumber));
            continue;
        }

        if (!S_ISREG(metadata.st_mode)) {
            continue;
        }
        if (options.minimumFileSize && metadata.st_size <= *options.minimumFileSize) {
            continue;
        }
        if (options.ownerId && metadata.st_uid != *options.ownerId) {
            continue;
        }
        if (options.groupId && metadata.st_gid != *options.groupId) {
            continue;
        }

        if (!eligiblePaths.push(std::move(filename))) {
            return;
        }
    }
    eligiblePaths.close();
}

// Stage 3: getline preserves spaces and returns a final unterminated line.
void generateLines(BoundedBuffer<std::string>& eligiblePaths,
                   BoundedBuffer<LineRecord>& allLines, ErrorReporter& errors) {
    std::string filename;
    while (eligiblePaths.pop(filename)) {
        errno = 0;
        std::ifstream inputFile(filename, std::ios::binary);
        if (!inputFile.is_open()) {
            const int errorNumber = errno;
            errors.report("cannot open " + filename +
                          (errorNumber ? ": " + describeSystemError(errorNumber) : ""));
            continue;
        }

        std::size_t lineNumber = 0;
        std::string lineText;
        while (std::getline(inputFile, lineText)) {
            ++lineNumber;
            if (!allLines.push(LineRecord{filename, lineNumber, std::move(lineText)})) {
                return;
            }
        }
        if (inputFile.bad() || !inputFile.eof()) {
            errors.report("cannot finish reading " + filename);
        }
    }
    allLines.close();
}

// Stage 4: find performs a case-sensitive literal substring search.
void filterLines(BoundedBuffer<LineRecord>& allLines,
                 BoundedBuffer<LineRecord>& matchingLines,
                 const std::string& searchText) {
    LineRecord line;
    while (allLines.pop(line)) {
        if (line.text.find(searchText) != std::string::npos) {
            if (!matchingLines.push(std::move(line))) {
                return;
            }
        }
    }
    matchingLines.close();
}

// Stage 5 is the only stage that writes normal results to standard output.
void writeResults(BoundedBuffer<LineRecord>& matchingLines) {
    std::size_t matchCount = 0;
    LineRecord line;
    while (matchingLines.pop(line)) {
        std::cout << line.filename << '(' << line.lineNumber << "): " << line.text << '\n';
        if (!std::cout) {
            throw std::runtime_error("cannot write search results");
        }
        ++matchCount;
    }
    std::cout << "***** You found " << matchCount << " matches *****\n";
    std::cout.flush();
    if (!std::cout) {
        throw std::runtime_error("cannot write final summary");
    }
}

int runPipeline(const SearchOptions& options) {
    BoundedBuffer<std::string> candidatePaths(options.bufferCapacity);
    BoundedBuffer<std::string> eligiblePaths(options.bufferCapacity);
    BoundedBuffer<LineRecord> allLines(options.bufferCapacity);
    BoundedBuffer<LineRecord> matchingLines(options.bufferCapacity);
    ErrorReporter errors;

    // Used only for fatal failures. Each close takes and releases its own lock.
    const auto closeAllBuffers = [&] {
        candidatePaths.close();
        eligiblePaths.close();
        allLines.close();
        matchingLines.close();
    };

    const auto runStage = [&](const char* stageName, auto stageFunction) {
        try {
            stageFunction();
        } catch (const std::exception& error) {
            errors.report(std::string(stageName) + ": " + error.what());
            closeAllBuffers();
        } catch (...) {
            errors.report(std::string(stageName) + ": unknown worker failure");
            closeAllBuffers();
        }
    };

    // Default-constructed slots let us join workers even if later creation fails.
    std::array<std::thread, 5> workers;
    try {
        workers[0] = std::thread(runStage, "filename acquisition", [&] {
            acquireFilenames(candidatePaths);
        });
        workers[1] = std::thread(runStage, "file filtering", [&] {
            filterFiles(candidatePaths, eligiblePaths, options, errors);
        });
        workers[2] = std::thread(runStage, "line generation", [&] {
            generateLines(eligiblePaths, allLines, errors);
        });
        workers[3] = std::thread(runStage, "line filtering", [&] {
            filterLines(allLines, matchingLines, options.searchText);
        });
        workers[4] = std::thread(runStage, "output", [&] {
            writeResults(matchingLines);
        });
    } catch (const std::exception& error) {
        errors.report(std::string("cannot create worker thread: ") + error.what());
        closeAllBuffers();
    }

    for (std::thread& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    return errors.hasErrors() ? EXIT_FAILURE : EXIT_SUCCESS;
}

int main(int argumentCount, char* arguments[]) {
    SearchOptions options;
    try {
        options = parseArguments(argumentCount, arguments);
    } catch (const std::exception& error) {
        std::cerr << "pipegrep: " << error.what() << '\n'
                  << "Usage: ./pipegrep buffsize filesize uid gid \"string\"\n";
        return EXIT_FAILURE;
    }

    try {
        return runPipeline(options);
    } catch (const std::exception& error) {
        std::cerr << "pipegrep: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
