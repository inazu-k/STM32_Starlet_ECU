#ifndef ENGINE_SYNC_BOARD_H
#define ENGINE_SYNC_BOARD_H

#include "engine_sync_service.h"
#include "injection_sync.h"

/* Bench only: call init after SystemClock_Config and MX_GPIO_Init. */
bool engine_sync_board_init(void);
void engine_sync_board_run(void);
void engine_sync_board_ne_irq(void);
SyncStatus engine_sync_board_status(void);
/* mainで処理済みの論理状態を返す。未処理入力・欠落は同期状態で別途確認する。 */
InjectionSync engine_sync_board_injection_status(void);

#endif
