// Kamsi Ozorji & Khoa Bui
// CS 4348: Project 3
// Due Nov 30 2026
// Professor Mingming Chen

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

using namespace std;

struct SearchOptions {
    size_t bufferCapacity;
    optional<off_t> minimumFileSize;
    optional<uid_t> ownerId;
    optional<gid_t> groupId;
    string searchText;
};

struct LineRecord {
    string filename;
    size_t lineNumber = 0;
    string text;
};

// Workers share only the error flag and serialized diagnostic output here.
class ErrorReporter {
public:
    void report(const string& message) {
        errorOccurred.store(true);
        lock_guard<mutex> lock(diagnosticMutex);
        cerr << "pipegrep: " << message << '\n';
    }

    bool hasErrors() const {
        return errorOccurred.load();
    }

private:
    atomic<bool> errorOccurred{false};
    mutex diagnosticMutex;
};

uintmax_t parseNonnegativeInteger(string_view text,
                                      uintmax_t maximum,
                                      const string& argumentName) {
    // from_chars does not accept '+', so handle an optional leading plus here.
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }

    uintmax_t value = 0;
    if (text.empty()) {
        throw invalid_argument(argumentName + " must be a nonnegative integer");
    }

    const auto result = from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != errc{} || result.ptr != text.data() + text.size() ||
        value > maximum) {
        throw invalid_argument(argumentName + " is invalid or out of range");
    }
    return value;
}

template <typename Number>
optional<Number> parseFilter(const char* text, const string& argumentName) {
    if (string_view(text) == "-1") {
        return nullopt;
    }

    const auto maximum = static_cast<uintmax_t>(numeric_limits<Number>::max());
    return static_cast<Number>(parseNonnegativeInteger(text, maximum, argumentName));
}

SearchOptions parseArguments(int argumentCount, char* arguments[]) {
    if (argumentCount != 6) {
        throw invalid_argument("expected exactly five arguments");
    }

    SearchOptions options;
    options.bufferCapacity = static_cast<size_t>(parseNonnegativeInteger(
        arguments[1], numeric_limits<size_t>::max(), "buffsize"));
    if (options.bufferCapacity == 0) {
        throw invalid_argument("buffsize must be at least 1");
    }

    options.minimumFileSize = parseFilter<off_t>(arguments[2], "filesize");
    options.ownerId = parseFilter<uid_t>(arguments[3], "uid");
    options.groupId = parseFilter<gid_t>(arguments[4], "gid");
    options.searchText = arguments[5];
    if (options.searchText.empty()) {
        throw invalid_argument("the search string must not be empty");
    }
    return options;
}

string describeSystemError(int errorNumber) {
    return error_code(errorNumber, generic_category()).message();
}

struct DirectoryCloser {
    void operator()(DIR* directory) const {
        closedir(directory);
    }
};

// Stage 1: enumerate only the current directory, including hidden entries.
void acquireFilenames(BoundedBuffer<string>& candidatePaths) {
    unique_ptr<DIR, DirectoryCloser> directory(opendir("."));
    if (!directory) {
        const int errorNumber = errno;
        throw runtime_error("cannot open current directory: " +
                                 describeSystemError(errorNumber));
    }

    while (true) {
        errno = 0;
        const dirent* entry = readdir(directory.get());
        if (entry == nullptr) {
            const int errorNumber = errno;
            if (errorNumber != 0) {
                throw runtime_error("cannot read current directory: " +
                                         describeSystemError(errorNumber));
            }
            break;
        }

        const string filename(entry->d_name);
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
void filterFiles(BoundedBuffer<string>& candidatePaths,
                 BoundedBuffer<string>& eligiblePaths,
                 const SearchOptions& options, ErrorReporter& errors) {
    string filename;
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

        if (!eligiblePaths.push(move(filename))) {
            return;
        }
    }
    eligiblePaths.close();
}

// Stage 3: getline preserves spaces and returns a final unterminated line.
void generateLines(BoundedBuffer<string>& eligiblePaths,
                   BoundedBuffer<LineRecord>& allLines, ErrorReporter& errors) {
    string filename;
    while (eligiblePaths.pop(filename)) {
        errno = 0;
        ifstream inputFile(filename, ios::binary);
        if (!inputFile.is_open()) {
            const int errorNumber = errno;
            errors.report("cannot open " + filename +
                          (errorNumber ? ": " + describeSystemError(errorNumber) : ""));
            continue;
        }

        size_t lineNumber = 0;
        string lineText;
        while (getline(inputFile, lineText)) {
            ++lineNumber;
            if (!allLines.push(LineRecord{filename, lineNumber, move(lineText)})) {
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
                 const string& searchText) {
    LineRecord line;
    while (allLines.pop(line)) {
        if (line.text.find(searchText) != string::npos) {
            if (!matchingLines.push(move(line))) {
                return;
            }
        }
    }
    matchingLines.close();
}

// Stage 5 is the only stage that writes normal results to standard output.
void writeResults(BoundedBuffer<LineRecord>& matchingLines) {
    size_t matchCount = 0;
    LineRecord line;
    while (matchingLines.pop(line)) {
        cout << line.filename << '(' << line.lineNumber << "): " << line.text << '\n';
        if (!cout) {
            throw runtime_error("cannot write search results");
        }
        ++matchCount;
    }
    cout << "***** You found " << matchCount << " matches *****\n";
    cout.flush();
    if (!cout) {
        throw runtime_error("cannot write final summary");
    }
}

int runPipeline(const SearchOptions& options) {
    BoundedBuffer<string> candidatePaths(options.bufferCapacity);
    BoundedBuffer<string> eligiblePaths(options.bufferCapacity);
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
        } catch (const exception& error) {
            errors.report(string(stageName) + ": " + error.what());
            closeAllBuffers();
        } catch (...) {
            errors.report(string(stageName) + ": unknown worker failure");
            closeAllBuffers();
        }
    };

    // Default-constructed slots let us join workers even if later creation fails.
    array<thread, 5> workers;
    try {
        workers[0] = thread(runStage, "filename acquisition", [&] {
            acquireFilenames(candidatePaths);
        });
        workers[1] = thread(runStage, "file filtering", [&] {
            filterFiles(candidatePaths, eligiblePaths, options, errors);
        });
        workers[2] = thread(runStage, "line generation", [&] {
            generateLines(eligiblePaths, allLines, errors);
        });
        workers[3] = thread(runStage, "line filtering", [&] {
            filterLines(allLines, matchingLines, options.searchText);
        });
        workers[4] = thread(runStage, "output", [&] {
            writeResults(matchingLines);
        });
    } catch (const exception& error) {
        errors.report(string("cannot create worker thread: ") + error.what());
        closeAllBuffers();
    }

    for (thread& worker : workers) {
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
    } catch (const exception& error) {
        cerr << "pipegrep: " << error.what() << '\n'
                  << "Usage: ./pipegrep buffsize filesize uid gid \"string\"\n";
        return EXIT_FAILURE;
    }

    try {
        return runPipeline(options);
    } catch (const exception& error) {
        cerr << "pipegrep: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
