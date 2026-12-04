# CS/SE 4348-505: Operating Systems Concepts

**Project 3: Pipelined File Search**

Instructor: Mingming Chen\
Assigned on: Friday, November 6, 2026\
Due date: Monday, November 30, 2026, at 11:59 p.m. Central Time

This is a team assignment. Each team should consist of two students. You may continue with your Project 2 partner or choose a different partner. If you have not chosen a partner before November 16, 2026, the instructor may assign one randomly.

Each team must demonstrate its submitted program to the instructor or a TA. Both members must attend and answer independently. A student who misses the demonstration without an approved absence receives no project credit.

Each team must sign up for a project demonstration by 11:59 p.m. (Central Time) of Nov 29th. This deadline applies to all teams equally.

Any sign-up or rescheduling request after the deadline must be made by contacting the instructor or a TA and is subject to availability and approval. All demonstrations will be conducted online. Teams without a confirmed appointment will not be accommodated.

## 1 Objective and Program Interface

Implement a simplified `grep` application using **five worker threads, one per pipeline stage**, connected by **four bounded buffers**. The project practices producer–consumer synchronization, small critical sections, and coordinated termination.

Choose **one** approach for all four buffers: mutexes and condition variables, or semaphores with mutex protection where needed. Standard synchronization primitives are permitted; Peterson and Tournament-Tree locks are not required. There is **no extra credit**.

Name the executable `pipegrep`. Accept exactly five arguments:

```
./pipegrep buffsize filesize uid gid "string"
```

| Argument     | Meaning                                                                                                                 |
| ------------ | ----------------------------------------------------------------------------------------------------------------------- |
| `buffsize`   | Positive integer: maximum records in _each_ buffer, not bytes.                                                          |
| `filesize`   | Nonnegative byte threshold: search only files whose size is _strictly greater_. Use `-1` to disable.                    |
| `uid`, `gid` | Nonnegative numeric owner/group IDs: require an exact match for each enabled filter. Use `-1` to disable either filter. |
| `string`     | Nonempty, case-sensitive literal substring; quote it if it contains spaces.                                             |

All enabled filters apply together. For example, `./pipegrep 10 100 -1 -1 "error"` searches files _larger than_ 100 bytes, regardless of owner/group. Files of exactly 100 bytes are excluded. Characters such as `.`, `*`, and `[` are literal, not regular-expression operators.

## 2 Search Rules and Pipeline

Search **regular files directly inside the current working directory**, including hidden files and files without extensions. Do not recurse into subdirectories or follow symbolic links. Skip directories, symbolic links, FIFOs, sockets, and device files. Use metadata to identify type, size, owner, and group; `lstat()` does not follow symbolic links.

For each eligible file, number lines from **1**. Print and count a matching line **once**, even if it contains multiple occurrences. Preserve its text, including leading/trailing spaces, and process the final line even without a terminating newline. Use dynamically sized storage; do not impose fixed limits on file count, line length, or match count, apart from available resources. Normal grading inputs are ordinary text without embedded null bytes; files remain unchanged during a correctness test, and filenames contain no newline characters.

The main thread must create and join all five workers; it must not replace a pipeline stage. Data flow is:

```
Stage 1 → Buffer 1 → Stage 2 → Buffer 2 → Stage 3
Stage 3 → Buffer 3 → Stage 4 → Buffer 4 → Stage 5
```

| Stage | Task                 | Input and output                                                                                                                                                                   |
| ----- | -------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 1     | Filename acquisition | Enumerate the current directory; send candidate relative paths beginning with `./` to Buffer 1. Enumeration order is unrestricted.                                                 |
| 2     | File filtering       | Read Buffer 1; keep regular files satisfying all enabled filters; send their paths to Buffer 2.                                                                                    |
| 3     | Line generation      | Read paths from Buffer 2; read each file and send **filename, one-based line number, and line text** to Buffer 3. Exclude the terminating newline. Empty files produce no records. |
| 4     | Line filtering       | Read Buffer 3; forward complete records containing the substring to Buffer 4; discard nonmatches.                                                                                  |
| 5     | Output               | Read Buffer 4; print matching records and the final count. Only this stage writes normal results to standard output.                                                               |

## 3 Synchronization and Termination

Each buffer must be a synchronized **FIFO** with capacity `buffsize`. Producers wait when full; consumers wait when empty while more data may arrive. Use blocking semaphore operations or condition-variable waits, **not busy waiting**. Condition-variable waits must recheck their predicate after waking, using a predicate-based wait or a `while` loop. A reusable bounded-buffer class is recommended.

Protect shared buffer state, but keep critical sections small: do not hold a buffer mutex while reading files, matching text, printing, or doing unrelated work. Never hold one buffer's mutex while waiting for another buffer. Avoid data races, lost/duplicate records, and deadlock.

**How will a stage know that its final input has arrived?** Use explicit completion records, buffer closure, or another documented design. Completion must be distinguishable from ordinary data, preserve queued records, and reach every downstream stage so all workers terminate and are joined. Do not reserve an ordinary filename or line value that could be valid input as a completion marker.

Termination must work with buffer capacity 1, no eligible files, empty files, no matching lines, and file-related errors.

## 4 Required Output Format

Print each matching line and then exactly one final summary:

```
./filename(line_number): line text
***** You found N matches *****
```

