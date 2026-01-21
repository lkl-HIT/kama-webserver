#pragma once

#include "noncopyable.h"
#include "Thread.h"
#include "FixedBuffer.h"
#include "LogStream.h"
#include "LogFile.h"

#include <vector>
#include <memory>
#include <mutex>
#include <condition_variable>

class AsyncLogging
{
public:
    AsyncLogging(const std::string &basename, off_t rollSize, int flushInterval=3);
    ~AsyncLogging()
    {
        if (running_)
        {
            stop();
        }
    }
    // 前端调用append写入日志--代替原logger中的fwrite，将格式化的日志内容写入缓冲区
    void append(const char *logline, int len);
    void start()
    {
        running_ = true;
        thread_.start();
    }
    void stop()
    {
        running_ = false;
        cond_.notify_one();
    }

private:
    using LargeBuffer = FixedBuffer<kLargeBufferSize>; //kLargeBufferSize 4000000 字节
    using BufferVector = std::vector<std::unique_ptr<LargeBuffer>>;
    // BufferVector::value_type 是 std::vector<std::unique_ptr<Buffer>> 的元素类型，也就是 std::unique_ptr<Buffer>。
    using BufferPtr = BufferVector::value_type;//取类型别名，实际为std::unique_ptr<LargeBuffer>
    void threadFunc();
    const int flushInterval_; // 日志刷新时间
    std::atomic<bool> running_;
    const std::string basename_;
    const off_t rollSize_;
    Thread thread_; //后台日志线程对象
    std::mutex mutex_;  //互斥锁，用于保护所有线程共享的数据（主要是缓冲区）
    std::condition_variable cond_;  //条件变量，用于在前端和后端线程之间进行同步通信
    
    BufferPtr currentBuffer_; // 前端当前正在使用的缓冲区
    BufferPtr nextBuffer_;  // 前端的备用缓冲区
    BufferVector buffers_;  //待写入的缓冲区队列，currentBuffer_ 写满后，会被 std::move 到这个队列中，等待后端线程来取走并写入文件
};