#include "main.h"
#include "ts_uart_board.h"
#include "ts_bench.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

TestUart test_usart;
static uint32_t tick, mask;
static bool enabled;
static unsigned error_on_lock;
static const uint8_t id[] = {'I','D'};
static const uint8_t read_first[] = {'M','1',0,0,0,4};
static const uint8_t signature[] = "Starlet HOST RO 1";
static const uint8_t first[] = {0x42,0xc8,0,0};

uint32_t HAL_GetTick(void) { return tick; }
void HAL_NVIC_DisableIRQ(int irq) { assert(irq == USART2_IRQn); enabled = false; }
void HAL_NVIC_ClearPendingIRQ(int irq) { assert(irq == USART2_IRQn && !enabled); }
void HAL_NVIC_SetPriority(int irq, unsigned preempt, unsigned sub)
{
    assert(irq == USART2_IRQn && preempt == 3 && !sub);
}
void HAL_NVIC_EnableIRQ(int irq) { assert(irq == USART2_IRQn); enabled = true; }
uint32_t __get_PRIMASK(void)
{
    /* 送信開始直前のエラー割込みを模擬する。 */
    if (error_on_lock && --error_on_lock == 0) {
        USART2->SR = USART_SR_ORE;
        ts_uart_board_irq();
    }
    return mask;
}
void __disable_irq(void) { mask = 1; }
void __set_PRIMASK(uint32_t value) { mask = value; }
void __DMB(void) {}

static void inject(const uint8_t *data, size_t length)
{
    assert(!mask && enabled && (USART2->CR1 & USART_CR1_RXNEIE));
    for (size_t i = 0; i < length; ++i) {
        USART2->SR = USART_SR_RXNE;
        USART2->DR = data[i];
        ts_uart_board_irq();
    }
}

static size_t drain(uint8_t *out)
{
    size_t n = 0;
    while (USART2->CR1 & USART_CR1_TXEIE) {
        assert(n < TS_BENCH_BLOCK && !mask);
        USART2->SR = USART_SR_TXE;
        ts_uart_board_irq();
        out[n++] = (uint8_t)USART2->DR;
    }
    return n;
}

static void expect(const uint8_t *bytes, size_t length)
{
    ts_uart_board_run();
    uint8_t output[TS_BENCH_BLOCK];
    assert(drain(output) == length);
    if (length) assert(!memcmp(bytes, output, length));
}

static void identify(void)
{
    inject(id, sizeof id);
    expect(signature, sizeof signature - 1);
}

static void require_id(void)
{
    inject(read_first, sizeof read_first);
    expect(NULL, 0);
    identify();
}

static void timeouts(void)
{
    tick = UINT32_MAX - 50;
    inject(id, 1);
    expect(NULL, 0);
    tick += TS_BENCH_GAP_MS - 1;
    inject(id + 1, 1);
    expect(signature, sizeof signature - 1);
    inject(read_first, 3);
    expect(NULL, 0);
    tick += TS_BENCH_GAP_MS;
    inject(read_first + 3, 3);
    expect(NULL, 0);
    require_id();
    tick += TS_BENCH_IDLE_MS - 1;
    inject(read_first, sizeof read_first);
    expect(first, sizeof first);
    tick += TS_BENCH_IDLE_MS;
    expect(NULL, 0);
    require_id();
    inject(read_first, sizeof read_first);
    tick += TS_BENCH_GAP_MS; /* main遅延 */
    expect(NULL, 0);
    require_id();
    inject(read_first, sizeof read_first);
    ts_uart_board_run();
    tick += TS_BENCH_GAP_MS; /* TXEが来ない */
    expect(NULL, 0);
    require_id();
}

static void queued_requests(void)
{
    inject(id, sizeof id);
    inject(read_first, sizeof read_first);
    ts_uart_board_run();
    /* 送信中も受信を続け、未送信の応答を上書きしない。 */
    inject(id, sizeof id);
    expect(signature, sizeof signature - 1);
    expect(first, sizeof first);
    expect(signature, sizeof signature - 1);
    const uint8_t unknown[] = {'W','1',0,0,0,4};
    inject(unknown, sizeof unknown);
    expect(NULL, 0);
    require_id();
    mask = 1;
    ts_uart_board_run();
    assert(mask == 1);
    mask = 0;
}

static void lost_input(void)
{
    inject(read_first, sizeof read_first);
    error_on_lock = sizeof read_first + 1;
    expect(NULL, 0);
    assert(!error_on_lock);
    expect(NULL, 0);
    require_id();
    const uint32_t errors[] = {USART_SR_ORE, USART_SR_NE, USART_SR_FE, USART_SR_PE};
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        inject(read_first, sizeof read_first);
        ts_uart_board_run();
        assert(USART2->CR1 & USART_CR1_TXEIE);
        USART2->SR = errors[i] | USART_SR_RXNE | USART_SR_TXE;
        ts_uart_board_irq();
        expect(NULL, 0);
        require_id();
    }
    for (unsigned i = 0; i < 17; ++i) inject(id, sizeof id);
    expect(NULL, 0);
    require_id();
}

static int replay(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    int ch;
    while ((ch = getchar()) != EOF) {
        uint8_t byte = (uint8_t)ch, out[TS_BENCH_BLOCK];
        inject(&byte, 1);
        ts_uart_board_run();
        size_t n = drain(out);
        if (n && (fwrite(out, 1, n, stdout) != n || fflush(stdout))) return 1;
    }
    return ferror(stdin) ? 1 : 0;
}

int main(int argc, char **argv)
{
    assert(ts_uart_board_init());
    if (argc == 2 && !strcmp(argv[1], "--stdio")) return replay();
    timeouts();
    queued_requests();
    lost_input();
    puts("ts_uart: all checks passed");
    return 0;
}
