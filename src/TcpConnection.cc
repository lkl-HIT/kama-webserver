#include <functional>
#include <string>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <string.h>
#include <netinet/tcp.h>
#include <sys/sendfile.h>
#include <fcntl.h> // for open
#include <unistd.h> // for close

#include <TcpConnection.h>
#include <Logger.h>
#include <Socket.h>
#include <Channel.h>
#include <EventLoop.h>

static EventLoop *CheckLoopNotNull(EventLoop *loop)
{
    if (loop == nullptr)
    {
        LOG_FATAL<<" mainLoop is null!";
    }
    return loop;
}

TcpConnection::TcpConnection(EventLoop *loop,
                             const std::string &nameArg,
                             int sockfd,
                             const InetAddress &localAddr,
                             const InetAddress &peerAddr)
    : loop_(CheckLoopNotNull(loop)) //由Tcpserver通过轮询算法选择一个subloop
    , name_(nameArg)
    , state_(kConnecting)
    , reading_(true)    //默认监听读事件
    , socket_(new Socket(sockfd))   //监听socket ，socket对象和channel对象都是由tcpConnetion来管理的
    , channel_(new Channel(loop, sockfd))
    , localAddr_(localAddr)
    , peerAddr_(peerAddr)
    , highWaterMark_(64 * 1024 * 1024) // 64M
{
    // 下面给channel设置相应的回调函数 poller给channel通知感兴趣的事件发生了 channel会回调相应的回调函数
    //TcpConnection底层的一些处理回调
    channel_->setReadCallback(
        std::bind(&TcpConnection::handleRead, this, std::placeholders::_1));
    channel_->setWriteCallback(
        std::bind(&TcpConnection::handleWrite, this));
    channel_->setCloseCallback(
        std::bind(&TcpConnection::handleClose, this));
    channel_->setErrorCallback(
        std::bind(&TcpConnection::handleError, this));

    LOG_INFO<<"TcpConnection::ctor:["<<name_.c_str()<<"]at fd="<<sockfd;
    socket_->setKeepAlive(true);    //开启保活机制
}

TcpConnection::~TcpConnection()
{
    LOG_INFO<<"TcpConnection::dtor["<<name_.c_str()<<"]at fd="<<channel_->fd()<<"state="<<(int)state_;
}

void TcpConnection::send(const std::string &buf)
{
    if (state_ == kConnected)
    {
        if (loop_->isInLoopThread()) // 这种是对于单个reactor的情况 用户调用conn->send时 loop_即为当前线程，立即执行而不是放到最后的pendingFunctors队列中
        {
            sendInLoop(buf.c_str(), buf.size());
        }
        else
        {
            loop_->runInLoop(   //eventloop的runInloop接口-pendingFunctors
                std::bind(&TcpConnection::sendInLoop, this, buf.c_str(), buf.size()));
        }
    }
}

/**
 * 处理写的回调-每写完-缓存-注册channel事件，写完or高水位-回调
 * 发送数据 应用写的快 而内核发送数据慢 需要把待发送数据写入缓冲区，而且设置了水位回调
 **/
