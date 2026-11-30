
/*
    Kamsi Ozorji & Khoa Bui
    CS 4348: Project 3
    Due Nov 30 2026
    Professor Mingming Chen

    How data moves through the program:
    Stage 1 acquireFilenames -> Buffer 1: "./name" for every entry in the current folder
    Stage 2 filterFiles      -> Buffer 2: names of normal files that pass the filters
    Stage 3 generateLines    -> Buffer 3: one LineRecord for each line of each file
    Stage 4 filterLines      -> Buffer 4: only the lines that contain the search text
    Stage 5 writeResults     prints each match and the total

    Each stage takes items out of its input buffer with pop(). When pop() returns
    false, nothing more is coming, so the stage calls close() on its output buffer.
    That way the stages finish one after another. BoundedBuffer.h explains the buffer.

    To add a stage: give it an input buffer and an output buffer, take items out
    with pop() in a loop, and call close() on the output when pop() returns false.
    Then start its thread in runPipeline.
*/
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

// The command-line arguments after they are checked.
// A filter with no value means it is turned off (-1).
struct SearchOptions
{
    size_t bufferCapacity;
    optional<off_t> minimumFileSize;
    optional<uid_t> ownerId;
    optional<gid_t> groupId;
    string searchText;
};

// One line of a file. Buffers 3 and 4 hold these.
struct LineRecord
{
    string filename;
    size_t lineNumber = 0;
    string text;
};

// Collects errors from the worker threads.
// Stages 2 and 3 report file errors here, and main checks it to pick the exit code.
class ErrorReporter
{
public:
    // Remembers that an error happened and prints the message to stderr.
    // The lock stops two threads from printing on top of each other.
    void report(const string &message)
    {
        errorOccurred.store(true);
        lock_guard<mutex> lock(diagnosticMutex);
        cerr << "pipegrep: " << message << '\n';
    }

    // True if any error was reported. Then the program exits with 1.
    bool hasErrors() const
    {
        return errorOccurred.load();
    }

private:
    // atomic means one thread can set it and another can read it safely, without a lock.
    atomic<bool> errorOccurred{false};
    mutex diagnosticMutex;
};

// Turns text into a whole number from 0 to maximum. Throws an error for anything else, such as "-5", "1.5" or "10abc".
uintmax_t parseNonnegativeInteger(string_view text,
                                  uintmax_t maximum,
                                  const string &argumentName)
{
    // from_chars does not accept a '+' sign, so remove it first.
    if (!text.empty() && text.front() == '+')
    {
        text.remove_prefix(1);
    }

    uintmax_t value = 0;
    if (text.empty())
    {
        throw invalid_argument(argumentName + " must be a nonnegative integer");
    }

    // from_chars stops at the first character that is not a digit. If it stopped
    // before the end, there was extra text like "abc", so the number is rejected.
    const auto result = from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != errc{} || result.ptr != text.data() + text.size() ||
        value > maximum)
    {
        throw invalid_argument(argumentName + " is invalid or out of range");
    }
    return value;
}

// Reads the filesize, uid or gid argument. "-1" means the filter is off (no value).
// Any other number must fit in the type the system uses for it.
template <typename Number>
optional<Number> parseFilter(const char *text, const string &argumentName)
{
    if (string_view(text) == "-1")
    {
        return nullopt;
    }

    const auto maximum = static_cast<uintmax_t>(numeric_limits<Number>::max());
    return static_cast<Number>(parseNonnegativeInteger(text, maximum, argumentName));
}

// Checks all five command-line arguments and returns them.
// Throws an error with a clear message if any of them is wrong.
SearchOptions parseArguments(int argumentCount, char *arguments[])
{
    if (argumentCount != 6)
    {
        throw invalid_argument("expected exactly five arguments");
    }

    SearchOptions options;
    options.bufferCapacity = static_cast<size_t>(parseNonnegativeInteger(arguments[1], numeric_limits<size_t>::max(), "buffsize"));
    if (options.bufferCapacity == 0)
    {
        throw invalid_argument("buffsize must be at least 1");
    }

    options.minimumFileSize = parseFilter<off_t>(arguments[2], "filesize");
    options.ownerId = parseFilter<uid_t>(arguments[3], "uid");
    options.groupId = parseFilter<gid_t>(arguments[4], "gid");
    options.searchText = arguments[5];
    if (options.searchText.empty())
    {
        throw invalid_argument("the search string must not be empty");
    }
    return options;
}

