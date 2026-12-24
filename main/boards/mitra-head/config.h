// Mitra head board (ESP32-S3-N16R8 CAM board on the soldered head board, as built 2026-11-26).
// Pins: "Mitra head bring-up plan" (stage 8 passed with these).
#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

// Audio: no codec chip. INMP441 mic + MAX98357A amp on ONE I2S bus (shared BCLK / WS) = duplex, so input and
// output run at the same rate (the bus clock).
#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 16000
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_47
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_21
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_3     // MAX98357A DIN
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_14    // INMP441 SD (L/R to GND = left slot)

// Echo cancellation without a codec loop-back: the samples sent to the speaker are kept and handed to the AEC as
// its reference channel (as the ESP32-S3-BOX-Lite does). 0 = off (mic only).
#define MITRA_SOFT_AEC 1
// The software reference is delayed by this much when playback starts (I2S DMA queue ~90 ms + air) so it lines up with
// the echo in the mic. MEASURED 2026-12-23 (MitraAEC log, mitra_audio_codec.h): with 80 ms the echo came 57-62 ms
// BEFORE the reference (5 playbacks, corr 0.33-0.82), so the AEC could not cancel anything and Kira's voice reached the
// server at full level. Real delay ~20 ms; 15 = a few ms early on purpose (the AEC filter needs the echo after its
// reference). The measurement still runs for the first 8 playbacks after boot.
// RE-MEASURED 2026-12-25 with the real speaker mounted in the head: with 15 the echo came +11.5 / +6.5 / -3.5 / +11.8 /
// +11.8 / +6.8 ms after the reference (corr 0.28-0.34, Kira's echo at the mic -29..-34 dBFS): real delay ~24 ms.
// Tried 20 (echo then +1.5..+6.5 ms, one -13.5): the PC-speaker requests after Kira's replies reached the server
// mangled (Silero speech prob ~0.0 at -8..-28 dBFS peaks; 2 of 8 heard, both cut). Back to 15: the ~10 ms margin works.
#define MITRA_AEC_REF_DELAY_MS 15

// Mic: 2 x one-pole high-pass at MITRA_MIC_HP_HZ, then x MITRA_MIC_GAIN on the 16-bit sample (as the user's Groq
// speech-to-text test sketch on the same mic, which recognised far better).
// 2026-12-23: x8 -> x2. With x8 the server saw every sound at peak 0 dBFS / rms -3..-10 dBFS (clipped): Kira's own
// voice got past the AEC (AEC is linear, clipping breaks it) and played phrases scored low on the server VAD.
#define MITRA_MIC_HP_HZ 120
#define MITRA_MIC_GAIN  2

#define BUILTIN_LED_GPIO        GPIO_NUM_48
#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// Screen: 1.8" ST7735 128 x 160, black tab, used landscape 160 x 128 (Adafruit rotation 1 = MADCTL MY | MV).
// Backlight on 3V3 (no pin). Xiaozhi drives the ST7735 with its ST7789 panel driver (as its ST7735 boards do).
#define DISPLAY_SPI_SCK_PIN     GPIO_NUM_42
#define DISPLAY_SPI_MOSI_PIN    GPIO_NUM_41
#define DISPLAY_SPI_CS_PIN      GPIO_NUM_38
#define DISPLAY_DC_PIN          GPIO_NUM_40
#define DISPLAY_RST_PIN         GPIO_NUM_39
#define DISPLAY_BACKLIGHT_PIN   GPIO_NUM_NC
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false
#define DISPLAY_WIDTH   160
#define DISPLAY_HEIGHT  128
#define DISPLAY_SWAP_XY  true
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y true
#define DISPLAY_INVERT_COLOR false
#define DISPLAY_RGB_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#define DISPLAY_OFFSET_X 0
#define DISPLAY_OFFSET_Y 0
#define DISPLAY_SPI_MODE 0
#define DISPLAY_SPI_HZ  (20 * 1000 * 1000)     // 20 MHz worked in the stage 3 / 8 sketches

// Camera (OFF in milestone 4): OV2640, Freenove ESP32-S3 CAM pin set.
#define CAMERA_PIN_D0 GPIO_NUM_11
#define CAMERA_PIN_D1 GPIO_NUM_9
#define CAMERA_PIN_D2 GPIO_NUM_8
#define CAMERA_PIN_D3 GPIO_NUM_10
#define CAMERA_PIN_D4 GPIO_NUM_12
#define CAMERA_PIN_D5 GPIO_NUM_18
#define CAMERA_PIN_D6 GPIO_NUM_17
#define CAMERA_PIN_D7 GPIO_NUM_16
#define CAMERA_PIN_XCLK GPIO_NUM_15
#define CAMERA_PIN_PCLK GPIO_NUM_13
#define CAMERA_PIN_VSYNC GPIO_NUM_6
#define CAMERA_PIN_HREF GPIO_NUM_7
#define CAMERA_PIN_SIOC GPIO_NUM_5
#define CAMERA_PIN_SIOD GPIO_NUM_4

// Link to the motion board (ESP32-C6, protocol v2, firmware/docs/HEAD_LINK.md): UART1, 115200 8N1.
#define MITRA_LINK_UART  UART_NUM_1
#define MITRA_LINK_TX    GPIO_NUM_2        // through R1 1k to the C6 RX (GPIO1)
#define MITRA_LINK_RX    GPIO_NUM_1        // from the C6 TX (GPIO19, through R3 1k)
#define MITRA_LINK_BAUD  115200

#endif // _BOARD_CONFIG_H_
