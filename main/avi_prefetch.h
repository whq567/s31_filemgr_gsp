/*
 * MJPEG AVI 顺序异步预读
 *
 * 在已 seek 的 FIL 当前位置启动后台任务，用 PSRAM 槽缓存后续数据。
 * 调用者必须保持 fp 打开直到 avi_prefetch_close() 返回；本模块不调用 f_close()。
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ff.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct avi_prefetch avi_prefetch_t;

/*
 * 从 fp 当前文件位置开始顺序预读。
 *
 * - fp 必须已由调用者完成 seek；预读期间只能由本模块读取，close 返回前不得
 *   被其他代码读、写、seek 或 f_close。
 * - stop 可传 NULL；否则它指向的变量应在 close 返回前保持有效。*stop 为 true
 *   时后台任务和 next 都会结束。
 * - 创建 4 个 32KiB PSRAM 槽和优先级 4、栈位于内部 RAM 的后台任务。
 * - 所有内存和任务都创建成功后才返回；任何分配/创建失败返回 NULL，不读取 fp，
 *   也不改变其文件位置。
 */
avi_prefetch_t *avi_prefetch_start(FIL *fp, const volatile bool *stop);

/*
 * 阻塞取回下一块，返回字节数；*data 指向只读数据，有效到下一次 next 或 close。
 *
 * - 数据块通常为 32KiB；文件尾部/读错误前可以是非整块，下一次调用返回 0。
 * - 返回 0 表示 EOF、读错误、*stop 或 close；此时 *data 置为 NULL。返回 0 后
 *   再次调用会直接返回 0。
 * - 调用者使用单个读取者；允许另一个任务在 next 阻塞时调用 close，close 会等待
 *   本次 next 退出后再释放。
 * - 不要与 close 并发发起新的 next 调用；p 为 NULL 时返回 0。
 */
size_t avi_prefetch_next(avi_prefetch_t *p, const uint8_t **data);

/*
 * 停止预读并释放全部资源；允许传 NULL。
 *
 * 等待后台任务退出、不再访问 fp/上下文，并等待已进入的 next 退出后，释放任务、
 * 队列、信号量、PSRAM 槽和上下文。不关闭 fp，文件由调用者 f_close()。
 * 应在任务上下文调用，且只调用一次；调用后不要再发起新的 next。
 */
void avi_prefetch_close(avi_prefetch_t *p);

#ifdef __cplusplus
}
#endif
