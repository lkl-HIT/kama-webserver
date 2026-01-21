#include <string>

#include <TcpServer.h>
#include <Logger.h>
#include <sys/stat.h>
#include <sstream>
#include <fstream>
#include "AsyncLogging.h"
#include "LFU.h"
#include "memoryPool.h"
// 日志文件滚动大小为1MB (1*1024*1024字节)
static const off_t kRollSize = 1*1024*1024;
class EchoServer
{
public:
    EchoServer(EventLoop *loop, const InetAddress &addr, const std::string &name)
        : server_(loop, addr, name)
        , loop_(loop)
    {
        // 注册回调函数
        server_.setConnectionCallback(
            std::bind(&EchoServer::onConnection, this, std::placeholders::_1));
        
        server_.setMessageCallback(
            std::bind(&EchoServer::onMessage, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3));

        // 设置合适的subloop线程数量
        server_.setThreadNum(3);
    }
    void start()
    {
        server_.start();
    }

private:
    // 连接建立或断开的回调函数
    void onConnection(const TcpConnectionPtr &conn)   
    {
        if (conn->connected())
        {
            LOG_INFO<<"Connection UP :"<<conn->peerAddress().toIpPort().c_str();
        }
        else
        {
            LOG_INFO<<"Connection DOWN :"<<conn->peerAddress().toIpPort().c_str();
        }
    }

    // 可读写事件回调
    void onMessage(const TcpConnectionPtr &conn, Buffer *buf, Timestamp time)
    {
        std::string msg = buf->retrieveAllAsString();//拷贝所有字符得到一个msg
        conn->send(msg);
        // conn->shutdown();   // 关闭写端 底层响应EPOLLHUP => 执行closeCallback_
    }
    TcpServer server_;
    EventLoop *loop_;

};
AsyncLogging* g_asyncLog = NULL;
AsyncLogging * getAsyncLog(){
    return g_asyncLog;
}
 void asyncLog(const char* msg, int len)
{
    AsyncLogging* logging = getAsyncLog();
    if (logging)
    {
        logging->append(msg, len);
    }
}



class HttpEchoServer
{
public:
    HttpEchoServer(EventLoop *loop, const InetAddress &addr, const std::string &name)
        : server_(loop, addr, name),
          loop_(loop)
    {
        // 注册回调函数
        server_.setConnectionCallback(
            std::bind(&HttpEchoServer::onConnection, this, std::placeholders::_1));

        server_.setMessageCallback(
            std::bind(&HttpEchoServer::onMessage, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3));

        // 设置合适的subloop线程数量
        server_.setThreadNum(24);
    }

    void start()
    {
        server_.start();
    }

private:
    // onConnection回调保持不变，用于日志记录
    void onConnection(const TcpConnectionPtr &conn)
    {
        if (conn->connected())
        {
            LOG_INFO << "Connection UP : " << conn->peerAddress().toIpPort().c_str();
        }
        else
        {
            LOG_INFO << "Connection DOWN : " << conn->peerAddress().toIpPort().c_str();
        }
    }

