#include "ts_uart_board.h"
#include "ts_bench.h"
#include "main.h"

enum { RX_CAPACITY = 32 };
typedef struct { uint32_t tick; uint8_t byte; } RxByte;

static TsBench bench;
static volatile RxByte rx[RX_CAPACITY];
static volatile unsigned head, tail, count;
static volatile bool loss;
static uint8_t tx[TS_BENCH_BLOCK];
static volatile unsigned sent, pending;
static uint32_t tx_start;

static void cancel_tx(void)
{
    USART2->CR1 &= ~USART_CR1_TXEIE;
    pending = 0;
}

bool ts_uart_board_init(void)
{
    HAL_NVIC_DisableIRQ(USART2_IRQn);
    cancel_tx();
    if (!ts_bench_init(&bench)) return false;
    head = tail = count = 0;
    loss = false;
    /* STM32F4ではSR→DRの順で読み、起動前の残留データとエラーを解除する。 */
    (void)USART2->SR;
    (void)USART2->DR;
    HAL_NVIC_ClearPendingIRQ(USART2_IRQn);
    HAL_NVIC_SetPriority(USART2_IRQn, 3, 0);
    USART2->CR1 |= USART_CR1_RXNEIE;
    HAL_NVIC_EnableIRQ(USART2_IRQn);
    return true;
}

void ts_uart_board_irq(void)
{
    const uint32_t errors = USART_SR_ORE | USART_SR_NE | USART_SR_FE | USART_SR_PE;
    uint32_t status = USART2->SR;
    if (status & (USART_SR_RXNE | errors)) {
        uint8_t byte = (uint8_t)USART2->DR;
        if (loss || (status & errors) || count == RX_CAPACITY) {
            loss = true;
            cancel_tx();
            return;
        }
        rx[head] = (RxByte){HAL_GetTick(), byte};
        head = (head + 1U) % RX_CAPACITY;
        ++count;
    }
    if ((status & USART_SR_TXE) && pending) {
        USART2->DR = tx[sent++];
        if (--pending == 0) cancel_tx();
    }
}

/* 受信の取出しと送信開始のみ短時間排他。表検証・要求処理は割込み許可中。 */
void ts_uart_board_run(void)
{
    for (unsigned i = 0; i < RX_CAPACITY; ++i) {
        uint32_t key = __get_PRIMASK();
        __disable_irq();
        uint32_t now = HAL_GetTick();
        if (loss || (pending && now - tx_start >= TS_BENCH_GAP_MS) ||
            (count && now - rx[tail].tick >= TS_BENCH_GAP_MS)) {
            cancel_tx();
            count = 0;
            tail = head;
            loss = false;
            __set_PRIMASK(key);
            ts_bench_reset(&bench);
            return;
        }
        if (pending || !count) {
            bool empty = !count;
            __set_PRIMASK(key);
            if (empty) ts_bench_poll(&bench, now);
            return;
        }
        RxByte input = rx[tail];
        tail = (tail + 1U) % RX_CAPACITY;
        --count;
        __set_PRIMASK(key);

        size_t n = ts_bench_receive(&bench, input.byte, input.tick, tx);
        if (!n) continue;
        key = __get_PRIMASK();
        __disable_irq();
        /* 応答準備中の欠落を見落とさず、送信中はtxを次の要求に使わない。 */
        if (!loss) {
            tx_start = HAL_GetTick();
            sent = 0;
            __DMB();
            pending = (unsigned)n;
            USART2->CR1 |= USART_CR1_TXEIE;
        }
        __set_PRIMASK(key);
        return;
    }
}
