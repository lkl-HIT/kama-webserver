#pragma once

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <errno.h>
#include "LogStream.h"
#include<functional>
#include "Timestamp.h"

#define OPEN_LOGGING

// SourceFile的作用是提取文件名
class SourceFile
{
public:
    explicit SourceFile(const char* filename)
        : data_(filename)
    {
        /**
         * 找出data中出现/最后一次的位置，从而获取具体的文件名
         * 2022/10/26/test.log
         */
        const char* slash = strrchr(filename, '/');
        if (slash)
        {
            data_ = slash + 1;
        }
        size_ = static_cast<int>(strlen(data_));
    }

    const char* data_;
    int size_;
};
class Logger    //封装了一层Impl
{
public:
   enum LogLevel    //定义日志级别
    {
        TRACE,
        DEBUG,
        INFO,   //普通
        WARN,
        ERROR,  //错误
        FATAL,  //致命错误
        LEVEL_COUNT,
    };
    Logger(const char *filename, int line, LogLevel level);
    ~Logger();
    // 流是会改变的
    LogStream& stream() { return impl_.stream_; }


    // 输出函数和刷新缓冲区函数，可以通过静态方法设置logger类的输出和刷新函数->静态回调
    using OutputFunc = std::function<void(const char* msg, int len)>;
    using FlushFunc = std::function<void()>;
    static void setOutput(OutputFunc);
    static void setFlush(FlushFunc);

private:
    class Impl  //日志的实现类
    {
    public:
        using LogLevel=Logger::LogLevel;
        Impl(LogLevel level,int savedErrno,const char *filename, int line);
        void formatTime();
        void finish(); // 添加一条log消息的后缀

        Timestamp time_;
        LogStream stream_;//字符缓冲区
        LogLevel level_;
        int line_;
        SourceFile basename_;
    };

private:
    Impl impl_;
};

// 获取errno信息
const char* getErrnoMsg(int savedErrno);
/**
 * 当日志等级小于对应等级才会输出
 * 比如设置等级为FATAL，则logLevel等级大于DEBUG和INFO，DEBUG和INFO等级的日志就不会输出
 */
#ifdef OPEN_LOGGING
#define LOG_DEBUG Logger(__FILE__, __LINE__, Logger::DEBUG).stream()    //预定义宏，自动填入文件和行号
#define LOG_INFO Logger(__FILE__, __LINE__, Logger::INFO).stream()  //宏定义创建的临时变量，当前语句结束后销毁
#define LOG_WARN Logger(__FILE__, __LINE__, Logger::WARN).stream()  //使用引用绑定（const 或非 const 左值引用），指针存储地址，返回值优化（RVO）可以延长临时对象的生命周期
#define LOG_ERROR Logger(__FILE__, __LINE__, Logger::ERROR).stream()
#define LOG_FATAL Logger(__FILE__, __LINE__, Logger::FATAL).stream()
#else
#define LOG(level) LogStream()
#endif