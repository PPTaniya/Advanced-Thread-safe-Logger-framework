# Advanced-Thread-safe-Logger-framework

## Overview

`AsyncLogger` is a thread-safe asynchronous logging framework designed for high-performance multi-threaded applications.

Instead of allowing application threads to write directly to disk, log messages are collected in memory buffers and written by a dedicated background thread.

This approach minimizes contention, reduces latency in application threads, and provides controlled shutdown behavior.

---

# High Level Architecture

```text
+--------------------+
| Application Thread |
+--------------------+
          |
          v
     log()
          |
          v
+--------------------+
| Active Buffer      |
+--------------------+
          |
          | swap
          v
+--------------------+
| Flush Buffer       |
+--------------------+
          |
          v
+--------------------+
| Writer Thread      |
+--------------------+
          |
          v
+--------------------+
| Log File           |
+--------------------+
```

Multiple producer threads generate log messages.

A single consumer thread writes log messages to disk.

---

# Main Features

## Thread Safe

Multiple threads can log simultaneously.

Example:

```cpp
std::thread t1(worker1);
std::thread t2(worker2);
std::thread t3(worker3);
```

All threads safely write into the logger.

Synchronization is handled internally.

---

## Asynchronous Logging

Application threads never perform file I/O.

Instead:

```cpp
logger.log(INFO, "message");
```

stores a log record into memory.

Background thread writes records later.

Benefits:

- Reduced latency
- Improved throughput
- Less blocking
- Better scalability

---

## Double Buffering

Logger uses two buffers:

```cpp
active_buffer
flush_buffer
```

Producer threads write into:

```cpp
active_buffer
```

Writer thread swaps buffers:

```cpp
active_buffer.swap(flush_buffer);
```

and writes flush buffer contents without blocking producers.

Example:

Before:

```text
active_buffer:
A B C D

flush_buffer:
empty
```

After swap:

```text
active_buffer:
empty

flush_buffer:
A B C D
```

Producer threads immediately continue logging.

---

## Singleton Design

Logger instance is globally shared.

Usage:

```cpp
AsyncLogger::instance().log(...);
```

Only one logger exists.

Benefits:

- Single log file
- Single writer thread
- Single configuration
- Simplified shutdown

Thread-safe initialization is guaranteed by C++11.

---

## Overflow Policies

### BLOCK

When buffer becomes full:

```cpp
OverflowPolicy::BLOCK
```

producer threads wait.

No logs are lost.

Suitable when every log message is important.

---

### DROP_OLDEST

When buffer becomes full:

```cpp
OverflowPolicy::DROP_OLDEST
```

oldest log is discarded.

Newest message is preserved.

Suitable for high-frequency logging.

---

# Log Record Structure

Each log message is stored as:

```cpp
struct LogRecord
{
    uint64_t monotonic_ns;
    uint64_t wall_ns;
    uint64_t tid_hash;
    uint32_t line;

    Level level;

    char file_name[64];
    char function_name[64];
    char message[256];
};
```

Contains:

| Field | Purpose |
|---------|---------|
| monotonic_ns | monotonic timestamp |
| wall_ns | wall clock timestamp |
| tid_hash | thread identifier |
| line | source code line |
| level | log severity |
| file_name | source file |
| function_name | function name |
| message | actual log message |

---

# Logging Flow

When:

```cpp
logger.log(INFO, "ECU started");
```

is called:

1. Verify logger is not stopping.
2. Detect recursive logging.
3. Build LogRecord.
4. Acquire queue mutex.
5. Wait if buffer full (BLOCK mode).
6. Insert record into active buffer.
7. Release mutex.
8. Notify writer thread.

---

# Writer Thread Flow

Writer thread executes:

```cpp
writerLoop()
```

continuously.

Steps:

1. Wait until logs arrive.
2. Lock queue.
3. Swap active and flush buffers.
4. Unlock queue.
5. Write flush buffer records to file.
6. Flush file periodically.
7. Repeat.

---

# Thread Safety Mechanisms

## Mutex Protection

Shared buffers are protected by:

```cpp
std::mutex queue_mtx;
```

Ensures only one thread accesses shared buffers at a time.

---

## Atomic Stop Flag

```cpp
std::atomic<bool> stop_requested;
```

Used to coordinate shutdown.

Safe access from multiple threads.

No data race.

---

## Condition Variables

Used for synchronization.

```cpp
cv_not_empty
cv_not_full
```

Purpose:

### cv_not_empty

Wake writer thread when logs arrive.

### cv_not_full

Wake producer threads when buffer space becomes available.

---

# Race Conditions Prevented

## Multiple Producers

Many threads can call:

```cpp
log(...)
```

simultaneously.

Mutex serialization prevents corruption.

---

## Producer vs Writer

Writer swaps buffers while producers push records.

Mutex ensures mutual exclusion.

