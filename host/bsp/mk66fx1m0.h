/*
 * mk66fx1m0.h - host replacement of the MK66FX1M0 register header of the
 * Teensy 3.6 core (firmware-mk1/bsp/mk66fx1m0.h, PJRC, MIT licence).
 *
 * Only what the firmware's portable code touches: the registers become
 * plain variables (host/bsp/hostboard.cpp), the interrupt mask is the host
 * "interrupt" lock (PLAN.md 3.7).
 */
#ifndef _mk66fx1m0_h_
#define _mk66fx1m0_h_

#include <stdint.h>

#define KINETISK
#define HAS_KINETISK_UART0
#ifndef F_CPU
#define F_CPU 180000000
#endif
#ifndef F_BUS
#define F_BUS 60000000
#endif
#define F_PLL 180000000
#define F_MEM 25714286

#ifdef __cplusplus
extern "C" {
#endif

/* GPIO data registers the firmware's pin macros use (pins_electra.h):
 * the multiplexer address, the chip selects and the button and pot
 * touch interrupt inputs */
/* port A's inputs, as the host's input layer has them now
 * (host/input/hostinput.cpp): bit 29 the button at the multiplexer's
 * address (active low), bit 26 the knob touch chip's interrupt */
uint32_t host_gpioa_pdir(void);
#define GPIOA_PDIR (host_gpioa_pdir())
/* the data output registers; the set and clear registers act on them */
extern volatile uint32_t GPIOB_PDOR;
extern volatile uint32_t GPIOD_PDOR;

/* DWT cycle counter and SysTick (Profile.h, Trace.cpp): read the host clock */
extern volatile uint32_t ARM_DEMCR;
extern volatile uint32_t ARM_DWT_CTRL;
uint32_t host_cycle_count(void);
#define ARM_DWT_CYCCNT (host_cycle_count())
#define ARM_DEMCR_TRCENA (1 << 24)
#define ARM_DWT_CTRL_CYCCNTENA (1 << 0)
extern volatile uint32_t SYST_CVR;
#define SYST_RVR (F_CPU / 1000 - 1)

/* interrupts: there is no preemption on the host, everything the firmware
 * runs is on one thread. The mask is a counter, for the debug check that it
 * is only taken on the firmware thread. */
void host_disable_irq(void);
void host_enable_irq(void);
#define __disable_irq() host_disable_irq()
#define __enable_irq() host_enable_irq()

#define NVIC_NUM_INTERRUPTS 120
typedef int IRQ_NUMBER_t;
#define NVIC_SET_PRIORITY(irq, prio) ((void)(irq), (void)(prio))
#define NVIC_ENABLE_IRQ(irq) ((void)(irq))
#define NVIC_DISABLE_IRQ(irq) ((void)(irq))

#ifdef __cplusplus
}

/* a port's set (PSOR) and clear (PCOR) registers: a write sets or clears
 * those bits of its data output register, as on the chip */
struct HostSetClearRegister {
    volatile uint32_t *data;
    bool set;
    HostSetClearRegister &operator=(uint32_t bits)
    {
        if (set) {
            *data |= bits;
        } else {
            *data &= ~bits;
        }
        return *this;
    }
};
#define GPIOB_PSOR (HostSetClearRegister{ &GPIOB_PDOR, true })
#define GPIOB_PCOR (HostSetClearRegister{ &GPIOB_PDOR, false })
#define GPIOD_PSOR (HostSetClearRegister{ &GPIOD_PDOR, true })
#define GPIOD_PCOR (HostSetClearRegister{ &GPIOD_PDOR, false })
#endif

#endif
