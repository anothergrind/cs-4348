# Programming Project 3

## CS 4348: Operating Systems

Professor Mingming Chen

Project 3 Team 5

Kamsi Ozorji and Khoa Bui

# Pipelined File Search (pipegrep)

A simplified grep in C++17, built as five `std::thread` stages connected by
four bounded buffers:

```text
Stage 1 -> Buffer 1 -> Stage 2 -> Buffer 2 -> Stage 3 -> Buffer 3 -> Stage 4 -> Buffer 4 -> Stage 5
```

Stage 1 lists the current directory, stage 2 filters files, stage 3 reads
lines, stage 4 keeps matching lines, and stage 5 prints them with the count.

## Building and running

```bash
make
cd folder/to/search
/path/to/pipegrep buffsize filesize uid gid "string"
```

pipegrep searches the current working directory. `filesize`, `uid` and `gid`
can be `-1` to turn that filter off. For example, `../pipegrep 10 100 -1 -1 "error"`
searches files larger than 100 bytes.

`make clean` removes the executable. `edge_cases/` holds a hidden file and an empty file;
running pipegrep there for `"error"` should find 1 match.

## Synchronization design

All four buffers use `BoundedBuffer<Record>` in `BoundedBuffer.h`: a
`std::queue` with one `std::mutex` and two condition variables,
`spaceAvailable` and `dataAvailable`. Every wait uses a predicate, so a thread
rechecks its condition after waking.

- Buffers 1 and 2 hold `std::string` paths such as `./notes.txt`.
- Buffers 3 and 4 hold `LineRecord` (filename, line number, line text).

Critical sections:

- **`push`**: wait for space, check `closed`, insert. The size check and the
  insert must be one step, or two producers could overfill the buffer.
- **`pop`**: wait for data, read the front record and remove it, as one step.
- **`close`**: only sets `closed`. It is done under the lock so a waiting
  thread cannot miss it and sleep forever.
- **`ErrorReporter::report`**: only the `std::cerr` write, so error messages
  from stages 2 and 3 do not mix.

Notifications happen after unlocking. Reading files, matching and printing run
with no lock held, and no thread holds one buffer's lock while waiting on
another.

## Termination and errors

When a stage's input `pop` returns false, it calls `close()` on its output
buffer, and the closure passes down the pipeline. `pop` returns false only when
the buffer is closed and empty, so queued records are never lost. No filename
or line value is used as an end marker.

- **Bad arguments:** usage message on stderr, exit 1, no threads started.
- **A file that cannot be inspected, opened or read:** reported on stderr and
  skipped. The pipeline finishes normally, then exits 1.
- **Fatal errors** (cannot open the directory, cannot create a thread):
  reported, and all four buffers are closed so every thread finishes and is
  joined. Exit 1.

## Performance experiment

- **Dataset:** 30 hand-written `.txt` files in `dataset/`, 813 lines, about 30 KB
- **Command:** `pipegrep <buffsize> -1 -1 -1 "error"`, run inside `dataset/`
- **Environment:** `gcc:13` Docker container (GCC 13.5.0, Debian) on Windows 11, 24 logical CPUs
- **Timing:** wall clock with `date +%s.%N` before and after each run; output written to files in `output/`

| buffsize | run 1 (ms) | run 2 (ms) | run 3 (ms) | mean (ms) |
|---|---|---|---|---|
| 1 | 52.3 | 63.9 | 51.0 | 55.7 |
| 10 | 11.4 | 11.5 | 11.8 | 11.5 |
| 100 | 4.6 | 3.8 | 4.6 | 4.3 |

All nine runs found 57 matches (the same as `grep -cF error`), produced
identical records after sorting, and exited with 0.

Buffer size 1 is about 13 times slower than 100. With one slot, the producer
waits for the consumer after nearly every one of the 813 lines, so each line
costs a wakeup and a context switch. Larger buffers let producers run ahead and
block far less often.

## Adding another worker

We would add a second stage 3 worker. Stage 3 reads every byte and makes one
record per line, while stages 1 and 2 handle only one record per file. Each
worker reads whole files, so line order within a file is kept.

Buffer 2 already works with two consumers, because `close()` wakes every
waiter. Buffer 3 would have two producers, so it must close only after both
finish: keep a count of active producers and let the last one call `close()`.

## Known limitations

- Lines are split on `\n` only, so a `\r` from Windows line endings stays in
  the printed text.
- After a fatal error, stage 5 still prints the summary for the matches that
  got through, then the program exits 1.
- The experiment ran in Docker, not on cs1, cs2 or giant.