Use no space before `(` and exactly one separating space after the colon; preserve any additional spaces belonging to the original line. `N` is the number of matching lines printed. Keep the same wording for 0 or 1 match. Results from different files may appear in any order; results within each file must have increasing line numbers. The summary must be the final standard-output line. Send errors to standard error; do not print prompts, timings, progress, or debugging text to standard output.

**Example.** Suppose the directory contains only these two files:

| `alpha.txt`         | `beta.txt`   |
| ------------------- | ------------ |
| `hello world`       | `ERROR`      |
| `an error occurred` | `no problem` |
| `error error`       |              |

```
./pipegrep 2 -1 -1 -1 "error"
```

The output is:

```
./alpha.txt(2): an error occurred
./alpha.txt(3): error error
***** You found 2 matches *****
```

The repeated substring on line 3 counts once; uppercase `ERROR` does not match lowercase `error`.

## 5 Error Handling, Compilation, and Resources

Reject incorrect argument counts, non-integer/out-of-range numeric values, _buffsize_ < 1, negative filter values other than `-1`, and an empty search string. Reject trailing numeric text such as `10abc`; owner/group IDs must fit the corresponding system types. Print a meaningful error or usage message to standard error and return a nonzero status.

If an individual candidate cannot be inspected, opened, or read, report it, continue processing other files, complete the pipeline normally, and return a nonzero status afterward. Already-read lines may remain in the results if a later read fails. For unrecoverable failures, such as failure to open the current directory or create a worker thread, print an error message to standard error and terminate with a nonzero exit status. Sophisticated recovery from resource failures is not required. Successful completion returns **0**, including when there are no matches.

Implement in **C++17** using `std::thread`. Use `std::mutex`/`std::condition_variable`, or POSIX semaphores from `<semaphore.h>` with mutexes as needed. C++20 semaphore classes are not available under C++17. The Makefile must explicitly use:

```
g++ -std=c++17 -pthread
```

`make` must produce `pipegrep` in the project directory; `make clean` must remove build files without deleting source or test data. Run on `cs1.utdallas.edu`, `cs2.utdallas.edu`, or `giant.utdallas.edu`.

Useful references: `opendir`, `readdir`, `lstat`, `stat`, `std::getline`, and `std::string::find`. `grep -nF` can help check literal matches and line numbers; its output and exit conventions differ from this project's requirements.

## 6 Performance Experiment and README

Use the same dataset of **at least 30 text files**, substring, and filter settings to compare buffer capacities **1, 10, and 100**. Run each configuration at least **three times**; report mean wall-clock time and verify identical matching records/counts. A small results table and short explanation are sufficient; larger buffers need not improve performance. State file count, approximate total bytes, environment, timing method, and whether output goes to a terminal or file.

**Keep output files outside the searched directory**, including during experiments, so they are not searched as input. The evaluator does the same.

The README must contain:

1. Team number, both names, and compilation/execution instructions.
2. Synchronization approach, buffer record types, and completion/error strategy.
3. Each critical section, the state/race it protects, and why its contents belong there.
4. The experiment settings, measurements, and observations.
5. Where you would add another worker to improve performance and why; explain the effect on termination if multiple consumers are proposed.
6. Known limitations or bugs.

You do **not** need to implement additional stage workers.

## 7 Automated Evaluation and Demonstration

The test kit builds the submission and invokes the executable from a controlled directory of generated input files. Search the **process's current working directory**, not the executable/source directory. Tests check the interface, invalid arguments, matching/formatting, all file filters, skipped non-regular entries, long/empty files, final lines without newlines, no matches, small buffers, exit status, and termination within the announced time limit. Cross-file result order is ignored; the final summary and within-file line order are checked.

Passing output tests does not prove correct concurrency. Source inspection and demonstration also assess the five-stage design, buffers, critical sections, synchronization, and individual understanding.

Each team has approximately **10 minutes**; no presentation is needed. Compile the submitted version and run selected tests. Each member answers independently about pipeline flow, synchronization, termination, errors, and the code. The evaluator selects who answers and may request a trace, prediction, code location, or small modification. Tests may run beforehand to leave more time for questions. AI, online assistance, and communication with other students are prohibited during the demonstration.

Each member must understand the complete program. Insufficient understanding may lead to an additional individual demonstration and an adjusted individual grade. Missing the demonstration without an approved absence yields no credit.

## 8 Grading and Submission

The project is worth **10 points**: four normally shared implementation points and six individual demonstration points. Teammates may receive different grades.

| Category                                                                                 | Points |
| ---------------------------------------------------------------------------------------- | -----: |
| Correct search behavior and required interface                                           |      2 |
| Pipeline design, synchronization, robustness, README, experiment, and submission quality |      2 |
| Individual demonstration questions                                                       |      6 |
| **Total**                                                                                | **10** |

Correctness/interface scoring: **2** if all core tests pass; **1** if basic search is substantially correct but an important case or filter fails; **0** if the program does not compile, basic search is incorrect, or it consistently hangs. Each student normally answers three questions worth two points each: (1) pipeline/record flow; (2) buffers/synchronization/critical sections; and (3) termination, errors, or performance reasoning. **No extra credit.**

Each member submits the same ZIP through Canvas, named, for example:

```
Team1_MingmingChen_StudentName.zip
```

Include one project folder with all C++ source/header files, the Makefile, and the complete README. Do not submit only an executable: grading uses a fresh source build. Missing files, significant design deviations, or failure to compile using the submitted Makefile may result in deductions.