void TcpConnection::sendInLoop(const void *data, size_t len)
{
    ssize_t nwrote = 0;
    size_t remaining = len;
    bool faultError = false;

    if (state_ == kDisconnected) // 之前调用过该connection的shutdown 不能再进行发送了
    {
        LOG_ERROR<<"disconnected, give up writing";
    }

    // 表示channel_第一次开始写数据或者缓冲区没有待发送数据
    if (!channel_->isWriting() && outputBuffer_.readableBytes() == 0)
    {
        nwrote = ::write(channel_->fd(), data, len);    //非阻塞I/O，write() 调用不会等待，而是立即返回，返回的是实际写入的字节数
        if (nwrote >= 0)
        {
            remaining = len - nwrote;
            if (remaining == 0 && writeCompleteCallback_)
            {
                // 既然在这里数据全部发送完成，就不用再给channel设置epollout事件了
                loop_->queueInLoop(
                    std::bind(writeCompleteCallback_, shared_from_this()));//eventloop保证每个回调的原子性，执行完一个回调函数再到另外一个，而不会随意嵌套
            }
        }
        else // nwrote < 0
        {
            nwrote = 0;
            if (errno != EWOULDBLOCK) // EWOULDBLOCK表示非阻塞情况下没有数据后的正常返回 等同于EAGAIN
            {
                LOG_ERROR<<"TcpConnection::sendInLoop";
                if (errno == EPIPE || errno == ECONNRESET) // SIGPIPE RESET
                {
                    faultError = true;
                }
            }
        }
    }
    /**
     * 说明当前这一次write并没有把数据全部发送出去 剩余的数据需要保存到缓冲区当中
     * 然后给channel注册EPOLLOUT事件，Poller发现tcp的发送缓冲区有空间后会通知
     * 相应的sock->channel，调用channel对应注册的writeCallback_回调方法，
     * channel的writeCallback_实际上就是TcpConnection设置的handleWrite回调，
     * 把发送缓冲区outputBuffer_的内容全部发送完成
     **/
    if (!faultError && remaining > 0)
    {
        // 目前发送缓冲区剩余的待发送的数据的长度
        size_t oldLen = outputBuffer_.readableBytes();
        
        /*
        高水位（High Water Mark）回调的触发逻辑，用于防止应用层无限制地向缓冲区写入数据，导致内存耗尽
        oldLen + remaining >= highWaterMark_: 判断将本次剩余数据加入缓冲区后，总数据量是否会达到或超过预设的“高水位”阈值。
        oldLen < highWaterMark_: 确保这个回调只在“跨越”水位线的那一次被触发。如果没有这个条件，只要缓冲区数据高于水位线，每次调用 send 都会触发回调，这是不必要的。
        highWaterMarkCallback_: 检查用户是否设置了高水位回调函数
        */
        if (oldLen + remaining >= highWaterMark_ && oldLen < highWaterMark_ && highWaterMarkCallback_)
        {
            loop_->queueInLoop(
                std::bind(highWaterMarkCallback_, shared_from_this(), oldLen + remaining));//通知上层发送缓冲区快满了
        }
        outputBuffer_.append((char *)data + nwrote, remaining);
        if (!channel_->isWriting())
        {
            channel_->enableWriting(); // 这里一定要注册channel的写事件 否则poller不会给channel通知epollout
        }
    }
}

void TcpConnection::shutdown()
{
    if (state_ == kConnected)
    {
        setState(kDisconnecting);
        loop_->runInLoop(
            std::bind(&TcpConnection::shutdownInLoop, this));
    }
}

void TcpConnection::shutdownInLoop()
{
    if (!channel_->isWriting()) // 说明当前outputBuffer_的数据全部向外发送完成
    {
        socket_->shutdownWrite(); //启用四次挥手关闭
    }
}

// 连接建立
void TcpConnection::connectEstablished()
{
    setState(kConnected);
    channel_->tie(shared_from_this());//为了解决TcpConnection和Channel对象在异步环境下的生命周期安全问题，防止TcpConnection对象在Channel的回调执行过程中被销毁
                                      //每次调用channel中的handleEvent时，都会先提升weak_ptr为shared_ptr，确保TcpConnection对象在回调执行期间不会被销毁
    channel_->enableReading(); // 向poller注册channel的EPOLLIN读事件，开始监听

    // 新连接建立 执行回调--在connectEstablished执行后立即执行用户注册的连接回调
    connectionCallback_(shared_from_this());
}
// 连接销毁
void TcpConnection::connectDestroyed()
{
    if (state_ == kConnected)
    {
        setState(kDisconnected);
        channel_->disableAll(); // 把channel的所有感兴趣的事件从poller中删除掉
        connectionCallback_(shared_from_this());
    }
    channel_->remove(); // 把channel从poller中删除掉
}

