// 仅交叉生成 Android 静态归档时使用最小 C ABI，最终由目标系统 libc 提供。
#pragma once
#ifdef SC2336_BARE_HEADERS
extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void *calloc(__SIZE_TYPE__,__SIZE_TYPE__);
extern "C" void free(void*);
#else
#include <stdlib.h>
#endif
