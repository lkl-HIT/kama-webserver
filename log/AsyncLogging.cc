#include "AsyncLogging.h"
#include <stdio.h>

/*
在传统的同步日志中，每次调用 LOG_INFO << "message"，程序都会立即将日志消息格式化并写入磁盘。磁盘 I/O 操作是相对缓慢的，如果日志量很大，会严重阻塞业务主线程，导致程序性能下降。

异步日志系统通过以下设计思想解决这个问题：

前端-后端分离 (Producer-Consumer Model)：

前端：业务线程（Producer），负责快速生成日志消息，并将其放入内存中的缓冲区。这个过程非常快，几乎没有 I/O 阻塞。
后端：一个专门的日志线程（Consumer），负责从缓冲区中取出日志消息，并批量写入磁盘文件。
双缓冲机制 (Double Buffering)：

为了让前端在缓冲区满时不必等待后端处理，系统准备了两块缓冲区（currentBuffer_ 和 nextBuffer_）。
当前端写满 currentBuffer_ 时，它会立即将这个满的缓冲区交给后端，并切换到 nextBuffer_ 继续写入，从而避免了等待
*/
AsyncLogging::AsyncLogging(const std::string &basename, off_t rollSize, int flushInterval)
    :
      flushInterval_(flushInterval),
      running_(false),
      basename_(basename),
      rollSize_(rollSize),
      thread_(std::bind(&AsyncLogging::threadFunc, this), "Logging"),
      mutex_(),
      cond_(),
      currentBuffer_(new LargeBuffer),
      nextBuffer_(new LargeBuffer),
      buffers_()
{
    currentBuffer_->bzero();
    nextBuffer_->bzero();
    buffers_.reserve(16); // 只维持队列长度2~16.
}

// 调用此函数解决前端把LOG_XXX<<"..."传递给后端，后端再将日志消息写入日志文件
//前端线程调用 append 方法，将日志数据写入缓冲区
//如果当前缓冲区 currentBuffer_ 满了，前端线程会将其转移到 buffers_ 队列，并切换到备用缓冲区 nextBuffer_
void AsyncLogging::append(const char *logline, int len)
{
    std::lock_guard<std::mutex> lg(mutex_);
    // 缓冲区剩余的空间足够写入
    if (currentBuffer_->avail() > static_cast<size_t>(len))
    {
        currentBuffer_->append(logline, len);
    }
    else
    {
        buffers_.push_back(std::move(currentBuffer_));//转移当前Buffer的管理权到buffers_中move后已经是右值引用

        if (nextBuffer_)
        {
            currentBuffer_ = std::move(nextBuffer_);//通过 std::move 将一个对象转化为右值引用，并将其资源转移到另一个对象中
        }
        else
        {
            currentBuffer_.reset(new LargeBuffer);//如果nxtbuffer为空，重新管理新的缓冲区
        }
        currentBuffer_->append(logline, len);
        // 唤醒后端线程写入磁盘
        cond_.notify_one();//生产者--写满了一个buffer后通知
    }
}

//后端线程通过 threadFunc 方法从 buffers_ 队列中取出日志数据，并将其写入磁盘
void AsyncLogging::threadFunc()
{
    // output写入磁盘接口
    LogFile output(basename_, rollSize_);   //维护了一个文件对象封装类，可以滚动的创建新文件，并从前端缓冲区写数据到其为文件对象类设置的缓冲区，并完成刷新等逻辑-日志的写入和滚动
    BufferPtr newbuffer1(new LargeBuffer); // 生成新buffer替换currentbuffer_
    BufferPtr newbuffer2(new LargeBuffer); // 生成新buffer2替换newBuffer_，其目的是为了防止后端缓冲区全满前端无法写入
    newbuffer1->bzero();
    newbuffer2->bzero();
    // 缓冲区数组置为16个，用于和前端缓冲区数组进行交换
    BufferVector buffersToWrite;
    buffersToWrite.reserve(16);
    while (running_)
    {
        {
            // 互斥锁保护这样就保证了其他前端线程无法向前端buffer写入数据
            std::unique_lock<std::mutex> lg(mutex_);
            if (buffers_.empty())
            {
                cond_.wait_for(lg, std::chrono::seconds(3));//等待3秒后自动上锁并执行后续流程-等待前端写入数据
            }
            buffers_.push_back(std::move(currentBuffer_));//也就是这里不管currentBuffer是否写满了，都会将其加入到buffer数组
            currentBuffer_ = std::move(newbuffer1);//空的buffer的资源转移给currentbuffer
            if (!nextBuffer_)
            {
                nextBuffer_ = std::move(newbuffer2);
            }
            buffersToWrite.swap(buffers_);//swap技法，将资源交给本地线程的临时数组
        }
        // 从待写缓冲区取出数据通过LogFile提供的接口写入到磁盘中
        for (auto &buffer : buffersToWrite)
        {
            output.append(buffer->data(), buffer->length());
        }

        if (buffersToWrite.size() > 2)
        {
            buffersToWrite.resize(2);
        }

        if (!newbuffer1)//留两个buffer更新currentBuffer_和nextBuffer_
        {
            newbuffer1 = std::move(buffersToWrite.back());
            buffersToWrite.pop_back();
            newbuffer1->reset();
        }
        if (!newbuffer2)
        {
            newbuffer2 = std::move(buffersToWrite.back());
            buffersToWrite.pop_back();
            newbuffer2->reset();//清空
        }
        buffersToWrite.clear(); // 清空后端缓冲队列
        output.flush();         // 清空文件夹缓冲区
    }
    output.flush(); // 确保一定清空。
}