// 读是相对服务器而言的 当对端客户端有数据到达 服务器端检测到EPOLLIN 就会触发该fd上的回调 handleRead取读走对端发来的数据
void TcpConnection::handleRead(Timestamp receiveTime)
{
    int savedErrno = 0;
    ssize_t n = inputBuffer_.readFd(channel_->fd(), &savedErrno);//数据已经读到Buffer的缓存区vector内
    if (n > 0) // 有数据到达
    {
        /*
        只有同时满足以下两个条件的对象，才能安全且合法地调用 shared_from_this()
        必须继承自 std::enable_shared_from_this<T>： 这是语法上的要求。如果不继承，类中根本就不会有 shared_from_this() 这个成员函数，代码无法通过编译。
        必须已经被一个 std::shared_ptr 所管理： 这是逻辑上和运行时安全的要求。对象必须已经存在一个“所有者” (shared_ptr)。
        因为只有在第一个 shared_ptr 被创建时，才会生成控制块，并把指向控制块的 weak_ptr “注册”到对象内部的 enable_shared_from_this 部分。
        */

        // 已建立连接的用户有可读事件发生了 调用用户传入的回调操作onMessage shared_from_this就是获取了TcpConnection的智能指针
        messageCallback_(shared_from_this(), &inputBuffer_, receiveTime);//安全地获取并传递当前 TcpConnection 对象自身的 std::shared_ptr 智能指针
                                                                         //防止对象在异步回调中被意外销毁，从而保证生命周期安全
        /*
        多线程两大两大核心问题：数据竞态，生命周期安全，解决-std::shared_ptr
        在内部没有别的方法可以得到一个与外部管理者共享所有权的 shared_ptr，别的方法都会新建控制块-两次释放
        shared_from_this通过shared_from_this内weak_ptr成员找到控制块(weak_ptr的升级)，从而返回一个和外部shared_ptr共享所有权的的shared_ptr
        weak_ptr的构造一般要通过shared_ptr显示或赋值构造
        */
    
    }                                                                    

    else if (n == 0) // 客户端断开
    {
        handleClose();
    }
    else // 出错了
    {
        errno = savedErrno;
        LOG_ERROR<<"TcpConnection::handleRead";
        handleError();
    }
}

/*
前提：上一次调用 sendInLoop 时，数据没有一次性全部发送出去（因为内核的TCP发送缓冲区满了）。
注册：sendInLoop 会将剩余数据存入 outputBuffer_，并调用 channel_->enableWriting()，向 Poller 注册对该socket的 EPOLLOUT (可写) 事件的监听。
触发：当操作系统发现该socket的TCP发送缓冲区有可用空间时，Poller 会被唤醒，并通知对应的 Channel。
回调：Channel 发现是可写事件，于是调用它预先设置好的写回调，也就是我们正在分析的 TcpConnection::handleWrite 函数。
总结：handleWrite 的核心任务就是，在socket可写时，继续发送 outputBuffer_ 中暂存的、上次没发完的数据。
*/

void TcpConnection::handleWrite()
{
    if (channel_->isWriting())  //当前对可写感兴趣->sendInloop数据没发完，已移动至缓冲区->可写后重新执行回调
    {
        int savedErrno = 0;
        ssize_t n = outputBuffer_.writeFd(channel_->fd(), &savedErrno);
        if (n > 0)
        {
            outputBuffer_.retrieve(n);//从缓冲区读取reable区域的数据移动readindex下标
            if (outputBuffer_.readableBytes() == 0)//确定outputBuffer_缓冲区中没有数据了，都写入socket了，调用写完成回调，否则接着监听相关事件
            {
                channel_->disableWriting();
                if (writeCompleteCallback_)
                {
                    // TcpConnection对象在其所在的subloop中 向pendingFunctors_中加入回调
                    //精妙的防御性编程实践，它保证了无论用户提供多么“危险”的回调，网络库本身的健壮性都不会受到影响
                    loop_->queueInLoop(
                        std::bind(writeCompleteCallback_, shared_from_this()));
                }
                if (state_ == kDisconnecting)
                {
                    shutdownInLoop(); // 在当前所属的loop中把TcpConnection删除掉
                }
            }
        }
        else
        {
            LOG_ERROR<<"TcpConnection::handleWrite";
        }
    }
    else
    {
        LOG_ERROR<<"TcpConnection fd="<<channel_->fd()<<"is down, no more writing";
    }
}

