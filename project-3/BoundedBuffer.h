#ifndef BOUNDED_BUFFER_H
#define BOUNDED_BUFFER_H

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <utility>

// A thread-safe FIFO. Closure preserves queued records and rejects new records.
template <typename Record>
class BoundedBuffer {
public:
    explicit BoundedBuffer(std::size_t capacity) : capacity(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("buffer capacity must be at least 1");
        }
    }

    bool push(Record record) {
        std::unique_lock<std::mutex> lock(bufferMutex);
        spaceAvailable.wait(lock, [this] {
            return closed || records.size() < capacity;
        });

        if (closed) {
            return false;
        }

        records.push(std::move(record));
        lock.unlock();
        dataAvailable.notify_one();
        return true;
    }

    // false means that the buffer is closed AND all queued records are drained.
    bool pop(Record& record) {
        std::unique_lock<std::mutex> lock(bufferMutex);
        dataAvailable.wait(lock, [this] {
            return closed || !records.empty();
        });

        if (records.empty()) {
            return false;
        }

        record = std::move(records.front());
        records.pop();
        lock.unlock();
        spaceAvailable.notify_one();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(bufferMutex);
            closed = true;
        }
        dataAvailable.notify_all();
        spaceAvailable.notify_all();
    }

private:
    std::queue<Record> records;
    const std::size_t capacity;
    std::mutex bufferMutex;
    std::condition_variable spaceAvailable;
    std::condition_variable dataAvailable;
    bool closed = false;
};

#endif
