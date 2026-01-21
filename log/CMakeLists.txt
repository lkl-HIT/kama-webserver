#获取当前目录下的所有源文件项目
file(GLOB LOG_FILE ${CMAKE_CURRENT_SOURCE_DIR}/*cc)#动态取出当前目录下的所有.cc源文件，并存入变量LOG_FILE中

#创建静态库或共享库
add_library(log_lib SHARED ${LOG_FILE})#编译为动态库log_lib