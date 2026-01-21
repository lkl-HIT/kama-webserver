#include "Logger.h"
#include "CurrentThread.h"

namespace ThreadInfo
{
    thread_local char t_errnobuf[512]; // 每个线程独立的错误信息缓冲
    thread_local char t_timer[64];     // 每个线程独立的时间格式化缓冲区
    thread_local time_t t_lastSecond = 0;  // 每个线程记录上次格式化的时间

}
//在线程独立的错误信息缓冲区中存储错误信息并缓冲区指针
const char *getErrnoMsg(int savedErrno)
{
    return strerror_r(savedErrno, ThreadInfo::t_errnobuf, sizeof(ThreadInfo::t_errnobuf));//标准库函数，将错误码转换为错误信息并存储
}
// 根据Level 返回level_名字-字符串数组
const char *getLevelName[Logger::LogLevel::LEVEL_COUNT]{
    "TRACE ",
    "DEBUG ",
    "INFO  ",
    "WARN  ",
    "ERROR ",
    "FATAL ",
};
/**
 * 默认的日志输出函数
 * 将日志内容写入标准输出流(stdout)
 * @param data 要输出的日志数据
 * @param len 日志数据的长度W
 */
static void defaultOutput(const char *data, int len)    //输出函数，数据输出至标准文件流-终端
{
    fwrite(data, len, sizeof(char), stdout);    //fwrite(data, sizeof(char), len, stdout) stdout是预定义的文件指针，不是文件流(std::ostream)
}//fwrite本身存在缓冲区

/**
 * 默认的刷新函数
 * 刷新标准输出流的缓冲区,确保日志及时输出
 * 在发生错误或需要立即看到日志时会被调用
 */
static void defaultFlush()
{
    fflush(stdout);//刷新文件流的缓冲区，确保文件流输出到目标，stdout的数据不经过页缓存
}
Logger::OutputFunc g_output = defaultOutput;    //静态成员函数必须在类外进行声明和初始化
Logger::FlushFunc g_flush = defaultFlush;       //static 成员变量和方法提供了全局的、可定制的输出和刷新行为

Logger::Impl::Impl(Logger::LogLevel level, int savedErrno, const char *filename, int line)
    : time_(Timestamp::now()),
      stream_(),
      level_(level),
      line_(line),
      basename_(filename)
{
    // 根据时区格式化当前时间字符串, 也是一条log消息的开头
    formatTime();
    // 写入日志等级
    stream_ << GeneralTemplate(getLevelName[level], 6);
    if (savedErrno != 0)
    {
        stream_ << getErrnoMsg(savedErrno) << " (errno=" << savedErrno << ") ";
    }
}
// 根据时区格式化当前时间字符串, 也是一条log消息的开头，获取当前时间戳，将时间信息写入线程独享buffer中，再将信息由buffer拷贝到LogStream的buffer中
void Logger::Impl::formatTime()
{
    Timestamp now = Timestamp::now();
    //计算秒数
    time_t seconds = static_cast<time_t>(now.microSecondsSinceEpoch() / Timestamp::kMicroSecondsPerSecond);
    
    
    //优化-只有跨秒的时候再进行耗时的格式化操作
    if(seconds != ThreadInfo::t_lastSecond)
    {
        //时间转换-线程不安全？内部使用一个全局的互斥锁（mutex）**来保护一个静态的struct tm缓冲区
        struct tm *tm_timer = localtime(&seconds);
        // 写入此线程存储的时间buf中
        snprintf(ThreadInfo::t_timer, sizeof(ThreadInfo::t_timer), "%4d/%02d/%02d %02d:%02d:%02d",
                 tm_timer->tm_year + 1900,
                 tm_timer->tm_mon + 1,
                 tm_timer->tm_mday,
                 tm_timer->tm_hour,
                 tm_timer->tm_min,
                 tm_timer->tm_sec);
        // 更新最后一次时间调用
        ThreadInfo::t_lastSecond = seconds;
    }

    //计算剩余微秒数
    int microseconds = static_cast<int>(now.microSecondsSinceEpoch() % Timestamp::kMicroSecondsPerSecond);
    // muduo使用Fmt格式化整数，这里我们直接写入buf
    char buf[32] = {0};
    snprintf(buf, sizeof(buf), "%06d ", microseconds);//用snprintf往buf中写入

    stream_ << GeneralTemplate(ThreadInfo::t_timer, 17) << GeneralTemplate(buf, 7);//构造为默认模板类，实际为指针和长度，一个能知道数据和长度的类
}
//添加结束后缀
void Logger::Impl::finish()
{
    stream_ << " - " << GeneralTemplate(basename_.data_, basename_.size_)
            << ':' << line_ << '\n';
}

Logger::Logger(const char *filename, int line, LogLevel level) : impl_(level, 0, filename, line)//错误号固定为0，没有实现错误号功能
{
}
Logger::~Logger()
{
    impl_.finish();
    const LogStream::Buffer &buffer = stream().buffer();
    // 输出(默认项终端输出)
    g_output(buffer.data(), buffer.length());
    // FATAL情况终止程序
    if (impl_.level_ == FATAL)
    {
        g_flush();
        abort();
    }
}

void Logger::setOutput(OutputFunc out)
{
    g_output = out;
}

void Logger::setFlush(FlushFunc flush)
{
    g_flush = flush;
}