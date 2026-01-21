#include <stdlib.h>

#include <Poller.h>
#include <EPollPoller.h>

Poller *Poller::newDefaultPoller(EventLoop *loop)//工厂模式
{                                                //在基类中设计一个返回基类指针/引用的静态函数，
    if (::getenv("MUDUO_USE_POLL"))              //函数内部封装了继承系的构造函数
    {
        return nullptr; // 生成poll的实例
    }
    else
    {
        return new EPollPoller(loop); // 生成epoll的实例
    }
}