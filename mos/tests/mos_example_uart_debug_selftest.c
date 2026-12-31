/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
#include "mos.h"
#include "mos_test_util.h"

#include <stdio.h>
#include <string.h>

#include "examples/mos_uart_debug_example.c"

int main(void)
{
    mos_sched_status_t hold;
    uint16_t i;

    if(!mos_init())
    {
        return 1;
    }
    app_diag_init();
    if(!mos_start())
    {
        return 1;
    }

    hold = test_hold();
    for(i = 0u; i < SHELL_RX_SIZE - 1u; i++)
    {
        app_uart_rx_isr_byte('x');
    }
    app_uart_rx_isr_byte('y');
    if(s_rx_overflow_count != 1u || !s_rx_discard_line)
    {
        return 1;
    }
    test_flush(hold);
    if(s_diag.shell.len != 0u)
    {
        return 1;
    }

    app_uart_rx_isr_byte('t');
    app_uart_rx_isr_byte('a');
    app_uart_rx_isr_byte('i');
    app_uart_rx_isr_byte('l');
    app_uart_rx_isr_byte('\n');
    app_uart_rx_isr_byte('h');
    app_uart_rx_isr_byte('e');
    app_uart_rx_isr_byte('l');
    app_uart_rx_isr_byte('p');
    app_uart_rx_isr_byte('\n');
    test_drain();
    if(s_rx_discard_line || s_diag.shell.len != 0u ||
       s_diag.shell.hist_count != 1u ||
       memcmp(s_diag.shell.history[s_diag.shell.hist_head], "help", 5u) != 0)
    {
        return 1;
    }

    puts("mos example uart debug selftest ok");
    return 0;
}
