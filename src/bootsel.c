// Lectura del boton BOOTSEL en marcha, sin romper su uso de hardware.
//
// IMPORTANTE: mantener BOOTSEL presionado al CONECTAR o REINICIAR el Pico
// sigue entrando en el modo de instalacion de UF2; eso lo hace la ROM del
// chip antes de que este firmware arranque, y aqui no se toca.
//
// Con el firmware ya en marcha, este codigo distingue:
//   - pulsacion CORTA (presionar y soltar en < 1 s)  -> dispara el envio
//   - pulsacion LARGA (se deja presionado)           -> no hace nada
#include "pico/stdlib.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"

#include "novahost.h"
#include "log.h"

// Lee el estado del boton BOOTSEL (comparte pin con el CS de la flash).
// Debe correr desde RAM y con interrupciones desactivadas porque deja
// la flash sin acceso durante un instante. Basado en el ejemplo oficial
// get_bootsel_button() de TinyUSB/pico (MIT).
static bool __no_inline_not_in_flash_func(read_bootsel)(void) {
    const uint CS_PIN_INDEX = 1;
    uint32_t flags = save_and_disable_interrupts();

    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 1000; ++i);
    bool pressed = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);  // pulla a bajo
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

    restore_interrupts(flags);
    return pressed;
}

#define LONG_PRESS_MS  1000u   // a partir de aqui se considera "mantener presionado"
#define POLL_MS          40u
#define DEBOUNCE_MS      30u

static inline uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void bootsel_task(void) {
    static uint32_t last_poll;
    static bool was_pressed;
    static uint32_t press_start;
    static bool long_announced;

    uint32_t t = now_ms();
    if (t - last_poll < POLL_MS) return;
    last_poll = t;

    bool pressed = read_bootsel();

    if (pressed && !was_pressed) {
        press_start = t;
        long_announced = false;
    } else if (pressed && was_pressed) {
        if (!long_announced && (t - press_start) >= LONG_PRESS_MS) {
            long_announced = true;   // mantener presionado: no se hace nada
        }
    } else if (!pressed && was_pressed) {
        uint32_t held = t - press_start;
        if (held >= DEBOUNCE_MS && held < LONG_PRESS_MS) {
            LOG("BOOTSEL: pulsacion corta -> enviar archivos al host");
            uploader_start();
        }
    }
    was_pressed = pressed;
}
