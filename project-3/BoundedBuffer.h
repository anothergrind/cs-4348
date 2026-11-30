#ifndef BOUNDED_BUFFER_H
#define BOUNDED_BUFFER_H

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <utility>

using namespace std;

/*
 A queue that several threads can use safely. It holds at most capacity items,
 and items come out in the same order they went in.

 pipegrep uses four of these. Each one has one stage putting items in and one
 stage taking them out. The first stage calls push() to add items and close()
 when it has no more. The second stage calls pop() until it returns false, which
 means the buffer is closed and empty, so it knows nothing more is coming.
 No fake "end" item is needed.

 More than one thread can push or pop, but then close() must be called only
 after the last pushing thread is done (for example, by counting them).
*/
template <typename Record>
class BoundedBuffer
{
public:
    // capacity is buffsize from the command line: the most items it can hold at once.
    explicit BoundedBuffer(size_t capacity) : capacity(capacity)
    {
        if (capacity == 0)
        {
            throw invalid_argument("buffer capacity must be at least 1");
        }
    }

    // Adds an item at the back, waiting while the buffer is full.
    // Returns false if the buffer was closed, which only happens after a serious error, so the caller should stop.
    bool push(Record record)
    {
        unique_lock<mutex> lock(bufferMutex);
        // wait() lets go of the lock while sleeping and checks the condition again
        // every time it wakes up, so waking up for no reason does no harm.
        // The thread sleeps instead of looping, so it uses no CPU while it waits.
        spaceAvailable.wait(lock, [this]
                            { return closed || records.size() < capacity; });

        if (closed)
        {
            return false;
        }

        records.push(move(record));
        // Unlock first, so the thread we wake up can take the lock right away.
        lock.unlock();
        dataAvailable.notify_one();
        return true;
    }

    // Takes the oldest item, waiting while the buffer is empty.
    // Returns false only when the buffer is closed and every item has been taken.
    bool pop(Record &record)
    {
        unique_lock<mutex> lock(bufferMutex);
        dataAvailable.wait(lock, [this]
                           { return closed || !records.empty(); });

        // Awake with nothing in the queue means the buffer was closed: nothing more is coming.
        if (records.empty())
        {
            return false;
        }

        record = move(records.front());
        records.pop();
        lock.unlock();
        spaceAvailable.notify_one();
        return true;
    }

    // Marks that no more items will be added. Items already inside can still be taken out.
    // Wakes every waiting thread so it can see the buffer is closed.
    void close()
    {
        // Done while holding the lock, so a thread that is about to wait cannot miss it.
        {
            lock_guard<mutex> lock(bufferMutex);
            closed = true;
        }
        dataAvailable.notify_all();
        spaceAvailable.notify_all();
    }

private:
    // records and closed are shared by threads, so only change them while holding bufferMutex.
    queue<Record> records;
    const size_t capacity;
    mutex bufferMutex;
    condition_variable spaceAvailable;
    condition_variable dataAvailable;
    bool closed = false;
};

#endif