// Turns an errno value into readable text, such as "Permission denied".
string describeSystemError(int errorNumber)
{
    return error_code(errorNumber, generic_category()).message();
}

// Makes unique_ptr close the folder for us, even if stage 1 stops early because of an error.
struct DirectoryCloser
{
    void operator()(DIR *directory) const
    {
        closedir(directory);
    }
};

// Stage 1: lists every entry in the current folder, including hidden ones.
// Sends "./name" for each one to buffer 1. Stage 2 decides which ones are files.
void acquireFilenames(BoundedBuffer<string> &candidatePaths)
{
    unique_ptr<DIR, DirectoryCloser> directory(opendir("."));
    if (!directory)
    {
        const int errorNumber = errno;
        throw runtime_error("cannot open current directory: " +
                            describeSystemError(errorNumber));
    }

    while (true)
    {
        // readdir returns nullptr both at the end and when something goes wrong.
        // errno is the only way to tell which one happened.
        errno = 0;
        const dirent *entry = readdir(directory.get());
        if (entry == nullptr)
        {
            const int errorNumber = errno;
            if (errorNumber != 0)
            {
                throw runtime_error("cannot read current directory: " +
                                    describeSystemError(errorNumber));
            }
            break;
        }

        const string filename(entry->d_name);
        if (filename == "." || filename == "..")
        {
            continue;
        }
        // push only fails if a serious error already closed every buffer, so stop.
        // The other stages use the same check.
        if (!candidatePaths.push("./" + filename))
        {
            return;
        }
    }
    // No more names: tell stage 2 that buffer 1 is finished.
    candidatePaths.close();
}

// Stage 2: keeps only normal files that pass every filter that is turned on,
// and sends them to buffer 2. lstat looks at a shortcut (symbolic link) itself,
// not the file it points to, so shortcuts are skipped.
void filterFiles(BoundedBuffer<string> &candidatePaths,
                 BoundedBuffer<string> &eligiblePaths,
                 const SearchOptions &options, ErrorReporter &errors)
{
    string filename;
    while (candidatePaths.pop(filename))
    {
        struct stat metadata{};
        if (lstat(filename.c_str(), &metadata) != 0)
        {
            const int errorNumber = errno;
            errors.report("cannot inspect " + filename + ": " +
                          describeSystemError(errorNumber));
            continue;
        }

        // Skips folders, symbolic links, FIFOs, sockets and device files.
        if (!S_ISREG(metadata.st_mode))
        {
            continue;
        }
        // The spec says the file must be bigger than filesize, not equal to it.
        if (options.minimumFileSize && metadata.st_size <= *options.minimumFileSize)
        {
            continue;
        }
        if (options.ownerId && metadata.st_uid != *options.ownerId)
        {
            continue;
        }
        if (options.groupId && metadata.st_gid != *options.groupId)
        {
            continue;
        }

        if (!eligiblePaths.push(move(filename)))
        {
            return;
        }
    }
    eligiblePaths.close();
}

// Stage 3: reads each file from buffer 2 and sends each line to buffer 3, numbered from 1
// getline keeps spaces, and it also returns the last line even if it has no newline at the end
// An empty file sends nothing
void generateLines(BoundedBuffer<string> &eligiblePaths,
                   BoundedBuffer<LineRecord> &allLines, ErrorReporter &errors)
{
    string filename;
    while (eligiblePaths.pop(filename))
    {
        // ifstream does not say why it could not open a file, so errno is used for the message.
        errno = 0;
        ifstream inputFile(filename, ios::binary);
        if (!inputFile.is_open())
        {
            const int errorNumber = errno;
            errors.report("cannot open " + filename +
                          (errorNumber ? ": " + describeSystemError(errorNumber) : ""));
            continue;
        }

        size_t lineNumber = 0;
        string lineText;
        while (getline(inputFile, lineText))
        {
            ++lineNumber;
            if (!allLines.push(LineRecord{filename, lineNumber, move(lineText)}))
            {
                return;
            }
        }
        // Reading normally stops at the end of the file. Stopping anywhere else means something went wrong while reading.
        if (inputFile.bad() || !inputFile.eof())
        {
            errors.report("cannot finish reading " + filename);
        }
    }
    allLines.close();
}

