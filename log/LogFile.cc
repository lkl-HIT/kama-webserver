#include "LogFile.h"
LogFile::LogFile(const std::string &basename,
                 off_t rollsize,
                 int flushInterval,
                 int checkEveryN ) : basename_(basename),
                                           rollsize_(rollsize),
                                           flushInterval_(flushInterval),
                                           checkEveryN_(checkEveryN),
                                           startOfPeriod_(0),
                                           lastRoll_(0),
                                           lastFlush_(0)
{
    // 重新启动时，可能没有log文件，因此在构建logFile对象，直接调用rollfile()创建一个新的log文件
    rollFile();
}
LogFile::~LogFile() = default;
void LogFile::append(const char *data, int len)
{
    std::lock_guard<std::mutex> lg(mutex_);
    appendInlock(data, len);
}
void LogFile::flush()
{
    file_->flush();
}
// 滚动日志
bool LogFile::rollFile()
{
    time_t now = 0;
    std::string filename = getLogFileName(basename_, &now);//生成新的日志文件名
    time_t start = now / kRollPerSeconds_ * kRollPerSeconds_;//计算时间周期起点
    if (now > lastRoll_)    //检查当前时间是否超过上次滚动时间 (lastRoll_)
    {
        lastFlush_ = now;   //更新滚动
        lastRoll_ = now;
        startOfPeriod_ = start;
        // 让file_指向一个名为filename的文件，相当于新建了一个文件，但是rollfile一次就会创建一共file对象去将数据写到日志文件中
        file_.reset(new FileUtil(filename));//指针放弃当前管理的对象，当前管理的对象析构释放，然后由管理一个新的对象
        return true;
    }
    return false;
}
// 日志格式basename+now+".log"
std::string LogFile::getLogFileName(const std::string &basename, time_t *now)
{
    std::string filename;
    filename.reserve(basename.size() + 64);
    filename = basename;

    char timebuf[32];
    struct tm tm;
    *now = time(NULL); // 获取当前时间
    localtime_r(now, &tm);  //转换为本地时间
    strftime(timebuf, sizeof(timebuf), ".%Y%m%d-%H%M%S", &tm);  //格式化时间字符串

    filename += timebuf;
    filename += ".log";
    return filename;
}
void LogFile::appendInlock(const char *data, int len)
{
    file_->append(data, len);

    time_t now = time(NULL); // 当前时间-以秒为单位
    ++count_;

    // 1. 判断是否需要滚动日志
    if (file_->writtenBytes() > rollsize_)//限制文件的大小-大小滚动策略
    {
        rollFile();
    }
    else if (count_ >= checkEveryN_) // 达到写入次数阈值后，进行检查-写次数/周期检查
    {
        count_ = 0;

        // 基于时间周期滚动日志
        time_t thisPeriod = now / kRollPerSeconds_ * kRollPerSeconds_;//得到所属时间周期
        if (thisPeriod != startOfPeriod_)//与起始时间周期比较
        {
            rollFile();
        }
    }

    // 2. 判断是否需要刷新日志（独立的刷新逻辑）--间隔时间检查刷新
    if (now - lastFlush_ > flushInterval_)
    {
        lastFlush_ = now;
        file_->flush();
    }
}

