# Programming Project 3

## CS 4348: Operating Systems

Professor Mingming Chen

Project 3 Team 23

Kamsi Ozorji and Khoa Bui

# Pipelined File Search (pipegrep)

A simplified grep in C++17: five `std::thread` stages joined by four bounded
buffers. Stage 1 lists the directory, 2 filters files, 3 reads lines, 4 keeps
matches, 5 prints them and the count.

## Building and running

```bash
make
cd folder/to/search
/path/to/pipegrep buffsize filesize uid gid "string"
```

Searches the current directory; `-1` turns off a filter. `make clean` removes
the executable.

## Synchronization design

Every buffer is a `BoundedBuffer` (`BoundedBuffer.h`): a `std::queue`, one
`std::mutex`, and condition variables for "space" and "data", always waited on
with a predicate. Buffers 1–2 hold path strings (`./notes.txt`); buffers 3–4
hold `LineRecord` (filename, line number, text).

Critical sections:

- **`push`**: wait for space, then insert, so the buffer cannot overfill.
- **`pop`**: wait for data, then take the front record in one step.
- **`close`**: set `closed` under the lock so no waiting thread misses it.
- **`ErrorReporter::report`**: the `std::cerr` write, so messages do not mix.

No lock is held while reading files, matching or printing, or while waiting on
another buffer.

## Termination and errors

When a stage's `pop` returns false (buffer closed and empty), it closes its
output buffer, so shutdown flows down the pipeline without losing records or
reserving an end-marker value. Bad arguments and unreadable files are reported
on stderr and exit 1; unreadable files are skipped first. A fatal error closes
every buffer so all threads are joined, then exits 1.

## Performance experiment

32 `.txt` files (about 30 KB) in `dataset/`, searched with
`pipegrep <buffsize> -1 -1 -1 "error"` on `giant.utdallas.edu` (GCC 9.3.0,
4 CPUs). Timed with `date +%s.%N`; output written to files outside `dataset/`.

| buffsize | run 1 (ms) | run 2 (ms) | run 3 (ms) | mean (ms) |
| -------- | ---------- | ---------- | ---------- | --------- |
| 1        | 25.0       | 16.5       | 16.8       | 19.4      |
| 10       | 10.1       | 9.6        | 8.5        | 9.4       |
| 100      | 8.8        | 8.4        | 8.6        | 8.6       |

Every run found the same 58 records. Size 1 is about 2.3 times slower because
the producer waits for the consumer after almost every line.

## Adding another worker

A second stage 3 worker would help most, since stage 3 makes one record per
line. Buffer 3 would then have two producers, so only the last one to finish
should close it (tracked with a shared counter).

## Known limitations

- A `\r` from Windows line endings stays in the printed line.
- After a fatal error, stage 5 still prints a summary before exiting 1.
