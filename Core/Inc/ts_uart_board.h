#ifndef TS_UART_BOARD_H
#define TS_UART_BOARD_H
#include <stdbool.h>

/* HALによるUSART2初期化後に一度だけ呼ぶ。以降はベンチがUSART2を占有する。 */
bool ts_uart_board_init(void);
void ts_uart_board_irq(void);
void ts_uart_board_run(void);
#endif