No race condition.

---

## Shutdown Race

Multiple threads may call:

```cpp
stop();
```

simultaneously.

Handled using:

```cpp
compare_exchange_strong()
```

Only one thread performs shutdown.

---

# Recursion Protection

Logger uses:

```cpp
thread_local bool inside_logger;
```

Purpose:

Prevent infinite recursion.

Example:

```cpp
log()
  -> error
      -> log()
          -> error
              -> log()
```

Without protection:

```text
infinite recursion
stack overflow
```

Protection:

```cpp
if (inside_logger)
{
    emergencyFallback();
    return;
}
```

Stops recursive logging.

---

# Graceful Shutdown

Shutdown procedure:

```cpp
logger.stop();
```

Steps:

1. Set stop flag.
2. Wake waiting producers.
3. Wake writer thread.
4. Flush remaining records.
5. Join writer thread.
6. Close file.

Guarantee:

No queued log messages are lost.

---

# Corner Cases Handled

## Empty Buffer

Writer waits safely.

No underflow.

---

## Full Buffer

Handled using configured overflow policy.

No overflow.

---

## Spurious Wakeups

Condition variables use predicates:

```cpp
wait(lock, predicate);
```

Safe against spurious wakeups.

---

## Lost Wakeups

Predicate-based waiting avoids lost notifications.

---

## Recursive Logging

Protected by thread-local recursion detection.

---

## Double Stop

CAS prevents multiple shutdown execution.

---

## Shutdown During Blocking Wait

Waiting producers are awakened.

Program exits cleanly.

---

## Shutdown While Writer Sleeps

Writer receives notification and exits safely.

---

## Remaining Logs During Shutdown

Writer drains queue before terminating.

---

# Log Format

Example output:

```text
2026-05-27 18:12:15.123456789
[mono=123456789012 ns]
[INFO]
[TID 834756734]
main.cpp:worker:120:
ECU started
```

Contains:

- Wall clock timestamp
- Monotonic timestamp
- Log level
- Thread ID
- Source file
- Function name
- Source line
- Message

---

# Example Usage

## Basic Logging

```cpp
AsyncLogger::instance().log(
    AsyncLogger::Level::INFO,
    "Application started");
```

---

## Multi-threaded Logging

```cpp
void worker(int id)
{
    for(int i=0;i<1000;i++)
    {
        AsyncLogger::instance().log(
            AsyncLogger::Level::DEBUG,
            "worker running");
    }
}
```

---

## Shutdown

```cpp
AsyncLogger::instance().stop();
```

Ensures all messages are written before exit.

---

# Advantages

## Low Latency

Application threads avoid disk writes.

---

## High Throughput

Dedicated writer thread handles I/O.

---

## Thread Safe

Safe for concurrent logging.

---

## Robust Shutdown

No lost logs during normal termination.

---

## Simple API

Single call:

```cpp
logger.log(...)
```

---

## Production-Oriented Features

- Atomic shutdown
- Double buffering
- Condition variables
- Recursion protection
- Overflow handling

---

# Current Limitations

## O(N) DROP_OLDEST

Implementation:

```cpp
records.erase(records.begin());
```

Requires shifting remaining elements.

Complexity:

```text
O(N)
```

A ring buffer would be more efficient.

---

## Fixed Message Sizes

Current limits:

```cpp
file_name      64 bytes
function_name  64 bytes
message       256 bytes
```

Longer strings are truncated.

---

## No Log Rotation

Log file grows indefinitely.

Possible enhancement:

```text
adas.log
adas.log.1
adas.log.2
```

---

## No Log Filtering

Every log level is written.

Potential feature:

```cpp
setMinimumLevel(INFO);
```

---

## No Periodic Flush Control

Flush currently occurs after every batch.

Possible improvement:

- flush every N records
- flush every X milliseconds

---

## No Timestamp Caching

Formatting timestamps is relatively expensive.

Could cache formatted seconds and update only fractional part.

---

# Potential Future Enhancements

## Ring Buffer

Replace vector erase logic.

Complexity:

```text
O(1)
```

---

## Log Rotation

Automatic file rollover.

---

## Runtime Log Levels

Enable:

```cpp
DEBUG
INFO
WARNING
ERROR
FATAL
```

filtering.

---

## Multiple Output Sinks

Support:

- file
- console
- syslog
- network

simultaneously.

---

## Batch Writing

Write multiple records at once.

Improves disk throughput.

---

# Summary

This logger provides:

- Thread-safe asynchronous logging
- Dedicated writer thread
- Double-buffer architecture
- Singleton access
- Atomic shutdown protection
- Recursive logging protection
- Overflow management
- Graceful termination
- High throughput
- Low contention

The design is suitable for embedded systems, automotive software, backend services, and high-performance multi-threaded applications where logging overhead must remain minimal.