    // 可读写事件回调 - 这是修改的核心
    void onMessage(const TcpConnectionPtr &conn, Buffer *buf, Timestamp time)
    {
        // // 1. 查找HTTP请求头的结束标志 "\r\n\r\n"
        // const char* crlf_crlf = "\r\n\r\n";
        // const char* end_of_headers = std::search(buf->peek(), 
        //                                          static_cast<const char*>(buf->beginWrite()), 
        //                                          crlf_crlf, 
        //                                          crlf_crlf + 4);

        // // 如果没找到完整的HTTP头部，就直接返回，等待更多数据
        // if (end_of_headers == buf->beginWrite())
        // {
        //     return;
        // }

        // // 提取整个HTTP请求（对于wrk的GET请求，这通常就是全部了）
        // size_t request_len = end_of_headers - buf->peek() + 4;
        // std::string http_request = buf->retrieveAsString(request_len);

        // // 2. 构造HTTP响应
        // std::ostringstream response;
        // // 状态行
        // response << "HTTP/1.1 200 OK\r\n";
        // // 响应头
        // response << "Content-Type: text/plain\r\n";
        // response << "Content-Length: " << http_request.length() << "\r\n";
        // // response << "Connection: close\r\n"; // 告诉客户端处理完就关闭
        // // 空行
        // response << "\r\n";
        // // 响应体 (回射收到的HTTP请求)
        // response << http_request;

        // // 3. 发送响应
        // conn->send(response.str());

        // 4. 关闭连接（优雅关闭写端）
        // wrk等压测工具通常会重用连接（Keep-Alive），但对于简单测试，
        // "Connection: close" 并主动shutdown是更简单可靠的实现。
        // conn->shutdown(); 

        // //优化版本
        // size_t request_len = end_of_headers - buf->peek() + 4;
        // const char* request_data_ptr = buf->peek(); // 获取指向请求数据的指针

        // // 2. 构造HTTP响应头
        // //    我们不再使用 ostringstream，而是直接在栈上创建一个小缓冲区来构造
        // //    栈上分配内存比在堆上（new）快得多！
        // char header_buf[128];
        // int header_len = snprintf(header_buf, sizeof(header_buf),
        //                           "HTTP/1.1 200 OK\r\n"
        //                           "Content-Type: text/plain\r\n"
        //                           "Server: KamaWebServer\r\n" // 可以加上服务器名
        //                           "Content-Length: %zu\r\n"
        //                           "\r\n", // 关键的空行
        //                           request_len); // 请求长度也是响应体的长度
        // conn->send(header_buf);
        // conn->send(request_data_ptr);
    
        // buf->retrieve(request_len);


        //第二版优化
            // 1. 接收所有数据，但我们这里不关心请求内容，直接丢弃
        buf->retrieveAll();

        // 2. 准备一个固定的 HTTP 响应
        const char* httpResponse = "HTTP/1.1 200 OK\r\n"
                                   "Content-Length: 13\r\n"
                                   "Content-Type: text/plain\r\n"
                                   "Connection: keep-alive\r\n"
                                   "\r\n"
                                   "Hello, World!";

        // 3. 发送响应
        conn->send(httpResponse);
    }

    TcpServer server_;
    EventLoop *loop_;
};


int main(int argc,char *argv[]) {
    //第一步启动日志，双缓冲异步写入磁盘.
    //创建一个文件夹
    const std::string LogDir="logs";
    mkdir(LogDir.c_str(),0755);
    //使用std::stringstream 构建日志文件夹
    std::ostringstream LogfilePath;
    LogfilePath << LogDir << "/" << ::basename(argv[0]); // 完整的日志文件路径
    AsyncLogging log(LogfilePath.str(), kRollSize);
    g_asyncLog = &log;
    Logger::setOutput(asyncLog); // 为Logger设置输出回调, 重新配接输出位置
    log.start(); // 开启日志后端线程
    //第二步启动内存池和LFU缓存
     // 初始化内存池
    memoryPool::HashBucket::initMemoryPool();
    // 初始化缓存
    const int CAPACITY = 5;  
    KamaCache::KLfuCache<int, std::string> lfu(CAPACITY);
    //第三步启动底层网络模块
    EventLoop loop;
    
    //启动EchoServer
    InetAddress addr(8080);
    EchoServer server(&loop, addr, "EchoServer");

    //启动压测Server
    // InetAddress addr(8080,"0.0.0.0");
    // HttpEchoServer server(&loop, addr, "HttpEchoServer");

    server.start();
 // 主loop开始事件循环  epoll_wait阻塞 等待就绪事件(主loop只注册了监听套接字的fd，所以只会处理新连接事件)
    std::cout << "================================================Start Echo Server================================================" << std::endl;
    loop.loop();
    std::cout << "================================================Stop Echo Server=================================================" << std::endl;
    //结束日志打印
    log.stop();
}