void TcpConnection::handleClose()
{
    LOG_INFO<<"TcpConnection::handleClose fd="<<channel_->fd()<<"state="<<(int)state_;
    setState(kDisconnected);
    channel_->disableAll();

    TcpConnectionPtr connPtr(shared_from_this());//延长TcpConnection的生命周期，防止在回调中被销毁
    connectionCallback_(connPtr); // 连接回调
    closeCallback_(connPtr);      // 执行关闭连接的回调 执行的是TcpServer::removeConnection回调方法   // must be the last line
}

void TcpConnection::handleError()
{
    int optval;
    socklen_t optlen = sizeof optval;
    int err = 0;
    if (::getsockopt(channel_->fd(), SOL_SOCKET, SO_ERROR, &optval, &optlen) < 0)
    {
        err = errno;
    }
    else
    {
        err = optval;
    }
    LOG_ERROR<<"TcpConnection::handleError name:"<<name_.c_str()<<"- SO_ERROR:%"<<err;
}

// 新增的零拷贝发送函数-其实就是底层调用sendFile函数而不是sendInLoop函数-只有磁盘到内核缓冲区，缓存区到TCP发送缓冲区两次拷贝，减少了两次用户的拷贝
void TcpConnection::sendFile(int fileDescriptor, off_t offset, size_t count) {
    if (connected()) {
        if (loop_->isInLoopThread()) { // 判断当前线程是否是loop循环的线程
            sendFileInLoop(fileDescriptor, offset, count);
        }else{ // 如果不是，则唤醒运行这个TcpConnection的线程执行Loop循环
            loop_->runInLoop(
                std::bind(&TcpConnection::sendFileInLoop, shared_from_this(), fileDescriptor, offset, count));
        }
    } else {
        LOG_ERROR<<"TcpConnection::sendFile - not connected";
    }
}

// 在事件循环中执行sendfile
void TcpConnection::sendFileInLoop(int fileDescriptor, off_t offset, size_t count) {
    ssize_t bytesSent = 0; // 发送了多少字节数
    size_t remaining = count; // 还要多少数据要发送
    bool faultError = false; // 错误的标志位

    if (state_ == kDisconnecting) { // 表示此时连接已经断开就不需要发送数据了
        LOG_ERROR<<"disconnected, give up writing";
        return;
    }

    // 表示Channel第一次开始写数据且outputBuffer缓冲区中没有数据
    if (!channel_->isWriting() && outputBuffer_.readableBytes() == 0) {
        bytesSent = sendfile(socket_->fd(), fileDescriptor, &offset, remaining);
        if (bytesSent >= 0) {
            remaining -= bytesSent;
            if (remaining == 0 && writeCompleteCallback_) {
                // remaining为0意味着数据正好全部发送完，就不需要给其设置写事件的监听。
                loop_->queueInLoop(std::bind(writeCompleteCallback_, shared_from_this()));
            }
        } else { // bytesSent < 0
            if (errno != EWOULDBLOCK) { // 如果是非阻塞没有数据返回错误这个是正常显现等同于EAGAIN，否则就异常情况
                LOG_ERROR<<"TcpConnection::sendFileInLoop";
            }
            if (errno == EPIPE || errno == ECONNRESET) {
                faultError = true;
            }
        }
    }
    // 处理剩余数据
    if (!faultError && remaining > 0) {
        // 继续发送剩余数据--将该回调放入pendingFunctors_中继续执行
        loop_->queueInLoop(
            std::bind(&TcpConnection::sendFileInLoop, shared_from_this(), fileDescriptor, offset, remaining));
    }
}