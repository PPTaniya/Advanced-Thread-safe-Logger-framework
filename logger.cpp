#include <iostream>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <string>
#include <sstream>
#include <fstream>
#include <source_location>
#include <chrono>
#include <iomanip>
#include <vector>
#include <cstdint>
#include <cstddef>


using namespace std;

class AsyncLogger
{
    public:

            enum class Level
            {
                INFO,
                WARNING,
                DEBUG,
                ERROR,
                FATAL
            };

            enum class OverflowPolicy
            {
                BLOCK,
                DROP_OLDEST
            };

            static AsyncLogger& instance()
            {
                static AsyncLogger logger("adas.log",OverflowPolicy::BLOCK);
                return logger;
            }

            AsyncLogger(const AsyncLogger&) = delete;
            AsyncLogger& operator=(const AsyncLogger&) = delete;
            AsyncLogger(AsyncLogger&&) = delete;
            AsyncLogger& operator=(AsyncLogger&&) = delete;

    private:

            static constexpr size_t CAPACITY = 50000;

            struct LogRecord
            {
                uint64_t monotonic_ns{};
                uint64_t wall_ns{};
                uint64_t tid_hash{};
                uint32_t line{};
                Level level{};
                char file_name[64]{};
                char function_name[64]{};
                char message[256]{};
            };

            class LogBuffer
            {
                public: 

                    explicit LogBuffer(size_t cap)
                    {
                        records.reserve(cap);
                    }

                    bool full() const
                    {
                        return records.size() >= records.capacity();
                    }

                    bool empty() const
                    {
                        return records.empty();
                    }

                    void push(LogRecord&& r)
                    {
                        records.push_back(std::move(r));
                    }

                    void clear()
                    {
                        records.clear();
                    }

                    void dropOldest()
                    {
                        if(records.empty())
                            return;
                        
                        records.erase(records.begin());
                    }

                    vector<LogRecord>& data()
                    {
                        return records;
                    }

                    void swap(LogBuffer& other)
                    {
                        records.swap(other.records);
                    }


                private: 

                            vector<LogRecord> records;

            };

    private:

        AsyncLogger(string filename, OverflowPolicy p):active_buffer(CAPACITY), flush_buffer(CAPACITY), policy(p)
        {
            logfile.open(filename,ios::app);

            if(!logfile)
             throw runtime_error("Failed opening logfile");
             
            static char io_buffer[1 << 20];
            
            logfile.rdbuf()->pubsetbuf(io_buffer,sizeof(io_buffer));

            writer_thread = thread(&AsyncLogger::writerLoop,this);

        }

    public:

        void log(Level level, const string& message,source_location loc = source_location::current())
        {
            if(stop_requested.load(memory_order_acquire))
                return;
            
            thread_local bool inside_logger = false;

            if(inside_logger)
            {
                emergencyFallback(message);
                return;
            }

            struct ResetFlag
            {
                bool& flag;

                ~ResetFlag()
                {
                    flag = false;
                }
            };

            inside_logger = true;

            ResetFlag guard{inside_logger};

            LogRecord rec;

            auto mono_now = chrono::steady_clock::now();
            auto wall_now = chrono::system_clock::now();
            rec.monotonic_ns = chrono::duration_cast<chrono::nanoseconds>(mono_now.time_since_epoch()).count();
            rec.wall_ns = chrono::duration_cast<chrono::nanoseconds>(wall_now.time_since_epoch()).count();
            rec.tid_hash = hash<thread::id>{}(this_thread::get_id());
            rec.level = level;
            rec.line = loc.line();

            copySafe(rec.file_name,loc.file_name());
            copySafe(rec.function_name, loc.function_name());
            copySafe(rec.message,message.c_str());

            {
                unique_lock<mutex> lock(queue_mtx);

                if(policy == OverflowPolicy::BLOCK)
                {
                    cv_not_full.wait(lock, [this] { return !active_buffer.full() || stop_requested.load();});
                    
                    if(stop_requested.load())
                        return;
                }
                else
                {
                    if(active_buffer.full())
                    {
                        active_buffer.dropOldest();
                        ++dropped_logs;
                    }
                }

                active_buffer.push(std::move(rec));
                    
            }
            cv_not_empty.notify_one();
            inside_logger = false;

        }

