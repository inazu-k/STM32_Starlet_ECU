#ifndef TEST_MAIN_H
#define TEST_MAIN_H
#include <stdint.h>
typedef struct { unsigned id; } ADC_HandleTypeDef;
typedef struct { uint32_t Channel, Rank, SamplingTime; } ADC_ChannelConfTypeDef;
typedef enum { HAL_OK, HAL_ERROR } HAL_StatusTypeDef;
#define ADC_CHANNEL_13 13U
#define ADC_CHANNEL_14 14U
#define ADC_CHANNEL_6 6U
#define ADC_CHANNEL_7 7U
#define ADC_SAMPLETIME_480CYCLES 480U
HAL_StatusTypeDef HAL_ADC_ConfigChannel(ADC_HandleTypeDef *, ADC_ChannelConfTypeDef *);
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *);
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *, uint32_t);
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *);
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *);
uint32_t HAL_GetTick(void);

/* USART2割込みをホストで1イベントずつ発生させる。 */
typedef struct { volatile uint32_t SR, DR, CR1; } TestUart;
extern TestUart test_usart;
#define USART2 (&test_usart)
enum {
    USART2_IRQn = 38, USART_SR_PE = 1, USART_SR_FE = 2, USART_SR_NE = 4,
    USART_SR_ORE = 8, USART_SR_RXNE = 32, USART_SR_TXE = 128,
    USART_CR1_RXNEIE = 32, USART_CR1_TXEIE = 128
};
void HAL_NVIC_DisableIRQ(int irq);
void HAL_NVIC_ClearPendingIRQ(int irq);
void HAL_NVIC_SetPriority(int irq, unsigned preempt, unsigned sub);
void HAL_NVIC_EnableIRQ(int irq);
uint32_t __get_PRIMASK(void);
void __disable_irq(void);
void __set_PRIMASK(uint32_t value);
void __DMB(void);
#endif