// Stage 4: sends only the lines that contain the search text to buffer 4.
// find looks for the exact text, and upper and lower case must match.
// A line is sent once, even if the text appears in it more than once.
void filterLines(BoundedBuffer<LineRecord> &allLines,
                 BoundedBuffer<LineRecord> &matchingLines,
                 const string &searchText)
{
    LineRecord line;
    while (allLines.pop(line))
    {
        if (line.text.find(searchText) != string::npos)
        {
            if (!matchingLines.push(move(line)))
            {
                return;
            }
        }
    }
    matchingLines.close();
}

// Stage 5: the only stage that prints results to standard output.
// Prints each match as ./file(line): text, then the total once buffer 4 is done.
void writeResults(BoundedBuffer<LineRecord> &matchingLines)
{
    size_t matchCount = 0;
    LineRecord line;
    while (matchingLines.pop(line))
    {
        cout << line.filename << '(' << line.lineNumber << "): " << line.text << '\n';
        if (!cout)
        {
            throw runtime_error("cannot write search results");
        }
        ++matchCount;
    }
    cout << "***** You found " << matchCount << " matches *****\n";
    cout.flush();
    if (!cout)
    {
        throw runtime_error("cannot write final summary");
    }
}

// Creates the four buffers and five worker threads, waits for them all to finish, and returns the exit code (1 if any error was reported).
int runPipeline(const SearchOptions &options)
{
    // The buffers are created here so they exist for as long as the threads use them.
    // Each one holds at most buffsize items.
    BoundedBuffer<string> candidatePaths(options.bufferCapacity);
    BoundedBuffer<string> eligiblePaths(options.bufferCapacity);
    BoundedBuffer<LineRecord> allLines(options.bufferCapacity);
    BoundedBuffer<LineRecord> matchingLines(options.bufferCapacity);
    ErrorReporter errors;

    // Only used after a serious error. Closing every buffer wakes up any waiting thread.
    const auto closeAllBuffers = [&]
    {
        candidatePaths.close();
        eligiblePaths.close();
        allLines.close();
        matchingLines.close();
    };

    // Every thread runs its stage through this. If a stage throws an error, it is reported and every buffer is closed, so no other thread is left waiting forever.
    const auto runStage = [&](const char *stageName, auto stageFunction)
    {
        try
        {
            stageFunction();
        }
        catch (const exception &error)
        {
            errors.report(string(stageName) + ": " + error.what());
            closeAllBuffers();
        }
        catch (...)
        {
            errors.report(string(stageName) + ": unknown worker failure");
            closeAllBuffers();
        }
    };

    // Starts as five empty slots, so if one thread fails to start, the ones that
    // did start can still be waited for below.
    array<thread, 5> workers;
    try
    {
        workers[0] = thread(runStage, "filename acquisition", [&]
                            { acquireFilenames(candidatePaths); });
        workers[1] = thread(runStage, "file filtering", [&]
                            { filterFiles(candidatePaths, eligiblePaths, options, errors); });
        workers[2] = thread(runStage, "line generation", [&]
                            { generateLines(eligiblePaths, allLines, errors); });
        workers[3] = thread(runStage, "line filtering", [&]
                            { filterLines(allLines, matchingLines, options.searchText); });
        workers[4] = thread(runStage, "output", [&]
                            { writeResults(matchingLines); });
    }
    catch (const exception &error)
    {
        errors.report(string("cannot create worker thread: ") + error.what());
        closeAllBuffers();
    }

    // The main thread only starts the workers and waits for them; it does no stage work.
    for (thread &worker : workers)
    {
        if (worker.joinable())
        {
            worker.join();
        }
    }
    return errors.hasErrors() ? EXIT_FAILURE : EXIT_SUCCESS;
}

// Checks the arguments, then runs the pipeline. If an argument is wrong, it
// prints how to use the program and exits with 1 before starting any threads.
int main(int argumentCount, char *arguments[])
{
    SearchOptions options;
    try
    {
        options = parseArguments(argumentCount, arguments);
    }
    catch (const exception &error)
    {
        cerr << "pipegrep: " << error.what() << '\n'
             << "Usage: ./pipegrep buffsize filesize uid gid \"string\"\n";
        return EXIT_FAILURE;
    }

    try
    {
        return runPipeline(options);
    }
    catch (const exception &error)
    {
        cerr << "pipegrep: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