    private:

    void writerLoop()
    {
        while(true)
        {
            {
                unique_lock<mutex> lock(queue_mtx);
                cv_not_empty.wait(lock,[this] {return !active_buffer.empty() || stop_requested.load();});
                if(stop_requested.load() && active_buffer.empty())
                {
                    break;
                }

                active_buffer.swap(flush_buffer);
                
            }

            cv_not_full.notify_all();

            for(const auto& r : flush_buffer.data())
            {
                writeRecord(r);
            }

            flush_buffer.clear();
            logfile.flush();
        }

        logfile.flush();
    }

    void writeRecord(const LogRecord& r)
    {
        logfile << formatWallTime(r.wall_ns) 
                << " [mono=" << r.monotonic_ns << " ns] "
                << "[" << levelString(r.level) << " ] "
                << "[TID " << r.tid_hash <<"] "
                << r.file_name << ":" << r.function_name << ":" << r.line <<":" <<" " 
                << r.message <<"\n";
    }

   std::string formatWallTime(uint64_t ns)
    {
        using namespace std::chrono;

        auto tp = time_point<system_clock, nanoseconds>{nanoseconds{ns}};

        auto sec_tp = time_point_cast<seconds>(tp);

        auto fractional_ns = duration_cast<nanoseconds>(tp - sec_tp).count();

        auto sys_tp = time_point_cast<system_clock::duration>(tp);

        std::time_t tt = system_clock::to_time_t(sys_tp);

        std::tm tmv{};

        #if defined(_WIN32)
            localtime_s(&tmv, &tt);
        #else
            localtime_r(&tt, &tmv);
        #endif

        std::ostringstream oss;

        oss << std::put_time( &tmv, "%Y-%m-%d %H:%M:%S")
            << '.'
            << std::setw(9)
            << std::setfill('0')
            << fractional_ns;

        return oss.str();
    }

    public:

        void stop()
        {
            bool expected = false;

            if(!stop_requested.compare_exchange_strong(expected,true))
            {
                return;
            }

            cv_not_empty.notify_all();
            cv_not_full.notify_all();

            if(writer_thread.joinable())
            {
                writer_thread.join();
            }

            logfile.flush();

        }

        ~AsyncLogger()
        {
            stop();
        }

    private:

            static void copySafe(char* dst, const char* src)
            {
                std::strncpy(dst, src, 63);
                dst[63]='\0';
            }

            void emergencyFallback(const string& msg)
            {
                cerr
                    << "LOGGER RECURSION FALLBACK: "
                    << msg
                    <<endl;
            }  

            static const char* levelString(Level l)
            {
                switch(l)
                {
                    case Level::INFO:
                        return "INFO";

                    case Level::WARNING:
                        return "WARNING";

                    case Level::DEBUG:
                        return "DEBUG";

                    case Level::ERROR:
                        return "ERROR";
                    
                    case Level::FATAL:
                        return "FATAL";
                }

                return "UNKNOWN";
            }

    private:

        LogBuffer active_buffer;
        LogBuffer flush_buffer;
        mutex queue_mtx;
        condition_variable cv_not_full;
        condition_variable cv_not_empty;
        thread writer_thread;
        ofstream logfile;
        atomic<bool> stop_requested = false;
        atomic<uint64_t> dropped_logs = 0;
        OverflowPolicy policy;



};


void worker(int id)
{
    for(int i = 0; i < 10000; ++i)
    {
        AsyncLogger::instance().log(AsyncLogger::Level::INFO, 
                                    "worker " +
                                    std::to_string(id) +
                                    " iteration " +
                                    std::to_string(i));
    }
}

int main()
{

    std::thread t1(worker,1);
    std::thread t2(worker,2);

    t1.join();
    t2.join();

    AsyncLogger::instance().log(AsyncLogger::Level::FATAL, "shutdown marker");

    AsyncLogger::instance().stop();

}
